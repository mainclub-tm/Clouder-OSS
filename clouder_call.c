/* clouder_call.c - voice calls for Clouder: WebRTC (libdatachannel) + Opus + WinMM.
 * Signalling is done by the script: it carries the SDP text between the two sides.
 * The call window, camera and screen sharing are in clouder_video.cpp.
 *
 *   call_offer([ice])         -> offer SDP   (caller)
 *   call_answer(offer, [ice]) -> answer SDP  (callee)
 *   call_accept(answer)                      (caller)
 *   call_state() -> "idle" "connecting" "connected" "disconnected" "failed" "closed"
 *   call_mute(on)   call_hangup()
 *   call_window(name, mode)   mode "in" "out" "talk"; "" closes the window.
 *                             Its buttons come back as events "call": key 1 accept, 2 end.
 *
 * Audio threads use only the C heap: the collected heap is not thread safe.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <stdio.h>
#include <stdint.h>
#include <rtc/rtc.h>
#include <opus/opus.h>
#include "clouder_ext.h"
#include "clouder_video.h"

#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "datachannel.lib")
#pragma comment(lib, "opus.lib")

#define RATE 48000
#define FRAME 960                   /* 20 ms mono */
#define IN_BUFS 8
#define OUT_BUFS 3
#define RING (FRAME * 12)           /* at most 240 ms waiting to be played */
#define SDP_MAX 16384
#define DEFAULT_ICE "stun:stun.l.google.com:19302"

static int pc = -1, track = -1;
static int payload = 111;
static int video = -1, video_payload = 96;
static int channel = -1;                    /* "state": tells the web version what we show */
static volatile LONG shown;                 /* 0 nothing, 1 camera, 2 screen */
static volatile LONG level;                 /* loudness of the microphone, 0..100 */
static int mic_device = -1;                 /* -1: the default one */
static volatile LONG state, gathered, muted, running;

static HANDLE audio_thread, wake;
static HWAVEIN mic;
static HWAVEOUT speaker;
static WAVEHDR in_hdr[IN_BUFS], out_hdr[OUT_BUFS];
static short in_pcm[IN_BUFS][FRAME], out_pcm[OUT_BUFS][FRAME];

static CRITICAL_SECTION ring_lock;
static short ring[RING];
static int ring_head, ring_count, ring_primed;

static OpusEncoder *encoder;
static OpusDecoder *decoder;
static int last_seq = -1;

/* ---------------------------------------------------------- playback queue */

static void ring_put(const short *p, int n) {
    int i;
    EnterCriticalSection(&ring_lock);
    for (i = 0; i < n; i++) {
        if (ring_count == RING) { ring_head = (ring_head + 1) % RING; ring_count--; }
        ring[(ring_head + ring_count) % RING] = p[i];
        ring_count++;
    }
    LeaveCriticalSection(&ring_lock);
}

static void ring_get(short *p, int n) {
    int i;
    EnterCriticalSection(&ring_lock);
    if (!ring_primed && ring_count >= FRAME * 3) ring_primed = 1;   /* jitter buffer */
    for (i = 0; i < n; i++) {
        if (ring_primed && ring_count) {
            p[i] = ring[ring_head];
            ring_head = (ring_head + 1) % RING;
            ring_count--;
        } else p[i] = 0;
    }
    if (!ring_count) ring_primed = 0;
    LeaveCriticalSection(&ring_lock);
}

/* ---------------------------------------------------------- audio thread */

static DWORD WINAPI audio_loop(LPVOID arg) {
    unsigned char packet[1500];
    uint32_t stamp = 0;
    int next_in = 0, next_out = 0;
    (void)arg;
    while (running) {
        WaitForSingleObject(wake, 10);
        while (in_hdr[next_in].dwFlags & WHDR_DONE) {
            WAVEHDR *h = &in_hdr[next_in];
            const short *heard = (const short *)h->lpData;
            int i, peak = 0;
            for (i = 0; i < FRAME; i++) {
                int a = heard[i] < 0 ? -heard[i] : heard[i];
                if (a > peak) peak = a;
            }
            for (i = 0; peak > 150; i++) peak = peak * 3 / 4;     /* a logarithmic scale */
            peak = i * 100 / 19;
            InterlockedExchange(&level, peak > level ? (peak > 100 ? 100 : peak) : level * 7 / 8);
            if (muted) memset(h->lpData, 0, FRAME * sizeof(short));
            if (track >= 0 && rtcIsOpen(track)) {
                int n = opus_encode(encoder, (const short *)h->lpData, FRAME, packet, sizeof packet);
                if (n > 0) {
                    rtcSetTrackRtpTimestamp(track, stamp);
                    rtcSendMessage(track, (const char *)packet, n);
                }
            }
            stamp += FRAME;
            h->dwFlags &= ~WHDR_DONE;
            waveInAddBuffer(mic, h, sizeof *h);
            next_in = (next_in + 1) % IN_BUFS;
        }
        while (out_hdr[next_out].dwFlags & WHDR_DONE) {
            WAVEHDR *h = &out_hdr[next_out];
            ring_get((short *)h->lpData, FRAME);
            h->dwFlags &= ~WHDR_DONE;
            waveOutWrite(speaker, h, sizeof *h);
            next_out = (next_out + 1) % OUT_BUFS;
        }
    }
    return 0;
}

