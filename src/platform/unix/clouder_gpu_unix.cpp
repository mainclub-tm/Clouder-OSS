#include "clouder_gpu_unix.h"
#include "clouder_gpu.h"
#include <GL/gl.h>
#include <cairo/cairo.h>
#include <pango/pangocairo.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace {

struct SurfaceState {
    cairo_surface_t *surf = nullptr;
    cairo_t *cr = nullptr;
    GLuint tex = 0;
    int w = 0, h = 0;
};

std::unordered_map<Window, SurfaceState> g_surfaces;
float g_scale = 1.0f;
int g_hardware = 1;

void ensure_surface(CldXCanvas *c) {
    if (!c || !c->dpy || !c->win) return;
    int w = std::max(1, c->w);
    int h = std::max(1, c->h);
    SurfaceState &s = g_surfaces[c->win];
    if (s.surf && s.w == w && s.h == h) return;

    if (s.cr) { cairo_destroy(s.cr); s.cr = nullptr; }
    if (s.surf) { cairo_surface_destroy(s.surf); s.surf = nullptr; }
    if (s.tex) { glDeleteTextures(1, &s.tex); s.tex = 0; }

    s.w = w;
    s.h = h;
    s.surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    s.cr = cairo_create(s.surf);
    cairo_set_source_rgb(s.cr, 1, 1, 1);
    cairo_paint(s.cr);

    if (c->ctx) glXMakeCurrent(c->dpy, c->win, c->ctx);
    glGenTextures(1, &s.tex);
    glBindTexture(GL_TEXTURE_2D, s.tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_BGRA, GL_UNSIGNED_BYTE, nullptr);
}

void round_rect_path(cairo_t *cr, double x, double y, double w, double h, double r) {
    r = std::max(0.0, std::min({r, w * 0.5, h * 0.5}));
    if (r <= 0.0) {
        cairo_rectangle(cr, x, y, w, h);
        return;
    }
    const double deg = M_PI / 180.0;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -90 * deg, 0 * deg);
    cairo_arc(cr, x + w - r, y + h - r, r, 0 * deg, 90 * deg);
    cairo_arc(cr, x + r, y + h - r, r, 90 * deg, 180 * deg);
    cairo_arc(cr, x + r, y + r, r, 180 * deg, 270 * deg);
    cairo_close_path(cr);
}

void set_rgb_alpha(cairo_t *cr, unsigned rgb, int alpha) {
    double a = std::clamp(alpha, 0, 255) / 255.0;
    double r = ((rgb >> 16) & 255) / 255.0;
    double g = ((rgb >> 8) & 255) / 255.0;
    double b = (rgb & 255) / 255.0;
    cairo_set_source_rgba(cr, r, g, b, a);
}

} // namespace

extern "C" {

void gpu_unix_scale(int dpi) { g_scale = dpi > 0 ? dpi / 96.0f : 1.0f; }
int gpu_unix_hardware(void) { return g_hardware; }

void gpu_unix_init_canvas(CldXCanvas *c, Display *dpy, Window win, int w, int h) {
    if (!c) return;
    c->dpy = dpy;
    c->win = win;
    c->w = std::max(1, w);
    c->h = std::max(1, h);
    if (!c->ctx && dpy && win) {
        int attribs[] = { GLX_RGBA, GLX_DEPTH_SIZE, 24, GLX_DOUBLEBUFFER, None };
        XVisualInfo *vi = glXChooseVisual(dpy, DefaultScreen(dpy), attribs);
        if (vi) {
            c->ctx = glXCreateContext(dpy, vi, nullptr, True);
            XFree(vi);
        }
        if (!c->ctx) g_hardware = 0;
    }
    ensure_surface(c);
}

void gpu_unix_resize(CldXCanvas *c, int w, int h) {
    if (!c) return;
    c->w = std::max(1, w);
    c->h = std::max(1, h);
    ensure_surface(c);
}

void gpu_unix_drop(CldXCanvas *c) {
    if (!c) return;
    auto it = g_surfaces.find(c->win);
    if (it != g_surfaces.end()) {
        if (it->second.cr) cairo_destroy(it->second.cr);
        if (it->second.surf) cairo_surface_destroy(it->second.surf);
        if (it->second.tex && c->ctx && c->dpy) {
            glXMakeCurrent(c->dpy, c->win, c->ctx);
            glDeleteTextures(1, &it->second.tex);
        }
        g_surfaces.erase(it);
    }
    if (c->ctx && c->dpy) {
        glXDestroyContext(c->dpy, c->ctx);
        c->ctx = nullptr;
    }
}

void gpu_unix_present(CldXCanvas *c) {
    if (!c || !c->dpy || !c->win || !c->ctx) return;
    ensure_surface(c);
    SurfaceState &s = g_surfaces[c->win];
    cairo_surface_flush(s.surf);

    glXMakeCurrent(c->dpy, c->win, c->ctx);
    glViewport(0, 0, c->w, c->h);
    glDisable(GL_DEPTH_TEST);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, c->w, c->h, 0, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();

    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, s.tex);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, s.w, s.h, GL_BGRA, GL_UNSIGNED_BYTE,
                    cairo_image_surface_get_data(s.surf));

    glColor4f(1, 1, 1, 1);
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0); glVertex2f(0, 0);
    glTexCoord2f(1, 0); glVertex2f((float)s.w, 0);
    glTexCoord2f(1, 1); glVertex2f((float)s.w, (float)s.h);
    glTexCoord2f(0, 1); glVertex2f(0, (float)s.h);
    glEnd();
    glDisable(GL_TEXTURE_2D);
    glXSwapBuffers(c->dpy, c->win);
}

