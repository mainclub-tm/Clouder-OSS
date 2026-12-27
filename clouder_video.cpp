/* clouder_video.cpp - the call window of Clouder: camera, screen sharing, H.264.
 * Camera: Media Foundation. Screen: GDI. Codec: the H.264 encoder and decoder
 * built into Windows. No extra DLLs.
 *
 * Threads: the window lives on the main thread (ui_pump handles its messages),
 * one thread captures and sends, libdatachannel calls video_rtp on its own.
 * None of them touches the collected heap of the interpreter.
 */
#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <windowsx.h>
#include <objidl.h>
#include <gdiplus.h>
#include <mmsystem.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mftransform.h>
#include <mferror.h>
#include <wmcodecdsp.h>
#include <codecapi.h>
#include <strmif.h>
#include <dwmapi.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <rtc/rtc.h>
extern "C" {
#include "clouder_ext.h"
}
#include "clouder_video.h"

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mf.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "wmcodecdspuuid.lib")
#pragma comment(lib, "strmiids.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")      /* VariantInit */
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "datachannel.lib")

using namespace Gdiplus;
#ifdef __MINGW32__
__CRT_UUID_DECL(ICodecAPI, 0x901db4c7, 0x31ce, 0x41a2, 0x85, 0xdc, 0x8f, 0xa0, 0xbf, 0x41, 0xb8, 0xda)
#endif

template <class T> static void drop(T *&p) { if (p) { p->Release(); p = 0; } }

enum { SRC_NONE, SRC_CAMERA, SRC_SCREEN };
#define RTP_PART 1100                   /* payload bytes of one packet */
#define UNIT_MAX (2 * 1024 * 1024)      /* one received frame */

/* a BGRA picture, top row first */
struct Picture {
    uint8_t *p;
    int w, h;
    size_t cap;
    ULONGLONG when;
};

static CRITICAL_SECTION pic_lock, dec_lock;
static Picture local_pic, remote_pic;

static int vtrack = -1, vpayload = 96, vsend;
static HWND win;

static HANDLE cap_thread;
static volatile LONG cap_run, cap_source, cap_error;

static void init_once(void) {
    static int ready;
    if (ready) return;
    ready = 1;
    InitializeCriticalSection(&pic_lock);
    InitializeCriticalSection(&dec_lock);
}

static void repaint(void) { if (win) InvalidateRect(win, 0, FALSE); }

static void picture_put(Picture *pic, const uint8_t *bgra, int w, int h) {
    size_t n = (size_t)w * h * 4;
    EnterCriticalSection(&pic_lock);
    if (n > pic->cap) {
        uint8_t *bigger = (uint8_t *)realloc(pic->p, n);
        if (bigger) { pic->p = bigger; pic->cap = n; }
    }
    if (n <= pic->cap) {
        memcpy(pic->p, bgra, n);
        pic->w = w; pic->h = h;
        pic->when = GetTickCount64();
    }
    LeaveCriticalSection(&pic_lock);
}

static void picture_clear(Picture *pic) {
    EnterCriticalSection(&pic_lock);
    pic->w = pic->h = 0;
    pic->when = 0;
    LeaveCriticalSection(&pic_lock);
}

/* ---------------------------------------------------------- colors (BT.601) */