static void audio_stop(void) {
    int i;
    if (audio_thread) {
        InterlockedExchange(&running, 0);
        SetEvent(wake);
        WaitForSingleObject(audio_thread, INFINITE);
        CloseHandle(audio_thread);
        audio_thread = 0;
    }
    if (mic) {
        waveInReset(mic);
        for (i = 0; i < IN_BUFS; i++) waveInUnprepareHeader(mic, &in_hdr[i], sizeof in_hdr[i]);
        waveInClose(mic);
        mic = 0;
    }
    if (speaker) {
        waveOutReset(speaker);
        for (i = 0; i < OUT_BUFS; i++) waveOutUnprepareHeader(speaker, &out_hdr[i], sizeof out_hdr[i]);
        waveOutClose(speaker);
        speaker = 0;
    }
}

static int audio_start(void) {
    WAVEFORMATEX f = { 0 };
    UINT device = mic_device < 0 ? WAVE_MAPPER : (UINT)mic_device;
    int i;
    f.wFormatTag = WAVE_FORMAT_PCM;
    f.nChannels = 1;
    f.nSamplesPerSec = RATE;
    f.wBitsPerSample = 16;
    f.nBlockAlign = 2;
    f.nAvgBytesPerSec = RATE * 2;
    if (waveInOpen(&mic, device, &f, (DWORD_PTR)wake, 0, CALLBACK_EVENT)) {
        /* the chosen microphone was unplugged: take the default one */
        if (device == WAVE_MAPPER || waveInOpen(&mic, WAVE_MAPPER, &f, (DWORD_PTR)wake, 0, CALLBACK_EVENT)) {
            mic = 0;
            return 0;
        }
        mic_device = -1;
    }
    if (waveOutOpen(&speaker, WAVE_MAPPER, &f, (DWORD_PTR)wake, 0, CALLBACK_EVENT)) {
        speaker = 0;
        audio_stop();
        return 0;
    }
    for (i = 0; i < IN_BUFS; i++) {
        memset(&in_hdr[i], 0, sizeof in_hdr[i]);
        in_hdr[i].lpData = (LPSTR)in_pcm[i];
        in_hdr[i].dwBufferLength = FRAME * sizeof(short);
        waveInPrepareHeader(mic, &in_hdr[i], sizeof in_hdr[i]);
        waveInAddBuffer(mic, &in_hdr[i], sizeof in_hdr[i]);
    }
    for (i = 0; i < OUT_BUFS; i++) {
        memset(&out_hdr[i], 0, sizeof out_hdr[i]);
        memset(out_pcm[i], 0, sizeof out_pcm[i]);
        out_hdr[i].lpData = (LPSTR)out_pcm[i];
        out_hdr[i].dwBufferLength = FRAME * sizeof(short);
        waveOutPrepareHeader(speaker, &out_hdr[i], sizeof out_hdr[i]);
        waveOutWrite(speaker, &out_hdr[i], sizeof out_hdr[i]);
    }
    waveInStart(mic);
    InterlockedExchange(&running, 1);
    audio_thread = CreateThread(0, 0, audio_loop, 0, 0, 0);
    return audio_thread != 0;
}

/* ---------------------------------------------------------- for the window */

void audio_set_mute(int on) { InterlockedExchange(&muted, on != 0); }
int audio_muted(void) { return muted != 0; }
int audio_level(void) { return level; }
int audio_connected(void) { return pc >= 0 && state == RTC_CONNECTED; }
int audio_device(void) { return mic_device; }
void audio_set_device(int device) {
    mic_device = device;
    if (pc < 0) return;
    audio_stop();
    audio_start();
}

