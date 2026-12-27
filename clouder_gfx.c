/* clouder_gfx.c - smooth drawing for Clouder canvases through GDI+:
 * antialiasing, transparency, gradients, soft shadows and PNG/JPG/GIF/BMP images */
#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "clouder_ext.h"
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "clouder_gpu.h"

#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "dwmapi.lib")

/* ---------------------------------------------------------- GDI+ flat API */
/* <gdiplus.h> is C++ only, so the few functions used here are declared */
typedef struct { UINT32 version; void *callback; BOOL no_thread, no_codecs; } StartupInput;
typedef struct { INT x, y, w, h; } Rect;
typedef struct { UINT w, h; INT stride; int format; void *scan0; UINT_PTR reserved; } BitmapData;
typedef void GpGraphics, GpImage;
#define GP(name) int WINAPI name

/* GDI+ only reads picture files here; drawing is done by clouder_gpu.cpp */
GP(GdiplusStartup)(ULONG_PTR *, const StartupInput *, void *);
GP(GdipDeleteGraphics)(GpGraphics *);
GP(GdipSetInterpolationMode)(GpGraphics *, int);
GP(GdipSetPixelOffsetMode)(GpGraphics *, int);
GP(GdipLoadImageFromFile)(const WCHAR *, GpImage **);
GP(GdipDisposeImage)(GpImage *);
GP(GdipGetImageWidth)(GpImage *, UINT *);
GP(GdipGetImageHeight)(GpImage *, UINT *);
GP(GdipCreateBitmapFromScan0)(int, int, int, int, void *, GpImage **);
GP(GdipGetImageGraphicsContext)(GpImage *, GpGraphics **);
GP(GdipDrawImageRectI)(GpGraphics *, GpImage *, int, int, int, int);
GP(GdipGetPropertyItemSize)(GpImage *, ULONG, UINT *);
GP(GdipGetPropertyItem)(GpImage *, ULONG, UINT, void *);
GP(GdipImageRotateFlip)(GpImage *, int);
GP(GdipBitmapLockBits)(GpImage *, const Rect *, UINT, int, BitmapData *);
GP(GdipBitmapUnlockBits)(GpImage *, BitmapData *);

HRESULT WINAPI DwmSetWindowAttribute(HWND, DWORD, const void *, DWORD);

/* from clouder_ui.c */
void *ui_canvas_window(i64 id);             /* HWND of a canvas; stops on a wrong id */
void *ui_window_handle(i64 id);
long long prof_now(void);                   /* F12 frame meter */
void prof_add(int what, long long since);

/* ---------------------------------------------------------- helpers */

static void startup(void) {
    static ULONG_PTR token;
    StartupInput in = { 1, 0, 0, 0 };
    if (!token && GdiplusStartup(&token, &in, 0) != 0) die("gfx: GDI+ is not available", 0);
}

#define OPT(i, fallback) (argc > (i) ? INT(i) : (fallback))
#define F(i) ((float)INT(i))
#define CANVAS ((HWND)ui_canvas_window(INT(0)))

/* ---------------------------------------------------------- shapes */

/* gfx_rect(canvas, x, y, w, h, radius, color, [alpha]) */
FN(f_rect) {
    long long since = prof_now();
    gpu_rect(CANVAS, F(1), F(2), F(3), F(4), F(5), (unsigned)INT(6), (int)OPT(7, 255));
    prof_add(0, since);
    ret_int(out, 0);
}

/* gfx_gradient(canvas, x, y, w, h, radius, color1, color2, [vertical]) */
FN(f_gradient) {
    long long since = prof_now();
    gpu_gradient(CANVAS, F(1), F(2), F(3), F(4), F(5), (unsigned)INT(6), (unsigned)INT(7), OPT(8, 0) != 0);
    prof_add(0, since);
    ret_int(out, 0);
}

/* gfx_border(canvas, x, y, w, h, radius, color, [thickness], [alpha]) */
FN(f_border) {
    long long since = prof_now();
    gpu_border(CANVAS, F(1), F(2), F(3), F(4), F(5), (unsigned)INT(6), (float)OPT(7, 1), (int)OPT(8, 255));
    prof_add(0, since);
    ret_int(out, 0);
}

/* gfx_shadow(canvas, x, y, w, h, radius, size, [strength 0..255]) : draw before the card */
FN(f_shadow) {
    long long since = prof_now();
    gpu_shadow(CANVAS, F(1), F(2), F(3), F(4), F(5), (int)INT(6), (int)OPT(7, 70));
    prof_add(0, since);
    ret_int(out, 0);
}