static inline uint8_t clip8(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

static void bgra_to_nv12(const uint8_t *src, int w, int h, uint8_t *dst) {
    uint8_t *Y = dst, *UV = dst + w * h;
    for (int y = 0; y < h; y++) {
        const uint8_t *s = src + (size_t)y * w * 4;
        for (int x = 0; x < w; x++, s += 4)
            *Y++ = (uint8_t)(((66 * s[2] + 129 * s[1] + 25 * s[0] + 128) >> 8) + 16);
    }
    for (int y = 0; y < h; y += 2) {
        const uint8_t *a = src + (size_t)y * w * 4, *b = a + w * 4;
        for (int x = 0; x < w; x += 2, a += 8, b += 8) {
            int B = (a[0] + a[4] + b[0] + b[4]) >> 2;
            int G = (a[1] + a[5] + b[1] + b[5]) >> 2;
            int R = (a[2] + a[6] + b[2] + b[6]) >> 2;
            *UV++ = clip8(((-38 * R - 74 * G + 112 * B + 128) >> 8) + 128);
            *UV++ = clip8(((112 * R - 94 * G - 18 * B + 128) >> 8) + 128);
        }
    }
}

static void nv12_to_bgra(const uint8_t *Y, const uint8_t *UV, int stride, int w, int h, uint8_t *dst) {
    for (int y = 0; y < h; y++) {
        const uint8_t *yy = Y + (size_t)y * stride;
        const uint8_t *uv = UV + (size_t)(y / 2) * stride;
        for (int x = 0; x < w; x++, dst += 4) {
            int c = 298 * (yy[x] - 16) + 128;
            int d = uv[x & ~1] - 128, e = uv[x | 1] - 128;
            dst[0] = clip8((c + 516 * d) >> 8);
            dst[1] = clip8((c - 100 * d - 208 * e) >> 8);
            dst[2] = clip8((c + 409 * e) >> 8);
            dst[3] = 255;
        }
    }
}

/* ---------------------------------------------------------- RTP out */

static uint16_t out_seq;
static uint32_t out_ssrc;

static void send_packet(const uint8_t *head, int head_len, const uint8_t *data, int len,
                        uint32_t stamp, int marker) {
    uint8_t p[12 + 2 + RTP_PART];
    p[0] = 0x80;
    p[1] = (uint8_t)((marker ? 0x80 : 0) | vpayload);
    p[2] = (uint8_t)(out_seq >> 8); p[3] = (uint8_t)out_seq; out_seq++;
    p[4] = (uint8_t)(stamp >> 24); p[5] = (uint8_t)(stamp >> 16);
    p[6] = (uint8_t)(stamp >> 8); p[7] = (uint8_t)stamp;
    p[8] = (uint8_t)(out_ssrc >> 24); p[9] = (uint8_t)(out_ssrc >> 16);
    p[10] = (uint8_t)(out_ssrc >> 8); p[11] = (uint8_t)out_ssrc;
    if (head_len) memcpy(p + 12, head, head_len);
    memcpy(p + 12 + head_len, data, len);
    rtcSendMessage(vtrack, (const char *)p, 12 + head_len + len);
}

/* one NAL unit: whole or cut into FU-A pieces (RFC 6184) */
static void send_nal(const uint8_t *nal, int len, uint32_t stamp, int last) {
    if (len <= RTP_PART) { send_packet(0, 0, nal, len, stamp, last); return; }
    uint8_t fu[2];
    fu[0] = (uint8_t)((nal[0] & 0xE0) | 28);
    int at = 1;
    while (at < len) {
        int n = len - at > RTP_PART ? RTP_PART : len - at;
        fu[1] = (uint8_t)((nal[0] & 0x1F) | (at == 1 ? 0x80 : 0) | (at + n == len ? 0x40 : 0));
        send_packet(fu, 2, nal + at, n, stamp, last && at + n == len);
        at += n;
    }
}

static int start_code(const uint8_t *p, int len, int from, int *size) {
    for (int i = from; i + 2 < len; i++)
        if (p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1) {
            if (i > from && p[i - 1] == 0) { *size = 4; return i - 1; }
            *size = 3;
            return i;
        }
    *size = 0;
    return len;
}

/* an Annex B frame from the encoder */
static void send_frame(const uint8_t *p, int len, uint32_t stamp) {
    int size, next_size;
    int at = start_code(p, len, 0, &size);
    while (at < len) {
        int body = at + size;
        int next = start_code(p, len, body, &next_size);
        if (next > body) send_nal(p + body, next - body, stamp, next == len);
        at = next;
        size = next_size;
    }
}

/* ---------------------------------------------------------- encoder */

struct H264Out {
    IMFTransform *mft;
    ICodecAPI *api;
    int w, h, fps;
    DWORD out_size;
    bool provides;
    uint8_t header[256];
    UINT32 header_len;
    LONGLONG time;
};

static void encoder_close(H264Out *e) {
    drop(e->api);
    drop(e->mft);
    memset(e, 0, sizeof *e);
}

static void codec_option(ICodecAPI *api, const GUID &key, ULONG value) {
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_UI4; v.ulVal = value;
    api->SetValue(&key, &v);
}

static bool encoder_open(H264Out *e, int w, int h, int fps, int bitrate) {
    encoder_close(e);
    if (FAILED(CoCreateInstance(CLSID_CMSH264EncoderMFT, 0, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&e->mft))))
        return false;
    e->w = w; e->h = h; e->fps = fps;
    e->mft->QueryInterface(IID_PPV_ARGS(&e->api));
    if (e->api) {
        VARIANT v;
        VariantInit(&v);
        v.vt = VT_BOOL; v.boolVal = VARIANT_TRUE;
        e->api->SetValue(&CODECAPI_AVLowLatencyMode, &v);
        codec_option(e->api, CODECAPI_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_CBR);
        codec_option(e->api, CODECAPI_AVEncCommonMeanBitRate, (ULONG)bitrate);
    }
    IMFMediaType *out = 0, *in = 0;
    bool ok = SUCCEEDED(MFCreateMediaType(&out)) && SUCCEEDED(MFCreateMediaType(&in));
    if (ok) {
        out->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        out->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
        out->SetUINT32(MF_MT_AVG_BITRATE, (UINT32)bitrate);
        MFSetAttributeSize(out, MF_MT_FRAME_SIZE, w, h);
        MFSetAttributeRatio(out, MF_MT_FRAME_RATE, fps, 1);
        out->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        out->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_Base);
        in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        in->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        MFSetAttributeSize(in, MF_MT_FRAME_SIZE, w, h);
        MFSetAttributeRatio(in, MF_MT_FRAME_RATE, fps, 1);
        in->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        ok = SUCCEEDED(e->mft->SetOutputType(0, out, 0)) && SUCCEEDED(e->mft->SetInputType(0, in, 0));
    }
    drop(out);
    drop(in);
    if (ok) {
        MFT_OUTPUT_STREAM_INFO info = {};
        e->mft->GetOutputStreamInfo(0, &info);
        e->out_size = info.cbSize > (DWORD)(w * h * 2) ? info.cbSize : (DWORD)(w * h * 2);
        e->provides = (info.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) != 0;
        IMFMediaType *now_type = 0;
        if (SUCCEEDED(e->mft->GetOutputCurrentType(0, &now_type))) {
            if (FAILED(now_type->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, e->header, sizeof e->header, &e->header_len)))
                e->header_len = 0;
            drop(now_type);
        }
        e->mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
        e->mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    } else encoder_close(e);
    return ok;
}

static bool has_nal(const uint8_t *p, int len, int type) {
    int size, at = start_code(p, len, 0, &size);
    while (at < len) {
        int body = at + size;
        if (body < len && (p[body] & 31) == type) return true;
        at = start_code(p, len, body, &size);
    }
    return false;
}

static void encoder_drain(H264Out *e, uint32_t stamp) {
    for (;;) {
        MFT_OUTPUT_DATA_BUFFER o = {};
        DWORD status = 0;
        IMFSample *mine = 0;
        if (!e->provides) {
            IMFMediaBuffer *b = 0;
            if (FAILED(MFCreateSample(&mine))) return;
            if (FAILED(MFCreateMemoryBuffer(e->out_size, &b))) { drop(mine); return; }
            mine->AddBuffer(b);
            drop(b);
            o.pSample = mine;
        }
        HRESULT hr = e->mft->ProcessOutput(0, 1, &o, &status);
        drop(o.pEvents);
        if (FAILED(hr)) { drop(mine); return; }
        IMFMediaBuffer *flat = 0;
        if (o.pSample && SUCCEEDED(o.pSample->ConvertToContiguousBuffer(&flat))) {
            BYTE *p;
            DWORD len;
            if (SUCCEEDED(flat->Lock(&p, 0, &len))) {
                /* a key frame must carry SPS and PPS or the other side cannot start */
                if (e->header_len && has_nal(p, (int)len, 5) && !has_nal(p, (int)len, 7)) {
                    int size, at = start_code(e->header, (int)e->header_len, 0, &size);
                    while (at < (int)e->header_len) {
                        int body = at + size, next_size;
                        int next = start_code(e->header, (int)e->header_len, body, &next_size);
                        if (next > body) send_nal(e->header + body, next - body, stamp, 0);
                        at = next;
                        size = next_size;
                    }
                }
                send_frame(p, (int)len, stamp);
                flat->Unlock();
            }
        }
        drop(flat);
        drop(o.pSample);
    }
}

static void encoder_push(H264Out *e, const uint8_t *nv12, uint32_t stamp, bool key) {
    DWORD n = (DWORD)(e->w * e->h * 3 / 2);
    IMFSample *s = 0;
    IMFMediaBuffer *b = 0;
    BYTE *p;
    if (key && e->api) codec_option(e->api, CODECAPI_AVEncVideoForceKeyFrame, 1);
    if (SUCCEEDED(MFCreateSample(&s)) && SUCCEEDED(MFCreateMemoryBuffer(n, &b)) &&
        SUCCEEDED(b->Lock(&p, 0, 0))) {
        memcpy(p, nv12, n);
        b->Unlock();
        b->SetCurrentLength(n);
        s->AddBuffer(b);
        s->SetSampleTime(e->time);
        s->SetSampleDuration(10000000 / e->fps);
        e->time += 10000000 / e->fps;
        HRESULT hr = e->mft->ProcessInput(0, s, 0);
        if (hr == MF_E_NOTACCEPTING) { encoder_drain(e, stamp); hr = e->mft->ProcessInput(0, s, 0); }
        if (SUCCEEDED(hr)) encoder_drain(e, stamp);
    }
    drop(b);
    drop(s);
}

