#include <cairo/cairo.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "clouder_ext.h"
#include "clouder_gpu.h"
#include "clouder_gpu_unix.h"

void *ui_canvas_window(i64 id);
void *ui_window_handle(i64 id);

#define OPT(i, fallback) (argc > (i) ? INT(i) : (fallback))
#define F(i) ((float)INT(i))
#define CANVAS ((CldXCanvas *)ui_canvas_window(INT(0)))

FN(f_rect)     { gpu_unix_rect(CANVAS, F(1), F(2), F(3), F(4), F(5), (unsigned)INT(6), (int)OPT(7, 255)); ret_int(out, 0); }
FN(f_gradient) { gpu_unix_gradient(CANVAS, F(1), F(2), F(3), F(4), F(5), (unsigned)INT(6), (unsigned)INT(7), OPT(8, 0) != 0); ret_int(out, 0); }
FN(f_border)   { gpu_unix_border(CANVAS, F(1), F(2), F(3), F(4), F(5), (unsigned)INT(6), (float)OPT(7, 1), (int)OPT(8, 255)); ret_int(out, 0); }
FN(f_shadow)   { gpu_unix_shadow(CANVAS, F(1), F(2), F(3), F(4), F(5), (int)INT(6), (int)OPT(7, 70)); ret_int(out, 0); }
FN(f_circle)   { gpu_unix_ellipse(CANVAS, F(1) - F(3), F(2) - F(3), F(3) * 2, F(3) * 2, (unsigned)INT(4), (int)OPT(5, 255)); ret_int(out, 0); }
FN(f_line)     { gpu_unix_line(CANVAS, F(1), F(2), F(3), F(4), (unsigned)INT(5), (float)OPT(6, 1), (int)OPT(7, 255)); ret_int(out, 0); }
FN(f_triangle) { gpu_unix_triangle(CANVAS, F(1), F(2), F(3), F(4), F(5), F(6), (unsigned)INT(7), (int)OPT(8, 255)); ret_int(out, 0); }
FN(f_glass)    { gpu_unix_glass(CANVAS, F(1), F(2), F(3), F(4), F(5)); ret_int(out, 0); }

FN(f_d3d) {
    Arr *a = argc > 1 && t[1] == V_ARR ? (Arr *)v[1] : 0;
    unsigned count = a ? (unsigned)(a->n / 12 * 3) : 0;
    if (!count || a->n > 12000000) { ret_int(out, 0); return; }
    int *data = malloc(count * 4 * sizeof(int));
    if (!data) { ret_int(out, 0); return; }
    for (unsigned i = 0; i < count * 4; i++) data[i] = a->items[i].t == V_INT ? (int)a->items[i].v : 0;
    int ok = gpu_unix_3d(CANVAS, data, count);
    free(data);
    ret_int(out, ok);
}

FN(f_text) {
    float pad = F(6) / 6;
    gpu_unix_text(CANVAS, STR(5), F(1) + pad, F(2), F(3) - pad * 2, F(4), F(6),
                  OPT(9, 0) != 0, (unsigned)INT(7), (int)OPT(8, 0), 1);
    ret_int(out, 0);
}
FN(f_text_width) {
    float w = 0, h = 0;
    ui_canvas_window(INT(0));
    gpu_unix_measure(STR(1), F(2), OPT(3, 0) != 0, 0, &w, &h);
    ret_int(out, (i64)(w + F(2) / 3 + 0.999f));
}

#define MAX_IMAGES 4096
typedef struct { GpuImage gpu; unsigned *pixels; char *path; int w, h; i64 limit; } Image;
static Image images[MAX_IMAGES];

FN(f_img_load) {
    const char *path = STR(0);
    i64 limit = OPT(1, 0);
    int slot = -1;
    for (int i = 0; i < MAX_IMAGES; i++) {
        if (images[i].pixels && images[i].limit == limit && strcmp(images[i].path, path) == 0) {
            ret_int(out, i + 1); return;
        }
        if (!images[i].pixels && slot < 0) slot = i;
    }
    if (slot < 0) die("gfx: too many images", 0);
    cairo_surface_t *s = cairo_image_surface_create_from_png(path);
    if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(s);
        ret_int(out, 0); return;
    }
    int w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s);
    unsigned *px = malloc((size_t)w * h * 4);
    memcpy(px, cairo_image_surface_get_data(s), (size_t)w * h * 4);
    cairo_surface_destroy(s);

    images[slot].pixels = px;
    images[slot].w = w; images[slot].h = h;
    images[slot].limit = limit;
    images[slot].path = strdup(path);
    images[slot].gpu.pixels = px; images[slot].gpu.w = w; images[slot].gpu.h = h;
    ret_int(out, slot + 1);
}
FN(f_img_free) {
    i64 id = INT(0);
    if (id < 1 || id > MAX_IMAGES || !images[id - 1].pixels) die("gfx: no such image", 0);
    Image *m = &images[id - 1];
    gpu_unix_forget(&m->gpu);
    free(m->pixels); free(m->path);
    memset(m, 0, sizeof *m);
    ret_int(out, 0);
}
FN(f_img_size) {
    i64 id = INT(0);
    if (id < 1 || id > MAX_IMAGES || !images[id - 1].pixels) die("gfx: no such image", 0);
    Arr *a = cld_array();
    cld_push_val(a, images[id - 1].w, V_INT);
    cld_push_val(a, images[id - 1].h, V_INT);
    ret_arr(out, a);
}
FN(f_image) {
    i64 id = INT(1);
    if (id < 1 || id > MAX_IMAGES || !images[id - 1].pixels) die("gfx: no such image", 0);
    gpu_unix_image(CANVAS, &images[id - 1].gpu, F(2), F(3), F(4), F(5),
                   (float)OPT(6, 0), (int)OPT(7, 255), (int)OPT(8, 0));
    ret_int(out, 0);
}
/* gfx_image_mix(canvas, first, second, t, x, y, w, h): t 0..256 goes from the
 * first picture to the second one; both must have the same size */
