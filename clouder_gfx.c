/* clouder_gfx.c - smooth drawing for Clouder canvases through GDI+:
 * antialiasing, transparency, gradients, soft shadows and PNG/JPG/GIF/BMP images */
#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "clouder_ext.h"

#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "dwmapi.lib")

/* ---------------------------------------------------------- GDI+ flat API */
/* <gdiplus.h> is C++ only, so the few functions used here are declared */
typedef struct { UINT32 version; void *callback; BOOL no_thread, no_codecs; } StartupInput;
typedef struct { float x, y, w, h; } RectF;
typedef struct { INT x, y, w, h; } Rect;
typedef struct { float m[5][5]; } ColorMatrix;
typedef void GpGraphics, GpBrush, GpPen, GpPath, GpImage, GpFont, GpFamily, GpFormat, GpAttributes;
#define GP(name) int WINAPI name

GP(GdiplusStartup)(ULONG_PTR *, const StartupInput *, void *);
GP(GdipCreateFromHDC)(HDC, GpGraphics **);
GP(GdipDeleteGraphics)(GpGraphics *);
GP(GdipSetSmoothingMode)(GpGraphics *, int);
GP(GdipSetTextRenderingHint)(GpGraphics *, int);
GP(GdipSetInterpolationMode)(GpGraphics *, int);
GP(GdipSetPixelOffsetMode)(GpGraphics *, int);
GP(GdipCreatePath)(int, GpPath **);
GP(GdipDeletePath)(GpPath *);
GP(GdipAddPathArc)(GpPath *, float, float, float, float, float, float);
GP(GdipAddPathRectangle)(GpPath *, float, float, float, float);
GP(GdipClosePathFigure)(GpPath *);
GP(GdipFillPath)(GpGraphics *, GpBrush *, GpPath *);
GP(GdipDrawPath)(GpGraphics *, GpPen *, GpPath *);
GP(GdipFillEllipse)(GpGraphics *, GpBrush *, float, float, float, float);
GP(GdipCreateSolidFill)(UINT32, GpBrush **);
GP(GdipCreateLineBrushFromRectI)(const Rect *, UINT32, UINT32, int, int, GpBrush **);
GP(GdipDeleteBrush)(GpBrush *);
GP(GdipCreatePen1)(UINT32, float, int, GpPen **);
GP(GdipDeletePen)(GpPen *);
GP(GdipSetPenStartCap)(GpPen *, int);
GP(GdipSetPenEndCap)(GpPen *, int);
GP(GdipDrawLine)(GpGraphics *, GpPen *, float, float, float, float);
GP(GdipCreateFontFamilyFromName)(const WCHAR *, void *, GpFamily **);
GP(GdipDeleteFontFamily)(GpFamily *);
GP(GdipCreateFont)(const GpFamily *, float, int, int, GpFont **);
GP(GdipDeleteFont)(GpFont *);
GP(GdipCreateStringFormat)(int, LANGID, GpFormat **);
GP(GdipDeleteStringFormat)(GpFormat *);
GP(GdipSetStringFormatAlign)(GpFormat *, int);
GP(GdipSetStringFormatLineAlign)(GpFormat *, int);
GP(GdipSetStringFormatTrimming)(GpFormat *, int);
GP(GdipDrawString)(GpGraphics *, const WCHAR *, int, const GpFont *, const RectF *, const GpFormat *, const GpBrush *);
GP(GdipMeasureString)(GpGraphics *, const WCHAR *, int, const GpFont *, const RectF *, const GpFormat *,
                      RectF *, int *, int *);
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
GP(GdipCreateImageAttributes)(GpAttributes **);
GP(GdipSetImageAttributesColorMatrix)(GpAttributes *, int, BOOL, const ColorMatrix *, const ColorMatrix *, int);
GP(GdipDisposeImageAttributes)(GpAttributes *);
GP(GdipCreateTextureIA)(GpImage *, const GpAttributes *, float, float, float, float, GpBrush **);
GP(GdipTranslateTextureTransform)(GpBrush *, float, float, int);
GP(GdipScaleTextureTransform)(GpBrush *, float, float, int);

HRESULT WINAPI DwmSetWindowAttribute(HWND, DWORD, const void *, DWORD);

/* from clouder_ui.c */
void *ui_canvas_dc(i64 id, int *dpi);       /* HDC of a canvas; stops on a wrong id */
void ui_canvas_changed(i64 id);
void *ui_window_handle(i64 id);

/* ---------------------------------------------------------- helpers */