/* ---------------------------------------------------------- camera */

struct Camera {
    IMFSourceReader *reader;
    IMFMediaSource *source;
    int w, h;
    LONG stride;
    uint8_t *frame;                 /* BGRA, at most 960 wide */
    int fw, fh, step;
};

static void camera_close(Camera *c) {
    drop(c->reader);
    if (c->source) { c->source->Shutdown(); drop(c->source); }
    free(c->frame);
    memset(c, 0, sizeof *c);
}

static bool camera_open(Camera *c) {
    IMFAttributes *want = 0, *opt = 0;
    IMFActivate **list = 0;
    UINT32 count = 0;
    bool ok = false;
    memset(c, 0, sizeof *c);
    if (SUCCEEDED(MFCreateAttributes(&want, 1))) {
        want->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
        if (SUCCEEDED(MFEnumDeviceSources(want, &list, &count)) && count)
            list[0]->ActivateObject(IID_PPV_ARGS(&c->source));
    }
    for (UINT32 i = 0; i < count; i++) list[i]->Release();
    CoTaskMemFree(list);
    drop(want);
    if (c->source && SUCCEEDED(MFCreateAttributes(&opt, 1))) {
        opt->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
        MFCreateSourceReaderFromMediaSource(c->source, opt, &c->reader);
    }
    drop(opt);
    if (c->reader) {
        const DWORD video = (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM;
        /* the camera's own size closest to 640x480 */
        IMFMediaType *best = 0;
        long long best_score = -1;
        for (DWORD i = 0;; i++) {
            IMFMediaType *t = 0;
            UINT32 w = 0, h = 0, num = 0, den = 1;
            if (FAILED(c->reader->GetNativeMediaType(video, i, &t))) break;
            MFGetAttributeSize(t, MF_MT_FRAME_SIZE, &w, &h);
            MFGetAttributeRatio(t, MF_MT_FRAME_RATE, &num, &den);
            long long score = llabs((long long)w * h - 640 * 480) + (den && num / den < 20 ? 100000000 : 0);
            if (best_score < 0 || score < best_score) {
                drop(best);
                best = t;
                best_score = score;
            } else drop(t);
        }
        if (best) c->reader->SetCurrentMediaType(video, 0, best);
        drop(best);
        IMFMediaType *rgb = 0;
        if (SUCCEEDED(MFCreateMediaType(&rgb))) {
            rgb->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            rgb->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
            if (SUCCEEDED(c->reader->SetCurrentMediaType(video, 0, rgb))) {
                IMFMediaType *got = 0;
                if (SUCCEEDED(c->reader->GetCurrentMediaType(video, &got))) {
                    UINT32 w = 0, h = 0, s = 0;
                    MFGetAttributeSize(got, MF_MT_FRAME_SIZE, &w, &h);
                    c->w = (int)w; c->h = (int)h;
                    c->stride = SUCCEEDED(got->GetUINT32(MF_MT_DEFAULT_STRIDE, &s)) ? (LONG)s : -(LONG)w * 4;
                    ok = w >= 16 && h >= 16;
                    drop(got);
                }
            }
            drop(rgb);
        }
    }
    if (ok) {
        c->step = (c->w + 959) / 960;
        c->fw = (c->w / c->step) & ~1;
        c->fh = (c->h / c->step) & ~1;
        c->frame = (uint8_t *)malloc((size_t)c->fw * c->fh * 4);
        ok = c->frame != 0;
    }
    if (!ok) camera_close(c);
    return ok;
}

/* 1: a new frame, 0: nothing yet, -1: the camera is gone */
static int camera_read(Camera *c) {
    DWORD stream = 0, flags = 0, len = 0;
    LONGLONG time = 0;
    IMFSample *s = 0;
    IMFMediaBuffer *b = 0;
    IMF2DBuffer *flat2 = 0;
    BYTE *top = 0;
    LONG pitch = 0;
    int result = 0;
    HRESULT hr = c->reader->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &stream, &flags, &time, &s);
    if (FAILED(hr) || (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM))) { drop(s); return -1; }
    if (!s) return 0;
    if (SUCCEEDED(s->GetBufferByIndex(0, &b))) {
        if (SUCCEEDED(b->QueryInterface(IID_PPV_ARGS(&flat2))) && SUCCEEDED(flat2->Lock2D(&top, &pitch))) {
            result = 1;
        } else if (SUCCEEDED(b->Lock(&top, 0, &len))) {
            pitch = c->stride;
            if (pitch < 0) top += (size_t)(-pitch) * (c->h - 1);
            result = 1;
        }
        if (result) {
            for (int y = 0; y < c->fh; y++) {
                const uint32_t *from = (const uint32_t *)(top + (ptrdiff_t)pitch * y * c->step);
                uint32_t *to = (uint32_t *)c->frame + (size_t)y * c->fw;
                for (int x = 0; x < c->fw; x++) to[x] = from[x * c->step];
            }
            if (len) b->Unlock(); else flat2->Unlock2D();
        }
    }
    drop(flat2);
    drop(b);
    drop(s);
    return result;
}

/* ---------------------------------------------------------- screen */

struct Screen {
    HDC screen, memory;
    HBITMAP bitmap;
    uint8_t *bits;
    int sw, sh, w, h;
};

static void screen_close(Screen *s) {
    if (s->memory) DeleteDC(s->memory);
    if (s->bitmap) DeleteObject(s->bitmap);
    if (s->screen) ReleaseDC(0, s->screen);
    memset(s, 0, sizeof *s);
}

/* the main monitor, scaled to fit into 1280x720 */
static bool screen_open(Screen *s) {
    BITMAPINFO bi = {};
    memset(s, 0, sizeof *s);
    s->sw = GetSystemMetrics(SM_CXSCREEN);
    s->sh = GetSystemMetrics(SM_CYSCREEN);
    if (s->sw < 16 || s->sh < 16) return false;
    s->w = s->sw; s->h = s->sh;
    if (s->w > 1280) { s->h = MulDiv(s->h, 1280, s->w); s->w = 1280; }
    if (s->h > 720) { s->w = MulDiv(s->w, 720, s->h); s->h = 720; }
    s->w &= ~1; s->h &= ~1;
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = s->w;
    bi.bmiHeader.biHeight = -s->h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    s->screen = GetDC(0);
    s->memory = CreateCompatibleDC(s->screen);
    s->bitmap = CreateDIBSection(s->screen, &bi, DIB_RGB_COLORS, (void **)&s->bits, 0, 0);
    if (!s->memory || !s->bitmap) { screen_close(s); return false; }
    SelectObject(s->memory, s->bitmap);
    SetStretchBltMode(s->memory, HALFTONE);
    SetBrushOrgEx(s->memory, 0, 0, 0);
    return true;
}