/* gfx_circle(canvas, center_x, center_y, radius, color, [alpha]) */
FN(f_circle) {
    long long since = prof_now();
    gpu_ellipse(CANVAS, F(1) - F(3), F(2) - F(3), F(3) * 2, F(3) * 2, (unsigned)INT(4), (int)OPT(5, 255));
    prof_add(0, since);
    ret_int(out, 0);
}

/* gfx_line(canvas, x1, y1, x2, y2, color, [width], [alpha]) with round ends */
FN(f_line) {
    long long since = prof_now();
    gpu_line(CANVAS, F(1), F(2), F(3), F(4), (unsigned)INT(5), (float)OPT(6, 1), (int)OPT(7, 255));
    prof_add(0, since);
    ret_int(out, 0);
}

/* ---------------------------------------------------------- text */

static WCHAR *to_wide(const char *s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, 0, 0);
    WCHAR *w = cld_alloc_atomic(((size_t)n + 1) * sizeof(WCHAR));
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}

/* gfx_text(canvas, x, y, w, h, text, size, color, [align 0 1 2], [bold]) */
FN(f_text) {
    long long since = prof_now();
    WCHAR *w = to_wide(STR(5));
    float pad = F(6) / 6;
    gpu_text(CANVAS, w, F(1) + pad, F(2), F(3) - pad * 2, F(4), F(6), OPT(9, 0) != 0,
             (unsigned)INT(7), (int)OPT(8, 0), 1);
    cld_free(w);
    prof_add(2, since);
    ret_int(out, 0);
}

/* gfx_text_width(canvas, text, size, [bold]) */
FN(f_text_width) {
    WCHAR *w = to_wide(STR(1));
    float width = 0, height = 0;
    ui_canvas_window(INT(0));
    gpu_measure(w, F(2), OPT(3, 0) != 0, 0, &width, &height);
    cld_free(w);
    ret_int(out, (i64)(width + F(2) / 3 + 0.999f));
}

/* ---------------------------------------------------------- images */

#define MAX_IMAGES 512
typedef struct { GpuImage gpu; unsigned *pixels; char *path; UINT w, h; i64 limit; } Image;
static Image images[MAX_IMAGES];

static Image *image_of(i64 id) {
    if (id < 1 || id > MAX_IMAGES || !images[id - 1].pixels) die("gfx: no such image", 0);
    return &images[id - 1];
}

typedef struct { ULONG id, length; WORD type; void *value; } Property;

/* phone photos are often stored sideways with a note how to turn them (EXIF) */
static void turn_upright(GpImage *img) {
    UINT size = 0;
    Property *p;
    int turn = 0;
    if (GdipGetPropertyItemSize(img, 0x112, &size) != 0 || size < sizeof *p) return;
    p = cld_alloc(size);
    if (GdipGetPropertyItem(img, 0x112, size, p) == 0 && p->value) {
        WORD o = *(WORD *)p->value;
        turn = o == 3 ? 2 : o == 6 ? 1 : o == 8 ? 3 : 0;
    }
    cld_free(p);
    if (turn) GdipImageRotateFlip(img, turn);
}

/* a smaller copy whose longer side is "limit" pixels; frees the original */
static GpImage *shrink(GpImage *img, UINT limit) {
    UINT w = 0, h = 0, nw, nh;
    GpImage *copy = 0;
    GpGraphics *g = 0;
    GdipGetImageWidth(img, &w);
    GdipGetImageHeight(img, &h);
    if (!w || !h || (w <= limit && h <= limit)) return img;
    if (w > h) { nw = limit; nh = (UINT)((ULONG_PTR)h * limit / w); }
    else { nh = limit; nw = (UINT)((ULONG_PTR)w * limit / h); }
    if (!nw) nw = 1;
    if (!nh) nh = 1;
    if (GdipCreateBitmapFromScan0((int)nw, (int)nh, 0, 0xE200B /* 32 bit PARGB */, 0, &copy) != 0) return img;
    if (GdipGetImageGraphicsContext(copy, &g) != 0) { GdipDisposeImage(copy); return img; }
    GdipSetInterpolationMode(g, 7);
    GdipSetPixelOffsetMode(g, 2);
    GdipDrawImageRectI(g, img, 0, 0, (int)nw, (int)nh);
    GdipDeleteGraphics(g);
    GdipDisposeImage(img);
    return copy;
}

