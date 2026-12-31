#ifndef CLOUDER_GPU_UNIX_H
#define CLOUDER_GPU_UNIX_H
#include <X11/Xlib.h>
#include <GL/glx.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    Display *dpy;
    Window win;
    GLXContext ctx;
    int w, h;
    int mapped;
} CldXCanvas;

void gpu_unix_scale(int dpi);
int  gpu_unix_hardware(void);
void gpu_unix_init_canvas(CldXCanvas *c, Display *dpy, Window win, int w, int h);
void gpu_unix_resize(CldXCanvas *c, int w, int h);
void gpu_unix_drop(CldXCanvas *c);
void gpu_unix_present(CldXCanvas *c);

void gpu_unix_clear(CldXCanvas *c, unsigned rgb);
void gpu_unix_rect(CldXCanvas *c, float x, float y, float w, float h, float r, unsigned rgb, int alpha);
void gpu_unix_gradient(CldXCanvas *c, float x, float y, float w, float h, float r, unsigned a, unsigned b, int vertical);
void gpu_unix_border(CldXCanvas *c, float x, float y, float w, float h, float r, unsigned rgb, float thick, int alpha);
void gpu_unix_shadow(CldXCanvas *c, float x, float y, float w, float h, float r, int size, int strength);
void gpu_unix_ellipse(CldXCanvas *c, float x, float y, float w, float h, unsigned rgb, int alpha);
void gpu_unix_line(CldXCanvas *c, float x1, float y1, float x2, float y2, unsigned rgb, float width, int alpha);
void gpu_unix_triangle(CldXCanvas *c, float x1, float y1, float x2, float y2, float x3, float y3, unsigned rgb, int alpha);
void gpu_unix_text(CldXCanvas *c, const char *utf8, float x, float y, float w, float h, float size, int bold, unsigned rgb, int align, int middle);
void gpu_unix_measure(const char *utf8, float size, int bold, float max_width, float *w, float *h);
void gpu_unix_glass(CldXCanvas *c, float x, float y, float w, float h, float r);
int  gpu_unix_3d(CldXCanvas *c, const int *in, unsigned count);

/* GpuImage defined in clouder_gpu.h */
struct GpuImage;
void gpu_unix_image(CldXCanvas *c, struct GpuImage *m, float x, float y, float w, float h, float r, int alpha, int mode);
void gpu_unix_icon(CldXCanvas *c, struct GpuImage *m, float x, float y, float size, unsigned rgb);
void gpu_unix_forget(struct GpuImage *m);

#ifdef __cplusplus
}
#endif
#endif