/* ---------------------------------------------------------- libdatachannel */

static void RTC_API on_state(int id, rtcState s, void *user) {
    (void)id; (void)user;
    InterlockedExchange(&state, (LONG)s);
}

static void RTC_API on_gathering(int id, rtcGatheringState s, void *user) {
    (void)id; (void)user;
    if (s == RTC_GATHERING_COMPLETE) InterlockedExchange(&gathered, 1);
}

/* an RTP packet arrived: strip the header and decode */
static void RTC_API on_packet(int id, const char *data, int size, void *user) {
    const unsigned char *p = (const unsigned char *)data;
    short pcm[FRAME * 6];
    int head, seq, n, gap;
    (void)id; (void)user;
    if (size < 12 || (p[0] >> 6) != 2 || (p[1] & 127) != payload) return;
    head = 12 + 4 * (p[0] & 15);
    if (p[0] & 16) {
        if (size < head + 4) return;
        head += 4 + 4 * ((p[head + 2] << 8) | p[head + 3]);
    }
    if (p[0] & 32) size -= p[size - 1];
    if (size <= head) return;
    seq = (p[2] << 8) | p[3];
    if (last_seq >= 0) {
        gap = (seq - last_seq) & 0xFFFF;
        if (gap == 0 || gap > 0x8000) return;           /* old or repeated */
        for (; gap > 1 && gap <= 4; gap--) {            /* hide short losses */
            n = opus_decode(decoder, 0, 0, pcm, FRAME, 0);
            if (n > 0) ring_put(pcm, n);
        }
    }
    last_seq = seq;
    n = opus_decode(decoder, p + head, size - head, pcm, FRAME * 6, 0);
    if (n > 0) ring_put(pcm, n);
}

static void RTC_API on_video(int id, const char *data, int size, void *user) {
    (void)id; (void)user;
    video_rtp((const unsigned char *)data, size);
}

/* the web version shows our picture only after this message */
static void send_state(void) {
    char text[64];
    if (channel < 0 || !rtcIsOpen(channel)) return;     /* sent again on open */
    snprintf(text, sizeof text, "{\"video\":%s,\"screen\":%s}",
             shown ? "true" : "false", shown == 2 ? "true" : "false");
    rtcSendMessage(channel, text, -1);                  /* -1: a text message */
}

void call_show_state(int camera, int screen) {
    InterlockedExchange(&shown, screen ? 2 : camera ? 1 : 0);
    send_state();
}

static void RTC_API on_channel_open(int id, void *user) {
    (void)id; (void)user;
    send_state();
}

/* the same channel as in the web version: negotiated, number 0 */
static void add_channel(void) {
    rtcDataChannelInit init;
    memset(&init, 0, sizeof init);
    init.negotiated = true;
    init.manualStream = true;
    init.stream = 0;
    channel = rtcCreateDataChannelEx(pc, "state", &init);
    if (channel >= 0) rtcSetOpenCallback(channel, on_channel_open);
}

static void hangup(void) {
    video_stop();
    audio_stop();
    if (channel >= 0) { rtcDeleteDataChannel(channel); channel = -1; }
    shown = 0;
    if (video >= 0) { rtcDeleteTrack(video); video = -1; }
    if (track >= 0) { rtcDeleteTrack(track); track = -1; }
    if (pc >= 0) { rtcDeletePeerConnection(pc); pc = -1; }
    if (encoder) { opus_encoder_destroy(encoder); encoder = 0; }
    if (decoder) { opus_decoder_destroy(decoder); decoder = 0; }
    ring_head = ring_count = ring_primed = 0;
    last_seq = -1;
    state = gathered = muted = 0;
    level = 0;
}

static void fail(const char *message) {
    hangup();
    die(message, 0);
}