/* decoded pixels of an open picture, in the format the video card takes */
static unsigned *pixels_of(GpImage *img, UINT w, UINT h) {
    Rect all = { 0, 0, 0, 0 };
    BitmapData d;
    unsigned *px;
    UINT y;
    all.w = (INT)w;
    all.h = (INT)h;
    if (GdipBitmapLockBits(img, &all, 1 /* read */, 0xE200B /* 32 bit PARGB */, &d) != 0) return 0;
    px = malloc((size_t)w * h * 4);
    if (px)
        for (y = 0; y < h; y++) memcpy(px + (size_t)y * w, (char *)d.scan0 + (ptrdiff_t)y * d.stride, (size_t)w * 4);
    GdipBitmapUnlockBits(img, &d);
    return px;
}

#define LARGEST 4096                        /* a side every video card accepts */

/* reads a file into pixels; 0 if it cannot be read */
static unsigned *read_picture(const char *path, i64 limit, UINT *w, UINT *h) {
    WCHAR *wpath = to_wide(path);
    GpImage *img = 0;
    unsigned *px;
    startup();
    if (GdipLoadImageFromFile(wpath, &img) != 0 || !img) { cld_free(wpath); return 0; }
    cld_free(wpath);
    turn_upright(img);
    img = shrink(img, limit > 0 && limit < LARGEST ? (UINT)limit : LARGEST);
    GdipGetImageWidth(img, w);
    GdipGetImageHeight(img, h);
    px = pixels_of(img, *w, *h);
    GdipDisposeImage(img);
    return px;
}

/* draw_image: the file at its own size */
int gfx_draw_file(HWND canvas, const char *path, float x, float y) {
    GpuImage m = { 0 };
    UINT w = 0, h = 0;
    unsigned *px = read_picture(path, 0, &w, &h);
    if (!px) return 0;
    m.pixels = px;
    m.w = (int)w;
    m.h = (int)h;
    gpu_image(canvas, &m, x, y, (float)w, (float)h, 0, 255, 2);
    gpu_forget(&m);
    free(px);
    return 1;
}

/* img_load(path, [max_side]) -> id, or 0 if the file cannot be read.
 * The same path and size is loaded only once. */
FN(f_img_load) {
    const char *path = STR(0);
    i64 limit = OPT(1, 0);
    int i, at = -1;
    unsigned *px;
    for (i = 0; i < MAX_IMAGES; i++) {
        if (images[i].pixels && images[i].limit == limit && strcmp(images[i].path, path) == 0) {
            ret_int(out, i + 1);
            return;
        }
        if (!images[i].pixels && at < 0) at = i;
    }
    if (at < 0) die("gfx: too many images, free some with img_free", 0);
    px = read_picture(path, limit, &images[at].w, &images[at].h);
    if (!px) { ret_int(out, 0); return; }
    images[at].pixels = px;
    images[at].limit = limit;
    images[at].path = malloc(strlen(path) + 1);
    if (!images[at].path) die("out of memory", 0);
    memcpy(images[at].path, path, strlen(path) + 1);
    images[at].gpu.pixels = px;
    images[at].gpu.w = (int)images[at].w;
    images[at].gpu.h = (int)images[at].h;
    ret_int(out, at + 1);
}

FN(f_img_free) {
    Image *m = image_of(INT(0));
    (void)argc;
    gpu_forget(&m->gpu);
    free(m->pixels);
    free(m->path);
    memset(m, 0, sizeof *m);
    ret_int(out, 0);
}

FN(f_img_size) {
    Image *m = image_of(INT(0));
    Arr *a = cld_array();
    (void)argc;
    cld_push_val(a, m->w, V_INT);
    cld_push_val(a, m->h, V_INT);
    ret_arr(out, a);
}

/* gfx_image(canvas, image, x, y, w, h, [radius], [alpha], [mode])
 * mode 0: fill the box and crop the rest; 1: fit inside the box; 2: stretch */
FN(f_image) {
    Image *m = image_of(INT(1));
    long long since = prof_now();
    gpu_image(CANVAS, &m->gpu, F(2), F(3), F(4), F(5), (float)OPT(6, 0), (int)OPT(7, 255), (int)OPT(8, 0));
    prof_add(0, since);
    ret_int(out, 0);
}