static void startup(void) {
    static ULONG_PTR token;
    StartupInput in = { 1, 0, 0, 0 };
    if (!token && GdiplusStartup(&token, &in, 0) != 0) die("gfx: GDI+ is not available", 0);
}

typedef struct { GpGraphics *g; float k; i64 canvas; } Pen;

static Pen begin(i64 canvas) {
    Pen p;
    int dpi = 96;
    HDC dc = ui_canvas_dc(canvas, &dpi);
    startup();
    p.canvas = canvas;
    p.k = dpi / 96.0f;                      /* design units -> pixels */
    p.g = 0;
    GdiFlush();                             /* the draw_* functions share this bitmap */
    if (GdipCreateFromHDC(dc, &p.g) != 0) die("gfx: cannot draw on the canvas", 0);
    GdipSetSmoothingMode(p.g, 4);           /* antialias */
    GdipSetPixelOffsetMode(p.g, 2);
    GdipSetTextRenderingHint(p.g, 5);       /* ClearType */
    GdipSetInterpolationMode(p.g, 7);       /* high quality bicubic */
    return p;
}

static void end(Pen *p) {
    GdipDeleteGraphics(p->g);
    ui_canvas_changed(p->canvas);
}

static UINT32 argb(i64 rgb, i64 alpha) {
    if (alpha < 0) alpha = 0;
    if (alpha > 255) alpha = 255;
    return ((UINT32)alpha << 24) | ((UINT32)rgb & 0xFFFFFF);
}

#define OPT(i, fallback) (argc > (i) ? INT(i) : (fallback))
#define F(i) ((float)INT(i) * p.k)

static GpPath *round_path(float x, float y, float w, float h, float r) {
    GpPath *path = 0;
    float d;
    GdipCreatePath(0, &path);
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    if (r <= 0) { GdipAddPathRectangle(path, x, y, w, h); return path; }
    d = r * 2;
    GdipAddPathArc(path, x, y, d, d, 180, 90);
    GdipAddPathArc(path, x + w - d, y, d, d, 270, 90);
    GdipAddPathArc(path, x + w - d, y + h - d, d, d, 0, 90);
    GdipAddPathArc(path, x, y + h - d, d, d, 90, 90);
    GdipClosePathFigure(path);
    return path;
}

static void fill_round(GpGraphics *g, GpBrush *brush, float x, float y, float w, float h, float r) {
    GpPath *path;
    if (w <= 0 || h <= 0) return;
    path = round_path(x, y, w, h, r);
    GdipFillPath(g, brush, path);
    GdipDeletePath(path);
}

/* ---------------------------------------------------------- shapes */

/* gfx_rect(canvas, x, y, w, h, radius, color, [alpha]) */
FN(f_rect) {
    UINT32 color = argb(INT(6), OPT(7, 255));
    Pen p = begin(INT(0));
    GpBrush *b = 0;
    GdipCreateSolidFill(color, &b);
    fill_round(p.g, b, F(1), F(2), F(3), F(4), F(5));
    GdipDeleteBrush(b);
    end(&p);
    ret_int(out, 0);
}

/* gfx_gradient(canvas, x, y, w, h, radius, color1, color2, [vertical]) */
FN(f_gradient) {
    UINT32 a = argb(INT(6), 255), c = argb(INT(7), 255);
    int vertical = OPT(8, 0) != 0;
    Pen p = begin(INT(0));
    GpBrush *b = 0;
    Rect r;
    r.x = (INT)F(1) - 1; r.y = (INT)F(2) - 1; r.w = (INT)F(3) + 2; r.h = (INT)F(4) + 2;
    if (r.w > 2 && r.h > 2 && GdipCreateLineBrushFromRectI(&r, a, c, vertical, 3, &b) == 0) {
        fill_round(p.g, b, F(1), F(2), F(3), F(4), F(5));
        GdipDeleteBrush(b);
    }
    end(&p);
    ret_int(out, 0);
}

/* gfx_border(canvas, x, y, w, h, radius, color, [thickness], [alpha]) */
FN(f_border) {
    UINT32 color = argb(INT(6), OPT(8, 255));
    i64 thick = OPT(7, 1);
    Pen p = begin(INT(0));
    GpPen *pen = 0;
    GpPath *path = round_path(F(1), F(2), F(3), F(4), F(5));
    GdipCreatePen1(color, thick * p.k, 2, &pen);
    GdipDrawPath(p.g, pen, path);
    GdipDeletePen(pen);
    GdipDeletePath(path);
    end(&p);
    ret_int(out, 0);
}