static bool screen_read(Screen *s) {
    if (!StretchBlt(s->memory, 0, 0, s->w, s->h, s->screen, 0, 0, s->sw, s->sh, SRCCOPY | CAPTUREBLT))
        return false;
    CURSORINFO c = {};
    c.cbSize = sizeof c;
    if (GetCursorInfo(&c) && (c.flags & CURSOR_SHOWING)) {
        ICONINFO i;
        if (GetIconInfo(c.hCursor, &i)) {
            DrawIconEx(s->memory, MulDiv(c.ptScreenPos.x - (int)i.xHotspot, s->w, s->sw),
                       MulDiv(c.ptScreenPos.y - (int)i.yHotspot, s->h, s->sh), c.hCursor, 0, 0, 0, 0, DI_NORMAL);
            if (i.hbmMask) DeleteObject(i.hbmMask);
            if (i.hbmColor) DeleteObject(i.hbmColor);
        }
    }
    GdiFlush();
    return true;
}

/* ---------------------------------------------------------- capture thread */

static DWORD WINAPI capture_loop(LPVOID arg) {
    int source = (int)(INT_PTR)arg;
    Camera cam = {};
    Screen scr = {};
    H264Out enc = {};
    uint8_t *nv12 = 0;
    HRESULT com = CoInitializeEx(0, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION);
    bool ok = source == SRC_CAMERA ? camera_open(&cam) : screen_open(&scr);
    int w = source == SRC_CAMERA ? cam.fw : scr.w;
    int h = source == SRC_CAMERA ? cam.fh : scr.h;
    int fps = source == SRC_CAMERA ? 25 : 15;
    if (ok) {
        nv12 = (uint8_t *)malloc((size_t)w * h * 3 / 2);
        ok = nv12 && encoder_open(&enc, w, h, fps, source == SRC_CAMERA ? 900000 : 1800000);
    }
    if (ok) {
        ULONGLONG begin = GetTickCount64(), last_key = 0, sent = 0;
        while (cap_run) {
            ULONGLONG t = GetTickCount64();
            const uint8_t *frame;
            if (source == SRC_CAMERA) {
                int got = camera_read(&cam);
                if (got < 0) { ok = false; break; }
                if (!got) { Sleep(5); continue; }
                frame = cam.frame;
                t = GetTickCount64();
                if (t - sent < 1000 / 30) continue;     /* a 60 fps camera */
            } else {
                if (!screen_read(&scr)) { Sleep(100); continue; }   /* lock screen, UAC */
                frame = scr.bits;
            }
            sent = t;
            picture_put(&local_pic, frame, w, h);
            repaint();
            if (vtrack >= 0 && vsend && rtcIsOpen(vtrack)) {
                bool key = t - last_key >= 2000;
                if (key) last_key = t;
                bgra_to_nv12(frame, w, h, nv12);
                encoder_push(&enc, nv12, (uint32_t)((t - begin) * 90), key);
            }
            if (source == SRC_SCREEN) {
                ULONGLONG spent = GetTickCount64() - t;
                if (spent < (ULONGLONG)(1000 / fps)) Sleep((DWORD)(1000 / fps - spent));
            }
        }
    }
    if (!ok) {
        InterlockedExchange(&cap_error, source);
        call_show_state(0, 0);
    }
    encoder_close(&enc);
    camera_close(&cam);
    screen_close(&scr);
    free(nv12);
    picture_clear(&local_pic);
    MFShutdown();
    if (SUCCEEDED(com)) CoUninitialize();
    repaint();
    return 0;
}

static void capture_stop(void) {
    if (!cap_thread) return;
    InterlockedExchange(&cap_run, 0);
    WaitForSingleObject(cap_thread, INFINITE);
    CloseHandle(cap_thread);
    cap_thread = 0;
    cap_source = SRC_NONE;
    picture_clear(&local_pic);
}

static void capture_start(int source) {
    capture_stop();
    cap_error = 0;
    call_show_state(source == SRC_CAMERA, source == SRC_SCREEN);
    if (source == SRC_NONE) return;
    cap_run = 1;
    cap_source = source;
    cap_thread = CreateThread(0, 0, capture_loop, (LPVOID)(INT_PTR)source, 0, 0);
    if (!cap_thread) { cap_source = SRC_NONE; call_show_state(0, 0); }
}

/* ---------------------------------------------------------- decoder and RTP in */

static IMFTransform *dec;
static int dec_w, dec_h, dec_stride, dec_rows;
static DWORD dec_size;
static bool dec_provides;
static uint8_t *unit, *dec_bgra;
static size_t dec_bgra_cap;
static int unit_len, unit_bad, in_seq = -1, wait_key = 1;
static LONGLONG dec_time;

static bool decoder_output_type(void) {
    for (DWORD i = 0;; i++) {
        IMFMediaType *t = 0;
        GUID sub;
        if (FAILED(dec->GetOutputAvailableType(0, i, &t))) return false;
        if (SUCCEEDED(t->GetGUID(MF_MT_SUBTYPE, &sub)) && sub == MFVideoFormat_NV12 &&
            SUCCEEDED(dec->SetOutputType(0, t, 0))) {
            UINT32 w = 0, h = 0, stride = 0;
            MFVideoArea area;
            MFGetAttributeSize(t, MF_MT_FRAME_SIZE, &w, &h);
            dec_rows = (int)h;
            dec_stride = SUCCEEDED(t->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride)) ? (int)stride : (int)w;
            dec_w = (int)w; dec_h = (int)h;
            if (SUCCEEDED(t->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, (UINT8 *)&area, sizeof area, 0))) {
                dec_w = (int)area.Area.cx;
                dec_h = (int)area.Area.cy;
            }
            dec_w &= ~1;
            MFT_OUTPUT_STREAM_INFO info = {};
            dec->GetOutputStreamInfo(0, &info);
            dec_size = info.cbSize;
            dec_provides = (info.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) != 0;
            drop(t);
            return true;
        }
        drop(t);
    }
}