void gpu_unix_clear(CldXCanvas *c, unsigned rgb) {
    ensure_surface(c);
    cairo_t *cr = g_surfaces[c->win].cr;
    cairo_save(cr);
    cairo_identity_matrix(cr);
    set_rgb_alpha(cr, rgb, 255);
    cairo_paint(cr);
    cairo_restore(cr);
}

void gpu_unix_rect(CldXCanvas *c, float x, float y, float w, float h, float r, unsigned rgb, int alpha) {
    ensure_surface(c);
    cairo_t *cr = g_surfaces[c->win].cr;
    cairo_save(cr);
    cairo_scale(cr, g_scale, g_scale);
    round_rect_path(cr, x, y, w, h, r);
    set_rgb_alpha(cr, rgb, alpha);
    cairo_fill(cr);
    cairo_restore(cr);
}

void gpu_unix_gradient(CldXCanvas *c, float x, float y, float w, float h, float r, unsigned a, unsigned b, int vertical) {
    ensure_surface(c);
    cairo_t *cr = g_surfaces[c->win].cr;
    cairo_save(cr);
    cairo_scale(cr, g_scale, g_scale);
    cairo_pattern_t *pat = cairo_pattern_create_linear(x, y, vertical ? x : x + w, vertical ? y + h : y);
    cairo_pattern_add_color_stop_rgb(pat, 0, ((a >> 16) & 255) / 255.0, ((a >> 8) & 255) / 255.0, (a & 255) / 255.0);
    cairo_pattern_add_color_stop_rgb(pat, 1, ((b >> 16) & 255) / 255.0, ((b >> 8) & 255) / 255.0, (b & 255) / 255.0);
    round_rect_path(cr, x, y, w, h, r);
    cairo_set_source(cr, pat);
    cairo_fill(cr);
    cairo_pattern_destroy(pat);
    cairo_restore(cr);
}

void gpu_unix_border(CldXCanvas *c, float x, float y, float w, float h, float r, unsigned rgb, float thick, int alpha) {
    ensure_surface(c);
    cairo_t *cr = g_surfaces[c->win].cr;
    cairo_save(cr);
    cairo_scale(cr, g_scale, g_scale);
    round_rect_path(cr, x, y, w, h, r);
    set_rgb_alpha(cr, rgb, alpha);
    cairo_set_line_width(cr, thick);
    cairo_stroke(cr);
    cairo_restore(cr);
}

void gpu_unix_shadow(CldXCanvas *c, float x, float y, float w, float h, float r, int size, int strength) {
    if (size <= 0 || w <= 0 || h <= 0) return;
    ensure_surface(c);
    cairo_t *cr = g_surfaces[c->win].cr;
    cairo_save(cr);
    cairo_scale(cr, g_scale, g_scale);
    int layers = std::min(size, 8);
    int step = std::max(1, strength / layers);
    for (int i = layers; i > 0; --i) {
        float grow = (float)size * i / layers;
        round_rect_path(cr, x - grow, y + size / 3.0f - grow, w + grow * 2, h + grow * 2, r + grow);
        set_rgb_alpha(cr, 0, step);
        cairo_fill(cr);
    }
    cairo_restore(cr);
}