/* ui_dark(window, on): dark title bar (Windows 10 2004 and newer) */
FN(f_dark) {
    HWND h = ui_window_handle(INT(0));
    BOOL on = INT(1) != 0;
    (void)argc;
    DwmSetWindowAttribute(h, 20, &on, sizeof on);
    ret_int(out, 0);
}

#include <winhttp.h>
#include <mmsystem.h>
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "winmm.lib")
static void w8(const char *s, WCHAR *d, int n) { if (!MultiByteToWideChar(CP_UTF8, 0, s, -1, d, n)) d[0] = 0; }

/* veld_mci(command): audio record and playback */
FN(f_mci) { WCHAR c[1500]; w8(STR(0), c, 1500); ret_int(out, mciSendStringW(c, 0, 0, 0)); }

/* veld_video(window, path): play inside our own window; "" closes */
static HWND video_box;
FN(f_video) {
    WCHAR path[1024], cmd[1500]; w8(STR(1), path, 1024);
    mciSendStringW(L"close vid", 0, 0, 0);
    if (video_box) { DestroyWindow(video_box); video_box = 0; }
    ret_int(out, 0);
    if (!path[0]) return;
    HWND win = (HWND)ui_window_handle(INT(0)); RECT r; GetClientRect(win, &r);
    video_box = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_BLACKRECT, 0, 60, r.right, r.bottom - 60, win, 0, GetModuleHandleW(0), 0);
    SetWindowPos(video_box, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    wsprintfW(cmd, L"open \"%s\" type mpegvideo alias vid parent %Iu style child", path, (UINT_PTR)video_box);
    MCIERROR e = mciSendStringW(cmd, 0, 0, 0);
    if (!e) {
        wsprintfW(cmd, L"put vid window at 0 0 %d %d", (int)r.right, (int)r.bottom - 60);
        mciSendStringW(cmd, 0, 0, 0); e = mciSendStringW(L"play vid", 0, 0, 0);
    }
    if (e) { DestroyWindow(video_box); video_box = 0; }
    ret_int(out, e);
}

/* veld_post(url, path, token): send a file as the raw https body, returns the status */
FN(f_post) {
    WCHAR url[2048], path[1024], tok[200], host[256], head[320];
    w8(STR(0), url, 2048); w8(STR(1), path, 1024); w8(STR(2), tok, 200);
    URL_COMPONENTS u = { sizeof u }; u.lpszHostName = host; u.dwHostNameLength = 256; u.dwUrlPathLength = 1;
    DWORD status = 0, len = sizeof status, got, sent; static char buf[65536];
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING, 0, 0);
    if (f != INVALID_HANDLE_VALUE && WinHttpCrackUrl(url, 0, 0, &u) && u.nScheme == INTERNET_SCHEME_HTTPS) {
        DWORD size = GetFileSize(f, 0);
        HINTERNET s = WinHttpOpen(L"Veld", 0, 0, 0, 0), c = s ? WinHttpConnect(s, host, u.nPort, 0) : 0;
        HINTERNET r = c ? WinHttpOpenRequest(c, L"POST", u.lpszUrlPath, 0, 0, 0, WINHTTP_FLAG_SECURE) : 0;
        wsprintfW(head, L"Authorization: Bearer %s\r\nContent-Type: application/octet-stream\r\n", tok);
        if (r && size <= 100u * 1024 * 1024 && WinHttpSendRequest(r, head, (DWORD)-1, 0, 0, size, 0)) {
            int ok = 1;
            while (ok && ReadFile(f, buf, sizeof buf, &got, 0) && got) ok = WinHttpWriteData(r, buf, got, &sent);
            if (ok && WinHttpReceiveResponse(r, 0)) WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, 0, &status, &len, 0);
        }
        if (r) WinHttpCloseHandle(r); if (c) WinHttpCloseHandle(c); if (s) WinHttpCloseHandle(s);
    }
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    ret_int(out, status);
}

/* ui_window_mode(window, mode): 1 maximize, 2 switch full screen on and off */
FN(f_window_mode) {
    static WINDOWPLACEMENT before = { sizeof before };
    static LONG style;
    HWND h = ui_window_handle(INT(0));
    ret_int(out, 0);
    if (INT(1) == 1) { ShowWindow(h, SW_MAXIMIZE); return; }
    if (!style) {
        MONITORINFO m = { sizeof m };
        style = GetWindowLongW(h, GWL_STYLE);
        GetWindowPlacement(h, &before);
        GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &m);
        SetWindowLongW(h, GWL_STYLE, style & ~WS_OVERLAPPEDWINDOW);
        SetWindowPos(h, HWND_TOP, m.rcMonitor.left, m.rcMonitor.top,
                     m.rcMonitor.right - m.rcMonitor.left, m.rcMonitor.bottom - m.rcMonitor.top, SWP_FRAMECHANGED);
    } else {
        SetWindowLongW(h, GWL_STYLE, style);
        style = 0;
        SetWindowPlacement(h, &before);
        SetWindowPos(h, 0, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
    }
}