/* gfx_shadow(canvas, x, y, w, h, radius, size, [strength 0..255]) : draw before the card */
FN(f_shadow) {
    i64 size = INT(6), strength = OPT(7, 70), i, step;
    Pen p = begin(INT(0));
    GpBrush *b = 0;
    if (size > 40) size = 40;
    if (size > 0) {
        step = strength / size;
        if (step < 1) step = 1;
        GdipCreateSolidFill(argb(0, step), &b);
        for (i = size; i > 0; i--) {
            float grow = i * p.k;
            fill_round(p.g, b, F(1) - grow, F(2) - grow + size * p.k / 3,
                       F(3) + grow * 2, F(4) + grow * 2, F(5) + grow);
        }
        GdipDeleteBrush(b);
    }
    end(&p);
    ret_int(out, 0);
}

/* gfx_circle(canvas, center_x, center_y, radius, color, [alpha]) */
FN(f_circle) {
    UINT32 color = argb(INT(4), OPT(5, 255));
    Pen p = begin(INT(0));
    GpBrush *b = 0;
    GdipCreateSolidFill(color, &b);
    GdipFillEllipse(p.g, b, F(1) - F(3), F(2) - F(3), F(3) * 2, F(3) * 2);
    GdipDeleteBrush(b);
    end(&p);
    ret_int(out, 0);
}

/* gfx_line(canvas, x1, y1, x2, y2, color, [width], [alpha]) with round ends */
FN(f_line) {
    UINT32 color = argb(INT(5), OPT(7, 255));
    i64 width = OPT(6, 1);
    Pen p = begin(INT(0));
    GpPen *pen = 0;
    GdipCreatePen1(color, width * p.k, 2, &pen);
    GdipSetPenStartCap(pen, 2);
    GdipSetPenEndCap(pen, 2);
    GdipDrawLine(p.g, pen, F(1), F(2), F(3), F(4));
    GdipDeletePen(pen);
    end(&p);
    ret_int(out, 0);
}

/* ---------------------------------------------------------- text */

static WCHAR *to_wide(const char *s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, 0, 0);
    WCHAR *w = cld_alloc_atomic(((size_t)n + 1) * sizeof(WCHAR));
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}

static GpFont *make_font(float pixels, int bold) {
    GpFamily *family = 0;
    GpFont *font = 0;
    if (GdipCreateFontFamilyFromName(L"Segoe UI", 0, &family) != 0 &&
        GdipCreateFontFamilyFromName(L"Arial", 0, &family) != 0) die("gfx: no font", 0);
    GdipCreateFont(family, pixels, bold ? 1 : 0, 2, &font);
    GdipDeleteFontFamily(family);
    return font;
}

/* gfx_text(canvas, x, y, w, h, text, size, color, [align 0 1 2], [bold]) */
FN(f_text) {
    WCHAR *w = to_wide(STR(5));
    i64 size = INT(6), align = OPT(8, 0), bold = OPT(9, 0);
    UINT32 color = argb(INT(7), 255);
    Pen p = begin(INT(0));
    GpFont *font = make_font(size * p.k, bold != 0);
    GpFormat *fmt = 0;
    GpBrush *b = 0;
    RectF r;
    r.x = F(1); r.y = F(2); r.w = F(3); r.h = F(4);
    GdipCreateStringFormat(0, 0, &fmt);
    GdipSetStringFormatAlign(fmt, (int)align);
    GdipSetStringFormatLineAlign(fmt, 1);
    GdipSetStringFormatTrimming(fmt, 3);
    GdipCreateSolidFill(color, &b);
    GdipDrawString(p.g, w, -1, font, &r, fmt, b);
    GdipDeleteBrush(b);
    GdipDeleteStringFormat(fmt);
    GdipDeleteFont(font);
    cld_free(w);
    end(&p);
    ret_int(out, 0);
}

/* gfx_text_width(canvas, text, size, [bold]) */
FN(f_text_width) {
    WCHAR *w = to_wide(STR(1));
    i64 size = INT(2), bold = OPT(3, 0);
    Pen p = begin(INT(0));
    GpFont *font = make_font(size * p.k, bold != 0);
    RectF layout = { 0, 0, 0, 0 }, box = { 0, 0, 0, 0 };
    int chars = 0, lines = 0;
    GdipMeasureString(p.g, w, -1, font, &layout, 0, &box, &chars, &lines);
    GdipDeleteFont(font);
    cld_free(w);
    end(&p);
    ret_int(out, (i64)(box.w / p.k + 0.5f));
}