static bool decoder_open(void) {
    if (FAILED(CoCreateInstance(CLSID_CMSH264DecoderMFT, 0, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dec))))
        return false;
    ICodecAPI *api = 0;
    if (SUCCEEDED(dec->QueryInterface(IID_PPV_ARGS(&api)))) {
        codec_option(api, CODECAPI_AVLowLatencyMode, 1);
        drop(api);
    }
    IMFMediaType *in = 0;
    bool ok = SUCCEEDED(MFCreateMediaType(&in));
    if (ok) {
        in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        in->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
        ok = SUCCEEDED(dec->SetInputType(0, in, 0)) && decoder_output_type();
    }
    drop(in);
    if (ok) {
        dec->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
        dec->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    } else drop(dec);
    return ok;
}

static void decoder_show(IMFSample *s) {
    IMFMediaBuffer *b = 0;
    BYTE *p;
    DWORD len;
    if (FAILED(s->ConvertToContiguousBuffer(&b))) return;
    if (SUCCEEDED(b->Lock(&p, 0, &len))) {
        size_t n = (size_t)dec_w * dec_h * 4;
        if (n > dec_bgra_cap) {
            free(dec_bgra);
            dec_bgra = (uint8_t *)malloc(n);
            dec_bgra_cap = dec_bgra ? n : 0;
        }
        if (dec_bgra && dec_h <= dec_rows && (size_t)dec_stride * dec_rows * 3 / 2 <= len) {
            nv12_to_bgra(p, p + (size_t)dec_stride * dec_rows, dec_stride, dec_w, dec_h, dec_bgra);
            picture_put(&remote_pic, dec_bgra, dec_w, dec_h);
            repaint();
        }
        b->Unlock();
    }
    drop(b);
}

static void decoder_drain(void) {
    for (;;) {
        MFT_OUTPUT_DATA_BUFFER o = {};
        DWORD status = 0;
        IMFSample *mine = 0;
        if (!dec_provides) {
            IMFMediaBuffer *b = 0;
            if (FAILED(MFCreateSample(&mine))) return;
            if (FAILED(MFCreateMemoryBuffer(dec_size, &b))) { drop(mine); return; }
            mine->AddBuffer(b);
            drop(b);
            o.pSample = mine;
        }
        HRESULT hr = dec->ProcessOutput(0, 1, &o, &status);
        drop(o.pEvents);
        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {       /* the size is known now */
            drop(mine);
            if (!decoder_output_type()) return;
            continue;
        }
        if (FAILED(hr)) { drop(mine); return; }
        if (o.pSample) decoder_show(o.pSample);
        drop(o.pSample);
    }
}

static void decode_unit(void) {
    IMFSample *s = 0;
    IMFMediaBuffer *b = 0;
    BYTE *p;
    static int started;
    if (!started) {                 /* on the thread of libdatachannel */
        CoInitializeEx(0, COINIT_MULTITHREADED);
        MFStartup(MF_VERSION);
        started = 1;
    }
    if (!dec && !decoder_open()) return;
    if (SUCCEEDED(MFCreateSample(&s)) && SUCCEEDED(MFCreateMemoryBuffer((DWORD)unit_len, &b)) &&
        SUCCEEDED(b->Lock(&p, 0, 0))) {
        memcpy(p, unit, unit_len);
        b->Unlock();
        b->SetCurrentLength((DWORD)unit_len);
        s->AddBuffer(b);
        s->SetSampleTime(dec_time);
        dec_time += 333333;
        HRESULT hr = dec->ProcessInput(0, s, 0);
        if (hr == MF_E_NOTACCEPTING) { decoder_drain(); hr = dec->ProcessInput(0, s, 0); }
        if (SUCCEEDED(hr)) decoder_drain();
    }
    drop(b);
    drop(s);
}

static void unit_add(const uint8_t *head, int head_len, const uint8_t *data, int len, int start) {
    static const uint8_t code[4] = { 0, 0, 0, 1 };
    int need = (start ? 4 + head_len : 0) + len;
    if (unit_len + need > UNIT_MAX) { unit_bad = 1; return; }
    if (start) {
        memcpy(unit + unit_len, code, 4); unit_len += 4;
        memcpy(unit + unit_len, head, head_len); unit_len += head_len;
    }
    memcpy(unit + unit_len, data, len); unit_len += len;
}

/* a lost packet spoils everything until the next key frame */
static void lost(void) {
    static ULONGLONG asked;
    unit_bad = 1;
    wait_key = 1;
    if (vtrack >= 0 && GetTickCount64() - asked > 500) {
        asked = GetTickCount64();
        rtcRequestKeyframe(vtrack);
    }
}

extern "C" void video_rtp(const unsigned char *p, int size) {
    int head, seq, marker;
    init_once();
    if (size < 12 || (p[0] >> 6) != 2 || (p[1] & 127) != vpayload) return;
    head = 12 + 4 * (p[0] & 15);
    if (p[0] & 16) {
        if (size < head + 4) return;
        head += 4 + 4 * ((p[head + 2] << 8) | p[head + 3]);
    }
    if (p[0] & 32) size -= p[size - 1];
    if (size <= head) return;                   /* only padding */
    marker = p[1] >> 7;
    seq = (p[2] << 8) | p[3];
    EnterCriticalSection(&dec_lock);
    if (!unit) unit = (uint8_t *)malloc(UNIT_MAX);
    if (!unit) { LeaveCriticalSection(&dec_lock); return; }
    if (in_seq >= 0) {
        int gap = (seq - in_seq) & 0xFFFF;
        if (gap == 0 || gap > 0x8000) { LeaveCriticalSection(&dec_lock); return; }
        if (gap > 1) lost();
    }
    in_seq = seq;
    const uint8_t *d = p + head;
    int len = size - head, type = d[0] & 31;
    if (type >= 1 && type <= 23) {
        unit_add(d, 0, d, len, 1);
    } else if (type == 24) {                    /* STAP-A: several small units */
        for (int at = 1; at + 2 <= len;) {
            int n = (d[at] << 8) | d[at + 1];
            at += 2;
            if (n <= 0 || at + n > len) break;
            unit_add(d, 0, d + at, n, 1);
            at += n;
        }
    } else if (type == 28 && len > 2) {         /* FU-A: a piece of a big unit */
        uint8_t nal = (uint8_t)((d[0] & 0xE0) | (d[1] & 0x1F));
        unit_add(&nal, 1, d + 2, len - 2, d[1] >> 7);
    }
    if (marker) {
        if (!unit_bad && unit_len) {
            if (wait_key && (has_nal(unit, unit_len, 5) || has_nal(unit, unit_len, 7))) wait_key = 0;
            if (!wait_key) decode_unit();
            else lost();
        }
        unit_len = 0;
        unit_bad = 0;
    }
    LeaveCriticalSection(&dec_lock);
}