static Image *image_by_id(i64 id) {
    if (id < 1 || id > MAX_IMAGES || !images[id - 1].pixels) die("gfx: no such image", 0);
    return &images[id - 1];
}
FN(f_image_mix) {
    static unsigned *buf;
    static size_t room;
    Image *a = image_by_id(INT(1)), *b = image_by_id(INT(2));
    i64 mix = INT(3);
    unsigned m = mix < 0 ? 0 : mix > 256 ? 256 : (unsigned)mix;
    GpuImage g = { 0 };
    size_t i, n = (size_t)a->w * a->h;
    if (a->w != b->w || a->h != b->h) die("gfx_image_mix: pictures differ in size", 0);
    if (n > room) {
        free(buf);
        buf = malloc(n * 4);
        if (!buf) die("out of memory", 0);
        room = n;
    }
    for (i = 0; i < n; i++) {          /* premultiplied pixels: two channels at a time */
        unsigned p = a->pixels[i], q = b->pixels[i];
        unsigned low = (((p & 0xFF00FF) * (256 - m) + (q & 0xFF00FF) * m) >> 8) & 0xFF00FF;
        unsigned high = (((p >> 8) & 0xFF00FF) * (256 - m) + ((q >> 8) & 0xFF00FF) * m) & 0xFF00FF00;
        buf[i] = low | high;
    }
    g.pixels = buf;
    g.w = a->w;
    g.h = a->h;
    gpu_unix_image(CANVAS, &g, F(4), F(5), F(6), F(7), 0, 255, 1);
    gpu_unix_forget(&g);
    ret_int(out, 0);
}

FN(f_icon) {
    i64 id = INT(1);
    if (id < 1 || id > MAX_IMAGES || !images[id - 1].pixels) die("gfx: no such image", 0);
    gpu_unix_icon(CANVAS, &images[id - 1].gpu, F(2), F(3), F(4), (unsigned)INT(5));
    ret_int(out, 0);
}
FN(f_dark) { (void)argc; (void)v; (void)t; ret_int(out, 0); }
FN(f_window_mode) { (void)argc; (void)v; (void)t; ret_int(out, 0); }
FN(f_caption) { (void)argc; (void)v; (void)t; ret_int(out, 0); }
FN(f_date) {
    time_t sec = (time_t)(INT(0) / 1000);
    struct tm tm;
    char buf[64] = "";
    if (INT(0) > 0 && localtime_r(&sec, &tm)) {
        if (INT(1)) strftime(buf, sizeof buf, "%d %B", &tm);
        else strftime(buf, sizeof buf, "%H:%M", &tm);
    }
    ret_str(out, buf);
}

const CldEntry gfx_functions[] = {
    { "ui_date", f_date, 2, 2 },
    { "ui_window_mode", f_window_mode, 2, 2 }, { "ui_caption", f_caption, 3, 3 }, { "gfx_icon", f_icon, 6, 6 },
    { "gfx_glass", f_glass, 6, 6 }, { "gfx_triangle", f_triangle, 8, 9 }, { "d3d_draw", f_d3d, 2, 2 },
    { "gfx_rect", f_rect, 7, 8 },           { "gfx_gradient", f_gradient, 8, 9 },
    { "gfx_border", f_border, 7, 9 },       { "gfx_shadow", f_shadow, 7, 8 },
    { "gfx_circle", f_circle, 5, 6 },       { "gfx_line", f_line, 6, 8 },
    { "gfx_text", f_text, 8, 10 },          { "gfx_text_width", f_text_width, 3, 4 },
    { "img_load", f_img_load, 1, 2 },       { "img_free", f_img_free, 1, 1 },
    { "img_size", f_img_size, 1, 1 },       { "gfx_image", f_image, 6, 9 },
    { "ui_dark", f_dark, 2, 2 },            { "gfx_image_mix", f_image_mix, 8, 8 },
    { 0, 0, 0, 0 }
};