/* ---------------------------------------------------------- images */

#define MAX_IMAGES 512
typedef struct { GpImage *img; char *path; UINT w, h; i64 limit; } Image;
static Image images[MAX_IMAGES];

static Image *image_of(i64 id) {
    if (id < 1 || id > MAX_IMAGES || !images[id - 1].img) die("gfx: no such image", 0);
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

/* img_load(path, [max_side]) -> id, or 0 if the file cannot be read.
 * The same path and size is loaded only once. */
FN(f_img_load) {
    const char *path = STR(0);
    i64 limit = OPT(1, 0);
    WCHAR *w;
    int i, at = -1;
    GpImage *img = 0;
    startup();
    for (i = 0; i < MAX_IMAGES; i++) {
        if (images[i].img && images[i].limit == limit && strcmp(images[i].path, path) == 0) {
            ret_int(out, i + 1);
            return;
        }
        if (!images[i].img && at < 0) at = i;
    }
    if (at < 0) die("gfx: too many images, free some with img_free", 0);
    w = to_wide(path);
    if (GdipLoadImageFromFile(w, &img) != 0 || !img) { cld_free(w); ret_int(out, 0); return; }
    cld_free(w);
    turn_upright(img);
    if (limit > 0) img = shrink(img, (UINT)limit);
    images[at].img = img;
    images[at].limit = limit;
    images[at].path = malloc(strlen(path) + 1);
    if (!images[at].path) die("out of memory", 0);
    memcpy(images[at].path, path, strlen(path) + 1);
    GdipGetImageWidth(img, &images[at].w);
    GdipGetImageHeight(img, &images[at].h);
    ret_int(out, at + 1);
}

FN(f_img_free) {
    Image *m = image_of(INT(0));
    (void)argc;
    GdipDisposeImage(m->img);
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
    i64 radius = OPT(6, 0), alpha = OPT(7, 255), mode = OPT(8, 0);
    Pen p = begin(INT(0));
    float x = F(2), y = F(3), w = F(4), h = F(5);
    float sx = w / m->w, sy = h / m->h;
    GpAttributes *attr = 0;
    GpBrush *tex = 0;
    if (mode == 0) { float s = sx > sy ? sx : sy; sx = sy = s; }
    if (mode == 1) {
        float s = sx < sy ? sx : sy;
        sx = sy = s;
        x += (w - m->w * s) / 2; w = m->w * s;
        y += (h - m->h * s) / 2; h = m->h * s;
    }
    if (alpha < 255) {
        ColorMatrix cm = { { { 1 }, { 0, 1 }, { 0, 0, 1 }, { 0, 0, 0, 1 }, { 0, 0, 0, 0, 1 } } };
        cm.m[3][3] = (alpha < 0 ? 0 : alpha) / 255.0f;
        GdipCreateImageAttributes(&attr);
        GdipSetImageAttributesColorMatrix(attr, 0, TRUE, &cm, 0, 0);
    }
    /* the picture is a brush, so rounded corners stay smooth */
    if (w > 0 && h > 0 && GdipCreateTextureIA(m->img, attr, 0, 0, (float)m->w, (float)m->h, &tex) == 0) {
        GdipTranslateTextureTransform(tex, x + (w - m->w * sx) / 2, y + (h - m->h * sy) / 2, 0);
        GdipScaleTextureTransform(tex, sx, sy, 0);
        fill_round(p.g, tex, x, y, w, h, radius * p.k);
        GdipDeleteBrush(tex);
    }
    if (attr) GdipDisposeImageAttributes(attr);
    end(&p);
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

const CldEntry gfx_functions[] = {
    { "gfx_rect", f_rect, 7, 8 },           { "gfx_gradient", f_gradient, 8, 9 },
    { "gfx_border", f_border, 7, 9 },       { "gfx_shadow", f_shadow, 7, 8 },
    { "gfx_circle", f_circle, 5, 6 },       { "gfx_line", f_line, 6, 8 },
    { "gfx_text", f_text, 8, 10 },          { "gfx_text_width", f_text_width, 3, 4 },
    { "img_load", f_img_load, 1, 2 },       { "img_free", f_img_free, 1, 1 },
    { "img_size", f_img_size, 1, 1 },       { "gfx_image", f_image, 6, 9 },
    { "ui_dark", f_dark, 2, 2 },
    { 0, 0, 0, 0 }
};