extern "C" void video_track(int track, int payload, int can_send) {
    init_once();
    vtrack = track;
    vpayload = payload;
    vsend = can_send;
    if (!can_send) capture_stop();      /* the buttons are off: so is the camera */
    out_ssrc = (uint32_t)GetTickCount64() * 2654435761u;
    out_seq = (uint16_t)GetTickCount64();
    repaint();
}

extern "C" void video_stop(void) {
    init_once();
    capture_stop();
    EnterCriticalSection(&dec_lock);
    vtrack = -1;
    vpayload = -1;
    vsend = 0;
    drop(dec);
    in_seq = -1;
    unit_len = unit_bad = 0;
    wait_key = 1;
    LeaveCriticalSection(&dec_lock);
    picture_clear(&remote_pic);
    repaint();
}

/* ---------------------------------------------------------- the window */

enum { B_NONE, B_ACCEPT, B_END, B_MIC, B_CAMERA, B_SCREEN, B_DEVICE };
struct Button { int id; RECT r; };

static Button buttons[8];
static int nbuttons, pressed;
static WCHAR peer_name[128];
static char mode[8];
static ULONGLONG talk_since, heard_at;
static int dpi = 96;
static ULONG_PTR gdiplus;

#define S(n) MulDiv((n), dpi, 96)

static void button_add(int id, int x, int y, int w, int h) {
    if (nbuttons >= 8) return;
    buttons[nbuttons].id = id;
    SetRect(&buttons[nbuttons].r, x, y, x + w, y + h);
    nbuttons++;
}

static void text(Graphics &g, const WCHAR *s, int x, int y, int w, int h, int size, Color color, int bold) {
    FontFamily family(L"Segoe UI");
    Font font(&family, (REAL)S(size), bold ? FontStyleBold : FontStyleRegular, UnitPixel);
    SolidBrush brush(color);
    StringFormat center;
    center.SetAlignment(StringAlignmentCenter);
    center.SetLineAlignment(StringAlignmentCenter);
    center.SetTrimming(StringTrimmingEllipsisCharacter);
    center.SetFormatFlags(StringFormatFlagsNoWrap);
    g.DrawString(s, -1, &font, RectF((REAL)x, (REAL)y, (REAL)w, (REAL)h), &center, &brush);
}

static void rounded(Graphics &g, int x, int y, int w, int h, int r, Color color) {
    GraphicsPath path;
    int d = r * 2;
    path.AddArc(x, y, d, d, 180, 90);
    path.AddArc(x + w - d, y, d, d, 270, 90);
    path.AddArc(x + w - d, y + h - d, d, d, 0, 90);
    path.AddArc(x, y + h - d, d, d, 90, 90);
    path.CloseFigure();
    SolidBrush brush(color);
    g.FillPath(&brush, &path);
}

/* the icons are drawn with lines on a 24x24 grid: no icon font is needed */
static void icon(Graphics &g, int id, int cx, int cy, Color color, int crossed) {
    GraphicsState state = g.Save();
    g.TranslateTransform((REAL)cx, (REAL)cy);
    g.ScaleTransform((REAL)S(30) / 24, (REAL)S(30) / 24);
    g.TranslateTransform(-12, -12);
    Pen pen(color, 2.0f);
    pen.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
    pen.SetLineJoin(LineJoinRound);
    SolidBrush brush(color);
    if (id == B_MIC) {
        GraphicsPath p;
        p.AddArc(9, 2, 6, 6, 180, 180);
        p.AddArc(9, 8, 6, 6, 0, 180);
        p.CloseFigure();
        g.FillPath(&brush, &p);
        g.DrawArc(&pen, 5, 4, 14, 14, 0, 180);
        g.DrawLine(&pen, 12, 18, 12, 22);
        g.DrawLine(&pen, 8, 22, 16, 22);
    } else if (id == B_CAMERA) {
        g.FillRectangle(&brush, 2, 6, 13, 12);
        Point lens[3] = { Point(16, 12), Point(22, 7), Point(22, 17) };
        g.FillPolygon(&brush, lens, 3);
    } else if (id == B_SCREEN) {
        g.DrawRectangle(&pen, 2, 4, 20, 13);
        g.DrawLine(&pen, 8, 21, 16, 21);
        g.DrawLine(&pen, 12, 17, 12, 21);
        g.DrawLine(&pen, 12, 14, 12, 7);
        g.DrawLine(&pen, 9, 10, 12, 7);
        g.DrawLine(&pen, 15, 10, 12, 7);
    } else {                                    /* a telephone handset */
        if (id == B_END) {
            g.TranslateTransform(12, 12);
            g.RotateTransform(135);
            g.TranslateTransform(-12, -12);
        }
        GraphicsPath p;
        p.AddBezier(6, 3, 2, 5, 3, 9, 6, 13);
        p.AddBezier(6, 13, 10, 19, 15, 22, 19, 21);
        p.AddLine(19, 21, 21, 17);
        p.AddLine(21, 17, 16, 14);
        p.AddLine(16, 14, 14, 16);
        p.AddBezier(14, 16, 11, 14, 10, 13, 8, 10);
        p.AddLine(8, 10, 10, 8);
        p.AddLine(10, 8, 8, 3);
        p.CloseFigure();
        g.FillPath(&brush, &p);
    }
    g.Restore(state);
    if (crossed) {
        Pen slash(color, (REAL)S(3));
        slash.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
        g.DrawLine(&slash, cx - S(14), cy - S(14), cx + S(14), cy + S(14));
    }
}

static void round_button(Graphics &g, int id, int cx, int cy, Color back, Color front, int crossed,
                         const WCHAR *label, int enabled) {
    int r = S(30);
    SolidBrush brush(back);
    g.FillEllipse(&brush, cx - r, cy - r, r * 2, r * 2);
    icon(g, id, cx, cy, enabled ? front : Color(110, 255, 255, 255), crossed);
    text(g, label, cx - S(46), cy + r + S(4), S(92), S(20), 12, Color(enabled ? 220 : 110, 255, 255, 255), 0);
    if (enabled) button_add(id, cx - r, cy - r, r * 2, r * 2);
}

/* draw a picture inside the box, keeping its shape */
static void show_picture(HDC dc, const Picture *pic, int x, int y, int w, int h, int mirror) {
    BITMAPINFO bi = {};
    int pw = w, ph = MulDiv(w, pic->h, pic->w);
    if (ph > h) { ph = h; pw = MulDiv(h, pic->w, pic->h); }
    x += (w - pw) / 2;
    y += (h - ph) / 2;
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = pic->w;
    bi.bmiHeader.biHeight = -pic->h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    SetStretchBltMode(dc, HALFTONE);
    SetBrushOrgEx(dc, 0, 0, 0);
    StretchDIBits(dc, mirror ? x + pw - 1 : x, y, mirror ? -pw : pw, ph, 0, 0, pic->w, pic->h,
                  pic->p, &bi, DIB_RGB_COLORS, SRCCOPY);
}

