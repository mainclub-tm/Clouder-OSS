#ifndef CLOUDER_GPU_H
#define CLOUDER_GPU_H

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

#ifdef _WIN32
typedef struct CldGpuCanvas {
    HWND hwnd;
    void *impl;
} CldGpuCanvas;
#endif

typedef struct GpuImage {
    void *texture;
    void *owner;
    unsigned generation;
    unsigned *pixels;
    int w;
    int h;
} GpuImage;

/* the rest is the Direct2D back end; Unix has its own in clouder_gpu_unix.h */
#ifdef _WIN32
void gpu_scale(int dpi);
int  gpu_hardware(void);
void gpu_forget(GpuImage *m);

void gpu_drop(HWND hwnd);
void gpu_present(HWND hwnd);
void gpu_clear(HWND h, unsigned rgb);
void gpu_rect(HWND h, float x, float y, float w, float ht, float r, unsigned rgb, int alpha);
void gpu_gradient(HWND h, float x, float y, float w, float ht, float r, unsigned a, unsigned b, int vertical);
void gpu_border(HWND h, float x, float y, float w, float ht, float r, unsigned rgb, float thick, int alpha);
void gpu_shadow(HWND h, float x, float y, float w, float ht, float r, int size, int strength);
void gpu_ellipse(HWND h, float x, float y, float w, float ht, unsigned rgb, int alpha);
void gpu_line(HWND h, float x1, float y1, float x2, float y2, unsigned rgb, float width, int alpha);
void gpu_triangle(HWND h, float x1, float y1, float x2, float y2, float x3, float y3, unsigned rgb, int alpha);
void gpu_text(HWND h, const WCHAR *s, float x, float y, float w, float ht, float size, int bold, unsigned rgb, int align, int middle);
void gpu_measure(const WCHAR *s, float size, int bold, float max_width, float *w, float *h);
void gpu_glass(HWND h, float x, float y, float w, float ht, float r);
int  gpu_3d(HWND h, const int *in, unsigned count);
void gpu_image(HWND h, GpuImage *m, float x, float y, float w, float ht, float r, int alpha, int mode);
void gpu_icon(HWND h, GpuImage *m, float x, float y, float size, unsigned rgb);
#endif

#ifdef __cplusplus
}
#endif

#endif
