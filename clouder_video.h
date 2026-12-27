/* clouder_video.h - call window, camera, screen share and H.264 for clouder_call.c */
#ifndef CLOUDER_VIDEO_H
#define CLOUDER_VIDEO_H

#ifdef __cplusplus
extern "C" {
#endif

/* keys of the "call" event the window sends to the script */
enum { CALL_KEY_ACCEPT = 1, CALL_KEY_END = 2 };

/* video side (clouder_video.cpp) */
void video_window(const char *name, const char *mode);  /* "in" "out" "talk", "" closes */
void video_track(int track, int payload, int can_send);  /* track -1: no video in this call */
void video_rtp(const unsigned char *data, int size);    /* an incoming RTP packet */
void video_stop(void);                                  /* stop capture and decoding */

/* audio side (clouder_call.c) */
void call_show_state(int camera, int screen);  /* what the other side should show */
void audio_set_mute(int on);
int audio_muted(void);
int audio_level(void);              /* microphone loudness 0..100 */
int audio_connected(void);
int audio_device(void);             /* -1: the default microphone */
void audio_set_device(int device);

#ifdef __cplusplus
}
#endif
#endif