/* ui_caption(window, background, text): title bar colours (Windows 11) */
FN(f_caption) {
    HWND h = ui_window_handle(INT(0));
    COLORREF bg = RGB((INT(1) >> 16) & 255, (INT(1) >> 8) & 255, INT(1) & 255);
    COLORREF fg = RGB((INT(2) >> 16) & 255, (INT(2) >> 8) & 255, INT(2) & 255);
    DwmSetWindowAttribute(h, 35, &bg, sizeof bg);
    DwmSetWindowAttribute(h, 36, &fg, sizeof fg);
    ret_int(out, 0);
}

/* gfx_icon(canvas, image, x, y, size, color): a white picture painted in any colour */
FN(f_icon) {
    Image *m = image_of(INT(1));
    long long since = prof_now();
    gpu_icon(CANVAS, &m->gpu, F(2), F(3), F(4), (unsigned)INT(5));
    prof_add(0, since);
    ret_int(out, 0);
}

/* ui_date(ms since 1970, mode): local "HH:MM" (0) or "D month" (1) */
FN(f_date) {
    static const char *months[] = { "января", "февраля", "марта", "апреля", "мая", "июня", "июля", "августа", "сентября", "октября", "ноября", "декабря" };
    ULONGLONG when = (ULONGLONG)INT(0) * 10000 + 116444736000000000ULL;
    FILETIME ft = { (DWORD)when, (DWORD)(when >> 32) };
    SYSTEMTIME utc, loc;
    char out_text[48] = "";
    if (INT(0) > 0 && FileTimeToSystemTime(&ft, &utc) && SystemTimeToTzSpecificLocalTime(0, &utc, &loc)) {
        if (INT(1)) wsprintfA(out_text, "%d %s", loc.wDay, months[loc.wMonth - 1]);
        else wsprintfA(out_text, "%02d:%02d", loc.wHour, loc.wMinute);
    }
    ret_str(out, out_text);
}

/* gfx_glass(canvas, x, y, w, h, radius): blur of what is already drawn */
FN(f_glass) {
    long long since = prof_now();
    gpu_glass(CANVAS, F(1), F(2), F(3), F(4), F(5));
    prof_add(1, since);
    ret_int(out, 0);
}

/* veld_text(canvas, x, y, width, height, text, size, color) */
FN(f_vtext) {
    static WCHAR wtext[8192];
    long long since = prof_now();
    if (!MultiByteToWideChar(CP_UTF8, 0, STR(5), -1, wtext, 8192)) wtext[0] = 0;
    gpu_text(CANVAS, wtext, F(1), F(2), F(3), F(4), F(6), 0, (unsigned)INT(7), 0, 0);
    prof_add(2, since);
    ret_int(out, 0);
}

const CldEntry gfx_functions[] = {
    { "veld_text", f_vtext, 8, 8 }, { "ui_date", f_date, 2, 2 },
    { "ui_window_mode", f_window_mode, 2, 2 }, { "ui_caption", f_caption, 3, 3 }, { "gfx_icon", f_icon, 6, 6 },
    { "gfx_glass", f_glass, 6, 6 }, { "veld_mci", f_mci, 1, 1 }, { "veld_video", f_video, 2, 2 }, { "veld_post", f_post, 3, 3 },
    { "gfx_rect", f_rect, 7, 8 },           { "gfx_gradient", f_gradient, 8, 9 },
    { "gfx_border", f_border, 7, 9 },       { "gfx_shadow", f_shadow, 7, 8 },
    { "gfx_circle", f_circle, 5, 6 },       { "gfx_line", f_line, 6, 8 },
    { "gfx_text", f_text, 8, 10 },          { "gfx_text_width", f_text_width, 3, 4 },
    { "img_load", f_img_load, 1, 2 },       { "img_free", f_img_free, 1, 1 },
    { "img_size", f_img_size, 1, 1 },       { "gfx_image", f_image, 6, 9 },
    { "ui_dark", f_dark, 2, 2 },
    { 0, 0, 0, 0 }
};