static void microphone_name(WCHAR *out, int cap) {
    WAVEINCAPSW caps;
    int device = audio_device();
    if (device >= 0 && waveInGetDevCapsW((UINT)device, &caps, sizeof caps) == MMSYSERR_NOERROR)
        lstrcpynW(out, caps.szPname, cap);
    else lstrcpynW(out, L"Микрофон по умолчанию", cap);
}

static void paint(HWND h) {
    PAINTSTRUCT ps;
    RECT area;
    HDC screen = BeginPaint(h, &ps);
    GetClientRect(h, &area);
    int w = area.right, hh = area.bottom;
    HDC dc = CreateCompatibleDC(screen);
    HBITMAP bitmap = CreateCompatibleBitmap(screen, w, hh);
    HGDIOBJ old = SelectObject(dc, bitmap);
    nbuttons = 0;
    {
        Graphics g(dc);
        LinearGradientBrush back(Point(0, 0), Point(0, hh), Color(255, 38, 33, 66), Color(255, 14, 15, 26));
        g.FillRectangle(&back, 0, 0, w, hh);
    }
    bool ringing = strcmp(mode, "in") == 0;
    bool talking = strcmp(mode, "talk") == 0;
    bool linked = talking && audio_connected();
    ULONGLONG now = GetTickCount64();
    if (linked && !talk_since) { talk_since = now; heard_at = now; }

    WCHAR status[64];
    if (ringing) lstrcpyW(status, L"Входящий звонок");
    else if (!talking) lstrcpyW(status, L"Звоним…");
    else if (!linked) lstrcpyW(status, L"Соединение…");
    else {
        int sec = (int)((now - talk_since) / 1000);
        wsprintfW(status, L"%02d:%02d", sec / 60, sec % 60);
    }

    int video = 0;
    EnterCriticalSection(&pic_lock);
    if (remote_pic.w && now - remote_pic.when < 4000) {
        show_picture(dc, &remote_pic, 0, 0, w, hh, 0);
        video = 1;
    }
    if (local_pic.w) {
        /* my own picture: small in the corner, or large while there is no other */
        int mirror = cap_source == SRC_CAMERA;
        if (video) show_picture(dc, &local_pic, w - S(226), S(16), S(210), S(140), mirror);
        else show_picture(dc, &local_pic, S(20), S(96), w - S(40), hh - S(290), mirror);
    }
    int own = local_pic.w != 0;
    LeaveCriticalSection(&pic_lock);

    {
        Graphics g(dc);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
        if (!video && !own) {
            int r = S(70), cx = w / 2, cy = hh / 2 - S(130);
            if (ringing || !talking) {              /* rings while waiting */
                int grow = (int)(now % 1400) * S(40) / 1400;
                Pen ring(Color((BYTE)(90 - (now % 1400) * 90 / 1400), 150, 140, 255), (REAL)S(3));
                g.DrawEllipse(&ring, cx - r - grow, cy - r - grow, (r + grow) * 2, (r + grow) * 2);
            }
            LinearGradientBrush face(Point(cx - r, cy - r), Point(cx + r, cy + r),
                                     Color(255, 99, 102, 241), Color(255, 224, 100, 183));
            g.FillEllipse(&face, cx - r, cy - r, r * 2, r * 2);
            WCHAR letter[2] = { peer_name[0] ? peer_name[0] : L'?', 0 };
            CharUpperW(letter);
            text(g, letter, cx - r, cy - r, r * 2, r * 2, 62, Color(255, 255, 255, 255), 1);
            text(g, peer_name, S(20), cy + r + S(24), w - S(40), S(38), 26, Color(255, 255, 255, 255), 1);
            text(g, status, S(20), cy + r + S(62), w - S(40), S(24), 15, Color(190, 255, 255, 255), 0);
        } else {
            int left = S(16);
            rounded(g, left, S(16), S(200), S(54), S(14), Color(150, 0, 0, 0));
            text(g, peer_name, left + S(8), S(20), S(184), S(24), 15, Color(255, 255, 255, 255), 1);
            text(g, status, left + S(8), S(44), S(184), S(20), 13, Color(200, 255, 255, 255), 0);
        }

        /* a dark strip behind the controls */
        SolidBrush shade(Color(video || own ? 140 : 0, 0, 0, 0));
        g.FillRectangle(&shade, 0, hh - S(170), w, S(170));

        int y = hh - S(70);
        if (ringing) {
            round_button(g, B_END, w / 2 - S(80), y, Color(255, 232, 72, 85), Color(255, 255, 255, 255), 0, L"Отклонить", 1);
            round_button(g, B_ACCEPT, w / 2 + S(80), y, Color(255, 46, 190, 110), Color(255, 255, 255, 255), 0, L"Принять", 1);
        } else {
            /* the microphone in use and how loud it hears */
            WCHAR mic[80];
            microphone_name(mic, 70);
            lstrcatW(mic, L"  ▾");
            int chip = S(300), cx = w / 2 - chip / 2, cy = hh - S(160);
            rounded(g, cx, cy, chip, S(40), S(12), Color(60, 255, 255, 255));
            text(g, mic, cx + S(8), cy + S(3), chip - S(16), S(22), 12, Color(230, 255, 255, 255), 0);
            int level = audio_muted() || !talking ? 0 : audio_level();
            rounded(g, cx + S(16), cy + S(29), chip - S(32), S(5), S(2), Color(60, 255, 255, 255));
            if (level > 3)
                rounded(g, cx + S(16), cy + S(29), (chip - S(32)) * level / 100 + S(4), S(5), S(2), Color(255, 74, 222, 128));
            button_add(B_DEVICE, cx, cy, chip, S(40));
            if (level > 3 || audio_muted() || !linked) heard_at = now;
            if (linked && now - heard_at > 6000)
                text(g, L"Микрофон молчит: выберите другой или разрешите доступ в параметрах Windows",
                     S(8), cy - S(26), w - S(16), S(22), 11, Color(255, 255, 196, 87), 0);
            else if (cap_error)
                text(g, cap_error == SRC_CAMERA ? L"Не удалось включить камеру (нет камеры или доступ запрещён)"
                                                : L"Не удалось начать показ экрана",
                     S(8), cy - S(26), w - S(16), S(22), 11, Color(255, 255, 196, 87), 0);
            else if (talking && linked && !vsend)
                text(g, L"Собеседник принимает только звук", S(8), cy - S(26), w - S(16), S(22), 11,
                     Color(255, 255, 196, 87), 0);

            Color off(60, 255, 255, 255), on(255, 255, 255, 255), white(255, 255, 255, 255), dark(255, 30, 30, 48);
            int step = w / 4;
            if (step > S(110)) step = S(110);
            int x = w / 2 - step * 3 / 2;
            int muted = audio_muted();
            int cam = cap_source == SRC_CAMERA && !cap_error;
            int scr = cap_source == SRC_SCREEN && !cap_error;
            int can = vtrack >= 0 && vsend;
            round_button(g, B_MIC, x, y, muted ? on : off, muted ? dark : white, muted,
                         muted ? L"Включить" : L"Микрофон", 1);
            round_button(g, B_CAMERA, x + step, y, cam ? on : off, cam ? dark : white, 0, L"Камера", can);
            round_button(g, B_SCREEN, x + step * 2, y, scr ? on : off, scr ? dark : white, 0, L"Экран", can);
            round_button(g, B_END, x + step * 3, y, Color(255, 232, 72, 85), white, 0, L"Завершить", 1);
        }
    }
    BitBlt(screen, 0, 0, w, hh, dc, 0, 0, SRCCOPY);
    SelectObject(dc, old);
    DeleteObject(bitmap);
    DeleteDC(dc);
    EndPaint(h, &ps);
}