void gpu_unix_ellipse(CldXCanvas *c, float x, float y, float w, float h, unsigned rgb, int alpha) {
    ensure_surface(c);
    cairo_t *cr = g_surfaces[c->win].cr;
    cairo_save(cr);
    cairo_scale(cr, g_scale, g_scale);
    cairo_new_path(cr);
    cairo_translate(cr, x + w * 0.5, y + h * 0.5);
    cairo_scale(cr, w * 0.5, h * 0.5);
    cairo_arc(cr, 0, 0, 1, 0, 2 * M_PI);
    set_rgb_alpha(cr, rgb, alpha);
    cairo_fill(cr);
    cairo_restore(cr);
}

void gpu_unix_line(CldXCanvas *c, float x1, float y1, float x2, float y2, unsigned rgb, float width, int alpha) {
    ensure_surface(c);
    cairo_t *cr = g_surfaces[c->win].cr;
    cairo_save(cr);
    cairo_scale(cr, g_scale, g_scale);
    cairo_move_to(cr, x1, y1);
    cairo_line_to(cr, x2, y2);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_width(cr, width);
    set_rgb_alpha(cr, rgb, alpha);
    cairo_stroke(cr);
    cairo_restore(cr);
}

void gpu_unix_triangle(CldXCanvas *c, float x1, float y1, float x2, float y2, float x3, float y3, unsigned rgb, int alpha) {
    ensure_surface(c);
    cairo_t *cr = g_surfaces[c->win].cr;
    cairo_save(cr);
    cairo_scale(cr, g_scale, g_scale);
    cairo_move_to(cr, x1, y1);
    cairo_line_to(cr, x2, y2);
    cairo_line_to(cr, x3, y3);
    cairo_close_path(cr);
    set_rgb_alpha(cr, rgb, alpha);
    cairo_fill(cr);
    cairo_restore(cr);
}

void gpu_unix_text(CldXCanvas *c, const char *utf8, float x, float y, float w, float h, float size, int bold, unsigned rgb, int align, int middle) {
    if (!utf8 || !*utf8 || w <= 0 || h <= 0 || size <= 0) return;
    ensure_surface(c);
    cairo_t *cr = g_surfaces[c->win].cr;
    cairo_save(cr);
    cairo_scale(cr, g_scale, g_scale);

    PangoLayout *layout = pango_cairo_create_layout(cr);
    char desc[128];
    std::snprintf(desc, sizeof desc, "Sans %s %.0f", bold ? "Bold" : "Normal", size * 0.75f);
    PangoFontDescription *fd = pango_font_description_from_string(desc);
    pango_layout_set_font_description(layout, fd);
    pango_font_description_free(fd);
    pango_layout_set_text(layout, utf8, -1);
    pango_layout_set_width(layout, (int)(w * PANGO_SCALE));
    pango_layout_set_alignment(layout, align == 1 ? PANGO_ALIGN_CENTER : align == 2 ? PANGO_ALIGN_RIGHT : PANGO_ALIGN_LEFT);

    int lw = 0, lh = 0;
    pango_layout_get_pixel_size(layout, &lw, &lh);
    double py = middle ? y + (h - lh) * 0.5 : y;

    cairo_rectangle(cr, x, y, w, h);
    cairo_clip(cr);
    set_rgb_alpha(cr, rgb, 255);
    cairo_move_to(cr, x, py);
    pango_cairo_show_layout(cr, layout);
    g_object_unref(layout);
    cairo_restore(cr);
}

void gpu_unix_measure(const char *utf8, float size, int bold, float max_width, float *w, float *h) {
    *w = *h = 0;
    if (!utf8 || size <= 0) return;
    cairo_surface_t *tmp = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    cairo_t *cr = cairo_create(tmp);
    PangoLayout *layout = pango_cairo_create_layout(cr);
    char desc[128];
    std::snprintf(desc, sizeof desc, "Sans %s %.0f", bold ? "Bold" : "Normal", size * 0.75f);
    PangoFontDescription *fd = pango_font_description_from_string(desc);
    pango_layout_set_font_description(layout, fd);
    pango_font_description_free(fd);
    pango_layout_set_text(layout, utf8, -1);
    if (max_width > 0) pango_layout_set_width(layout, (int)(max_width * PANGO_SCALE));
    int pw = 0, ph = 0;
    pango_layout_get_pixel_size(layout, &pw, &ph);
    *w = (float)pw;
    *h = (float)ph;
    g_object_unref(layout);
    cairo_destroy(cr);
    cairo_surface_destroy(tmp);
}

void gpu_unix_glass(CldXCanvas *c, float x, float y, float w, float h, float r) {
    ensure_surface(c);
    cairo_t *cr = g_surfaces[c->win].cr;
    cairo_save(cr);
    cairo_scale(cr, g_scale, g_scale);
    round_rect_path(cr, x, y, w, h, r);
    set_rgb_alpha(cr, 0xFFFFFF, 48);
    cairo_fill(cr);
    cairo_restore(cr);
}