static void prepare(const char *ice) {
    static int ready;
    static char list[2048];
    const char *servers[8];
    char *line;
    int count = 0;
    rtcConfiguration config;
    int error = 0;
    if (!ready) {
        InitializeCriticalSection(&ring_lock);
        wake = CreateEventW(0, FALSE, FALSE, 0);
        ready = 1;
    }
    hangup();
    memset(&config, 0, sizeof config);
    snprintf(list, sizeof list, "%s", ice);
    for (line = strtok(list, "\r\n"); line && count < 8; line = strtok(0, "\r\n")) servers[count++] = line;
    config.iceServers = servers;
    config.iceServersCount = count;
    pc = rtcCreatePeerConnection(&config);
    if (pc < 0) fail("call: cannot create a connection");
    rtcSetStateChangeCallback(pc, on_state);
    rtcSetGatheringStateChangeCallback(pc, on_gathering);
    encoder = opus_encoder_create(RATE, 1, OPUS_APPLICATION_VOIP, &error);
    if (error) fail("call: opus encoder failed");
    decoder = opus_decoder_create(RATE, 1, &error);
    if (error) fail("call: opus decoder failed");
}

static void add_audio(const char *mid) {
    rtcTrackInit init;
    rtcPacketizerInit pack;
    uint32_t ssrc = (uint32_t)GetTickCount64() | 1;
    memset(&init, 0, sizeof init);
    init.direction = RTC_DIRECTION_SENDRECV;
    init.codec = RTC_CODEC_OPUS;
    init.payloadType = payload;
    init.ssrc = ssrc;
    init.mid = mid;
    init.name = "veld-audio";
    init.msid = "veld";
    init.trackId = "audio";
    track = rtcAddTrackEx(pc, &init);
    if (track < 0) fail("call: cannot add an audio track");
    memset(&pack, 0, sizeof pack);
    pack.ssrc = ssrc;
    pack.cname = "veld-audio";
    pack.payloadType = (uint8_t)payload;
    pack.clockRate = RATE;
    if (rtcSetOpusPacketizer(track, &pack) < 0) fail("call: cannot set up Opus RTP");
    rtcChainRtcpSrReporter(track);
    rtcChainRtcpReceivingSession(track);
    rtcSetMessageCallback(track, on_packet);
}

static void add_video(const char *mid) {
    rtcTrackInit init;
    memset(&init, 0, sizeof init);
    init.direction = RTC_DIRECTION_SENDRECV;
    init.codec = RTC_CODEC_H264;
    init.payloadType = video_payload;
    init.ssrc = (uint32_t)GetTickCount64() * 2654435761u;
    init.mid = mid;
    init.name = "veld-video";
    init.msid = "veld";
    init.trackId = "video";
    video = rtcAddTrackEx(pc, &init);
    if (video < 0) return;                  /* the call goes on with sound only */
    rtcChainRtcpReceivingSession(video);
    rtcChainRtcpNackResponder(video, 512);
    rtcSetMessageCallback(video, on_video);
}

/* the video section of an SDP: 1 if it has H.264 and is not switched off;
 * fills the mid and the payload number (packetization-mode=1 preferred) */
static int read_video(const char *sdp, char *mid, size_t cap, int *number) {
    static char part[SDP_MAX];
    const char *m = strstr(sdp, "m=video"), *end, *p;
    size_t n;
    int port = 0, found = -1;
    if (!m) return 0;
    end = strstr(m + 1, "\nm=");
    n = end ? (size_t)(end - m) : strlen(m);
    if (n >= sizeof part) n = sizeof part - 1;
    memcpy(part, m, n);
    part[n] = 0;
    if (sscanf(part, "m=video %d", &port) != 1 || port == 0 || strstr(part, "a=inactive")) return 0;
    n = 0;
    p = strstr(part, "a=mid:");
    if (p) for (p += 6; *p && *p != '\r' && *p != '\n' && n + 1 < cap; p++) mid[n++] = *p;
    if (!n) mid[n++] = '1';
    mid[n] = 0;
    for (p = strstr(part, "a=rtpmap:"); p; p = strstr(p + 9, "a=rtpmap:")) {
        int num;
        char name[32], line[32];
        const char *fmtp, *mode, *eol;
        if (sscanf(p + 9, "%d %31[^/]", &num, name) != 2 || _stricmp(name, "H264") != 0) continue;
        if (found < 0) found = num;
        snprintf(line, sizeof line, "a=fmtp:%d ", num);
        fmtp = strstr(part, line);
        if (!fmtp) continue;
        eol = strchr(fmtp, '\n');
        mode = strstr(fmtp, "packetization-mode=1");
        if (!mode || (eol && mode > eol)) continue;
        found = num;
        mode = strstr(fmtp, "profile-level-id=42");       /* baseline is the best match */
        if (mode && (!eol || mode < eol)) break;
    }
    if (found < 0) return 0;
    *number = found;
    return 1;
}