static void tell_script(int key) {
    Event e = {};
    e.kind = "call";
    e.key = key;
    cld_post(e);
}

static void device_menu(HWND h) {
    HMENU menu = CreatePopupMenu();
    WAVEINCAPSW caps;
    UINT n = waveInGetNumDevs();
    AppendMenuW(menu, MF_STRING | (audio_device() < 0 ? MF_CHECKED : 0), 1, L"Микрофон по умолчанию");
    for (UINT i = 0; i < n && i < 30; i++)
        if (waveInGetDevCapsW(i, &caps, sizeof caps) == MMSYSERR_NOERROR)
            AppendMenuW(menu, MF_STRING | (audio_device() == (int)i ? MF_CHECKED : 0), i + 2, caps.szPname);
    POINT p;
    GetCursorPos(&p);
    int pick = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, p.x, p.y, 0, h, 0);
    DestroyMenu(menu);
    if (pick > 0) audio_set_device(pick - 2);
}

static int button_at(int x, int y) {
    POINT p = { x, y };
    for (int i = 0; i < nbuttons; i++)
        if (PtInRect(&buttons[i].r, p)) return buttons[i].id;
    return B_NONE;
}

static void press(HWND h, int id) {
    switch (id) {
    case B_ACCEPT: tell_script(CALL_KEY_ACCEPT); break;
    case B_END: tell_script(CALL_KEY_END); break;
    case B_MIC: audio_set_mute(!audio_muted()); break;
    case B_CAMERA: capture_start(cap_source == SRC_CAMERA && !cap_error ? SRC_NONE : SRC_CAMERA); break;
    case B_SCREEN: capture_start(cap_source == SRC_SCREEN && !cap_error ? SRC_NONE : SRC_SCREEN); break;
    case B_DEVICE: device_menu(h); break;
    }
    InvalidateRect(h, 0, FALSE);
}

static LRESULT CALLBACK call_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT: paint(h); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_TIMER: InvalidateRect(h, 0, FALSE); return 0;
    case WM_SIZE: InvalidateRect(h, 0, FALSE); return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO *m = (MINMAXINFO *)lp;
        m->ptMinTrackSize.x = S(420);
        m->ptMinTrackSize.y = S(620);
        return 0;
    }
    case WM_LBUTTONDOWN: pressed = button_at(GET_X_LPARAM(lp), GET_Y_LPARAM(lp)); SetCapture(h); return 0;
    case WM_LBUTTONUP: {
        int id = button_at(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        ReleaseCapture();
        if (id && id == pressed) press(h, id);
        pressed = 0;
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            POINT p;
            GetCursorPos(&p);
            ScreenToClient(h, &p);
            SetCursor(LoadCursorW(0, button_at(p.x, p.y) ? (LPCWSTR)IDC_HAND : (LPCWSTR)IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_CLOSE: tell_script(CALL_KEY_END); return 0;     /* closing ends the call */
    case WM_DESTROY: KillTimer(h, 1); win = 0; return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static void window_open(void) {
    static int registered;
    if (!registered) {
        GdiplusStartupInput input;
        WNDCLASSEXW wc = {};
        registered = 1;
        GdiplusStartup(&gdiplus, &input, 0);
        HDC screen = GetDC(0);
        dpi = GetDeviceCaps(screen, LOGPIXELSX);
        ReleaseDC(0, screen);
        wc.cbSize = sizeof wc;
        wc.hInstance = GetModuleHandleW(0);
        wc.hCursor = LoadCursorW(0, (LPCWSTR)IDC_ARROW);
        wc.hIcon = LoadIconW(0, (LPCWSTR)IDI_APPLICATION);
        wc.lpfnWndProc = call_proc;
        wc.lpszClassName = L"CloudCall";
        RegisterClassExW(&wc);
    }
    RECT r = { 0, 0, S(480), S(720) };
    AdjustWindowRectEx(&r, WS_OVERLAPPEDWINDOW, FALSE, 0);
    int w = r.right - r.left, h = r.bottom - r.top;
    int max_h = GetSystemMetrics(SM_CYMAXIMIZED) - S(20);
    if (h > max_h) h = max_h;
    int x = (GetSystemMetrics(SM_CXSCREEN) - w) / 2, y = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;
    win = CreateWindowExW(0, L"CloudCall", L"Звонок", WS_OVERLAPPEDWINDOW, x, y < 0 ? 0 : y, w, h,
                          0, 0, GetModuleHandleW(0), 0);
    if (!win) return;
    BOOL dark = TRUE;
    DwmSetWindowAttribute(win, 20 /* dark title bar */, &dark, sizeof dark);
    SetTimer(win, 1, 80, 0);
    ShowWindow(win, SW_SHOWNORMAL);
}

/* name is UTF-8; how is "in", "out", "talk" or "" to close */
extern "C" void video_window(const char *name, const char *how) {
    init_once();
    if (!how[0]) {
        video_stop();
        if (win) DestroyWindow(win);
        mode[0] = 0;
        talk_since = 0;
        return;
    }
    if (strcmp(how, "talk") != 0) talk_since = 0;
    lstrcpynA(mode, how, sizeof mode);
    if (!MultiByteToWideChar(CP_UTF8, 0, name, -1, peer_name, 128)) peer_name[127] = 0;
    if (!win) window_open();
    if (!win) return;
    WCHAR title[160];
    wsprintfW(title, L"Звонок — %s", peer_name);
    SetWindowTextW(win, title);
    if (IsIconic(win)) ShowWindow(win, SW_RESTORE);
    SetForegroundWindow(win);
    InvalidateRect(win, 0, FALSE);
}
