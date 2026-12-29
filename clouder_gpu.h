/* clouder_gpu.h - canvas drawing on the video card (Direct2D + DirectWrite).
 * Coordinates are design units; colours are 0xRRGGBB; a canvas is its HWND. */
#ifndef CLOUDER_GPU_H
#define CLOUDER_GPU_H
#include <windows.h>
#ifdef __cplusplus
extern "C" {
#endif

void gpu_scale(int dpi);
void gpu_present(HWND canvas);              /* show what was drawn */
void gpu_drop(HWND canvas);                 /* the canvas is being closed */
int  gpu_hardware(void);                    /* 1: video card, 0: software */

void gpu_clear(HWND c, unsigned rgb);
void gpu_rect(HWND c, float x, float y, float w, float h, float radius, unsigned rgb, int alpha);
void gpu_gradient(HWND c, float x, float y, float w, float h, float radius, unsigned a, unsigned b, int vertical);
void gpu_border(HWND c, float x, float y, float w, float h, float radius, unsigned rgb, float thick, int alpha);
void gpu_shadow(HWND c, float x, float y, float w, float h, float radius, int size, int strength);
void gpu_ellipse(HWND c, float x, float y, float w, float h, unsigned rgb, int alpha);
void gpu_line(HWND c, float x1, float y1, float x2, float y2, unsigned rgb, float width, int alpha);
void gpu_glass(HWND c, float x, float y, float w, float h, float radius);

/* align: 0 left, 1 centre, 2 right. middle: centre vertically */
void gpu_text(HWND c, const WCHAR *s, float x, float y, float w, float h, float size, int bold,
              unsigned rgb, int align, int middle);
void gpu_measure(const WCHAR *s, float size, int bold, float max_width, float *w, float *h);

/* pictures: 32 bit premultiplied BGRA pixels kept by the caller */
typedef struct { const void *pixels; int w, h; void *texture; unsigned generation; void *owner; } GpuImage;
void gpu_image(HWND c, GpuImage *img, float x, float y, float w, float h, float radius, int alpha,
               int mode);                   /* 0 crop, 1 fit, 2 stretch */
void gpu_icon(HWND c, GpuImage *img, float x, float y, float size, unsigned rgb);
void gpu_forget(GpuImage *img);

#ifdef __cplusplus
}
#endif
#endif