/* wait for all network candidates, then return the whole SDP */
static void local_sdp(Val *out) {
    static char sdp[SDP_MAX];
    ULONGLONG end = GetTickCount64() + 6000;
    while (!gathered && GetTickCount64() < end) { ui_pump(); ui_idle(10); }
    if (rtcGetLocalDescription(pc, sdp, sizeof sdp) < 0) fail("call: no local description");
    ret_str(out, sdp);
}

/* the mid of the audio section and the number Opus has in the offer */
static void read_offer(const char *sdp, char *mid, size_t cap) {
    const char *m = strstr(sdp, "m=audio"), *p;
    size_t n = 0;
    if (!m) fail("call: the offer has no audio");
    p = strstr(m, "a=mid:");
    if (p) for (p += 6; *p && *p != '\r' && *p != '\n' && n + 1 < cap; p++) mid[n++] = *p;
    if (!n) mid[n++] = '0';
    mid[n] = 0;
    for (p = strstr(m, "a=rtpmap:"); p; p = strstr(p + 9, "a=rtpmap:")) {
        int number;
        char name[32];
        if (sscanf(p + 9, "%d %31[^/]", &number, name) == 2 && _stricmp(name, "opus") == 0) {
            payload = number;
            return;
        }
    }
    fail("call: the offer has no Opus");
}

/* ---------------------------------------------------------- script functions */

FN(f_offer) {
    const char *ice = argc > 0 ? STR(0) : DEFAULT_ICE;
    payload = 111;
    video_payload = 96;
    prepare(ice);
    add_audio("0");
    add_video("1");
    add_channel();                          /* after the tracks */
    if (rtcSetLocalDescription(pc, "offer") < 0) fail("call: cannot make an offer");
    if (!audio_start()) { hangup(); ret_str(out, ""); return; }
    local_sdp(out);
}

FN(f_answer) {
    const char *offer = STR(0);
    const char *ice = argc > 1 ? STR(1) : DEFAULT_ICE;
    char mid[64];
    prepare(ice);
    read_offer(offer, mid, sizeof mid);
    add_audio(mid);
    if (read_video(offer, mid, sizeof mid, &video_payload)) add_video(mid);
    if (rtcSetRemoteDescription(pc, offer, "offer") < 0) fail("call: bad offer");
    if (!audio_start()) { hangup(); ret_str(out, ""); return; }
    /* only if the caller offered it: otherwise there would be a new negotiation */
    if (strstr(offer, "m=application")) add_channel();
    if (video >= 0) video_track(video, video_payload, 1);
    local_sdp(out);
}

FN(f_accept) {
    const char *answer = STR(0);
    (void)argc;
    if (pc < 0) die("call: there is no outgoing call", 0);
    if (rtcSetRemoteDescription(pc, answer, "answer") < 0) { ret_int(out, 0); return; }
    if (video >= 0) {
        char mid[64];
        int number = video_payload;
        /* the other side may take sound only: then camera and screen stay off */
        int ok = read_video(answer, mid, sizeof mid, &number);
        if (ok) video_payload = number;
        video_track(video, video_payload, ok);
    }
    ret_int(out, 1);
}

FN(f_state) {
    const char *name = "idle";
    (void)argc; (void)v; (void)t;
    if (pc >= 0) {
        switch (state) {
        case RTC_CONNECTED: name = "connected"; break;
        case RTC_DISCONNECTED: name = "disconnected"; break;
        case RTC_FAILED: name = "failed"; break;
        case RTC_CLOSED: name = "closed"; break;
        default: name = "connecting";
        }
    }
    ret_str(out, name);
}

FN(f_mute) {
    InterlockedExchange(&muted, INT(0) != 0);
    ret_int(out, 0);
}

FN(f_hangup) {
    (void)argc; (void)v; (void)t;
    hangup();
    ret_int(out, 0);
}

FN(f_call_window) {
    (void)argc;
    video_window(STR(0), STR(1));
    ret_int(out, 0);
}

const CldEntry call_functions[] = {
    { "call_offer", f_offer, 0, 1 },
    { "call_answer", f_answer, 1, 2 },
    { "call_accept", f_accept, 1, 1 },
    { "call_state", f_state, 0, 0 },
    { "call_mute", f_mute, 1, 1 },
    { "call_hangup", f_hangup, 0, 0 },
    { "call_window", f_call_window, 2, 2 },
    { 0, 0, 0, 0 }
};