int gpu_unix_3d(CldXCanvas *c, const int *in, unsigned count) {
    if (!c || !c->ctx || !in || !count) return 0;
    ensure_surface(c);
    SurfaceState &s = g_surfaces[c->win];

    glXMakeCurrent(c->dpy, c->win, c->ctx);
    glViewport(0, 0, c->w, c->h);
    glEnable(GL_DEPTH_TEST);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();

    glBegin(GL_TRIANGLES);
    for (unsigned i = 0; i < count; ++i, in += 4) {
        float x = 2.0f * in[0] * g_scale / c->w - 1.0f;
        float y = 1.0f - 2.0f * in[1] * g_scale / c->h;
        float z = 1.0f - 2.0f * (in[2] / 65535.0f);
        float r = ((in[3] >> 16) & 255) / 255.0f;
        float g = ((in[3] >> 8) & 255) / 255.0f;
        float b = (in[3] & 255) / 255.0f;
        glColor3f(r, g, b);
        glVertex3f(x, y, z);
    }
    glEnd();

    std::vector<unsigned char> pixels((size_t)c->w * c->h * 4);
    glReadPixels(0, 0, c->w, c->h, GL_BGRA, GL_UNSIGNED_BYTE, pixels.data());
    cairo_surface_t *tmp = cairo_image_surface_create_for_data(
        pixels.data(), CAIRO_FORMAT_ARGB32, c->w, c->h, c->w * 4);

    cairo_save(s.cr);
    cairo_identity_matrix(s.cr);
    cairo_scale(s.cr, 1.0, -1.0);
    cairo_translate(s.cr, 0, -c->h);
    cairo_set_source_surface(s.cr, tmp, 0, 0);
    cairo_paint(s.cr);
    cairo_restore(s.cr);

    cairo_surface_destroy(tmp);
    glDisable(GL_DEPTH_TEST);
    return 1;
}

void gpu_unix_image(CldXCanvas *c, GpuImage *m, float x, float y, float w, float h, float r, int alpha, int mode) {
    if (!c || !m || !m->pixels || m->w < 1 || m->h < 1 || w <= 0 || h <= 0) return;
    ensure_surface(c);
    cairo_t *cr = g_surfaces[c->win].cr;

    cairo_surface_t *img = cairo_image_surface_create_for_data(
        (unsigned char *)m->pixels, CAIRO_FORMAT_ARGB32, m->w, m->h, m->w * 4);

    float sx = w / m->w, sy = h / m->h;
    float dx = x, dy = y, dw = w, dh = h;
    if (mode == 0) { float s = std::max(sx, sy); sx = sy = s; }
    else if (mode == 1) {
        float s = std::min(sx, sy);
        sx = sy = s;
        dw = m->w * s; dh = m->h * s;
        dx = x + (w - dw) * 0.5f;
        dy = y + (h - dh) * 0.5f;
    }

    cairo_save(cr);
    cairo_scale(cr, g_scale, g_scale);
    round_rect_path(cr, x, y, w, h, r);
    cairo_clip(cr);
    cairo_translate(cr, dx + (dw - m->w * sx) * 0.5, dy + (dh - m->h * sy) * 0.5);
    cairo_scale(cr, sx, sy);
    cairo_set_source_surface(cr, img, 0, 0);
    cairo_paint_with_alpha(cr, std::clamp(alpha, 0, 255) / 255.0);
    cairo_restore(cr);

    cairo_surface_destroy(img);
}

void gpu_unix_icon(CldXCanvas *c, GpuImage *m, float x, float y, float size, unsigned rgb) {
    if (!c || !m || !m->pixels || m->w < 1 || m->h < 1 || size <= 0) return;
    ensure_surface(c);
    cairo_t *cr = g_surfaces[c->win].cr;
    cairo_surface_t *img = cairo_image_surface_create_for_data(
        (unsigned char *)m->pixels, CAIRO_FORMAT_ARGB32, m->w, m->h, m->w * 4);

    cairo_save(cr);
    cairo_scale(cr, g_scale, g_scale);
    cairo_translate(cr, x, y);
    cairo_scale(cr, size / m->w, size / m->h);
    set_rgb_alpha(cr, rgb, 255);
    cairo_mask_surface(cr, img, 0, 0);
    cairo_restore(cr);

    cairo_surface_destroy(img);
}

void gpu_unix_forget(GpuImage *m) {
    if (m) m->texture = nullptr;
}

} // extern "C"
