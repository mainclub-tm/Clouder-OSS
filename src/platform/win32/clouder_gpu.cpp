/* clouder_gpu.cpp - see clouder_gpu.h. Each canvas draws into a texture that
 * keeps its contents, and gpu_present copies the texture to the window. */
#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <d2d1_1.h>
#include <d2d1effects.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dwrite.h>
#include <math.h>
#include <string.h>
#include <stdlib.h>
#include <wchar.h>
#include "clouder_gpu.h"

#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "dxguid.lib")
#pragma comment(lib, "user32.lib")

template <class T> static void drop(T *&p) { if (p) { p->Release(); p = 0; } }

#define CANVASES 8
#define GRABS 24
struct Grab { ID2D1Bitmap *bmp; unsigned w, h, used; };
struct Canvas {
    HWND hwnd;
    ID2D1HwndRenderTarget *screen;
    ID2D1BitmapRenderTarget *back;
    ID2D1DeviceContext *dc;                 /* of "back" */
    ID2D1SolidColorBrush *brush;
    ID2D1Effect *blur;
    Grab grab[GRABS];                       /* copies of the background for glass */
    unsigned w, h, generation;
    int drawing;
};

static Canvas canvases[CANVASES];
static ID2D1Factory1 *factory;
static IDWriteFactory *writer;
static float scale = 1;
static int hardware = 1;
static unsigned generations, tick;

static int factories(void) {
    if (!factory && FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1),
                                             0, (void **)&factory))) return 0;
    if (!writer && FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                              (IUnknown **)&writer))) return 0;
    return 1;
}

static void discard(Canvas *c) {
    for (int i = 0; i < GRABS; i++) drop(c->grab[i].bmp);
    drop(c->blur);
    drop(c->brush);
    if (c->dc && c->drawing) c->dc->EndDraw();
    drop(c->dc);
    drop(c->back);
    drop(c->screen);
    memset(c, 0, sizeof *c);
}

static int make_back(Canvas *c, unsigned w, unsigned h) {
    ID2D1BitmapRenderTarget *back = 0;
    ID2D1DeviceContext *dc = 0;
    if (FAILED(c->screen->CreateCompatibleRenderTarget(D2D1::SizeF((float)w, (float)h), &back))) return 0;
    if (FAILED(back->QueryInterface(__uuidof(ID2D1DeviceContext), (void **)&dc))) { back->Release(); return 0; }
    dc->BeginDraw();
    dc->Clear(D2D1::ColorF(0xFFFFFF));
    if (c->back) {                          /* keep what was there */
        ID2D1Bitmap *old = 0;
        if (c->drawing) c->dc->EndDraw();
        if (SUCCEEDED(c->back->GetBitmap(&old))) {
            dc->ID2D1RenderTarget::DrawBitmap(old, D2D1::RectF(0, 0, (float)c->w, (float)c->h));
            old->Release();
        }
    }
    dc->EndDraw();
    c->drawing = 0;
    drop(c->dc);
    drop(c->back);
    drop(c->blur);
    drop(c->brush);
    c->back = back;
    c->dc = dc;
    c->w = w;
    c->h = h;
    dc->CreateSolidColorBrush(D2D1::ColorF(0), &c->brush);
    return c->brush != 0;
}

/* the canvas of a window, sized and ready; 0 if it cannot be drawn on */
static Canvas *canvas(HWND hwnd) {
    Canvas *c = 0;
    RECT r;
    if (!factories()) return 0;
    for (int i = 0; i < CANVASES; i++) if (canvases[i].hwnd == hwnd) c = &canvases[i];
    if (!c) for (int i = 0; i < CANVASES && !c; i++) if (!canvases[i].hwnd) c = &canvases[i];
    if (!c) return 0;
    GetClientRect(hwnd, &r);
    unsigned w = r.right > 1 ? (unsigned)r.right : 1, h = r.bottom > 1 ? (unsigned)r.bottom : 1;
    if (!c->screen) {
        D2D1_RENDER_TARGET_PROPERTIES p = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_HARDWARE);
        p.dpiX = p.dpiY = 96;               /* one unit is one pixel, we scale ourselves */
        D2D1_HWND_RENDER_TARGET_PROPERTIES hp = D2D1::HwndRenderTargetProperties(
            hwnd, D2D1::SizeU(w, h), D2D1_PRESENT_OPTIONS_IMMEDIATELY);
        if (FAILED(factory->CreateHwndRenderTarget(p, hp, &c->screen))) {
            p.type = D2D1_RENDER_TARGET_TYPE_SOFTWARE;
            hardware = 0;
            if (FAILED(factory->CreateHwndRenderTarget(p, hp, &c->screen))) return 0;
        }
        c->hwnd = hwnd;
        c->generation = ++generations;
    } else {
        D2D1_SIZE_U now = c->screen->GetPixelSize();
        if (now.width != w || now.height != h) c->screen->Resize(D2D1::SizeU(w, h));
    }
    if (!c->back || w > c->w || h > c->h)   /* the texture only grows */
        if (!make_back(c, w > c->w ? w : c->w, h > c->h ? h : c->h)) { discard(c); return 0; }
    return c;
}

/* canvas in drawing state, coordinates in design units */
static Canvas *draw(HWND hwnd) {
    Canvas *c = canvas(hwnd);
    if (!c) return 0;
    if (!c->drawing) {
        c->dc->BeginDraw();
        c->drawing = 1;
    }
    c->dc->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale));
    return c;
}

static ID2D1SolidColorBrush *colour(Canvas *c, unsigned rgb, int alpha) {
    if (alpha < 0) alpha = 0;
    if (alpha > 255) alpha = 255;
    c->brush->SetColor(D2D1::ColorF(rgb & 0xFFFFFF, alpha / 255.0f));
    return c->brush;
}

static D2D1_ROUNDED_RECT rounded(float x, float y, float w, float h, float r) {
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    if (r < 0) r = 0;
    return D2D1::RoundedRect(D2D1::RectF(x, y, x + w, y + h), r, r);
}

static void fill(Canvas *c, ID2D1Brush *b, float x, float y, float w, float h, float r) {
    if (w <= 0 || h <= 0) return;
    if (r > 0) c->dc->FillRoundedRectangle(rounded(x, y, w, h, r), b);
    else c->dc->FillRectangle(D2D1::RectF(x, y, x + w, y + h), b);
}

/* ---------------------------------------------------------- Direct3D 11 */
/* Draws off screen with a depth buffer, then puts the picture on the canvas,
 * so it mixes with the 2D drawing. */
static ID3D11Device *dev;
static ID3D11DeviceContext *ctx;
static ID3D11VertexShader *vs;
static ID3D11PixelShader *ps;
static ID3D11InputLayout *d3d_layout;
static ID3D11RasterizerState *raster;

static void d3d_discard(void) {
    drop(raster); drop(d3d_layout); drop(ps); drop(vs); drop(ctx); drop(dev);
}

static int d3d_start(void) {
    static const char hlsl[] =
        "struct V { float4 p : SV_POSITION; float3 c : COLOR; };"
        "V vs(float3 p : POSITION, float3 c : COLOR) { V o; o.p = float4(p, 1); o.c = c; return o; }"
        "float4 ps(V i) : SV_TARGET { return float4(i.c, 1); }";
    static const D3D11_INPUT_ELEMENT_DESC in[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    if (dev) return 1;
    HMODULE dll = LoadLibraryW(L"d3dcompiler_47.dll");
    pD3DCompile compile = dll ? (pD3DCompile)(void *)GetProcAddress(dll, "D3DCompile") : 0;
    if (!compile) return 0;
    if (FAILED(D3D11CreateDevice(0, D3D_DRIVER_TYPE_HARDWARE, 0, 0, 0, 0, D3D11_SDK_VERSION, &dev, 0, &ctx)) &&
        FAILED(D3D11CreateDevice(0, D3D_DRIVER_TYPE_WARP, 0, 0, 0, 0, D3D11_SDK_VERSION, &dev, 0, &ctx)))
        return 0;
    ID3DBlob *v = 0, *p = 0;
    D3D11_RASTERIZER_DESC r = {};
    r.FillMode = D3D11_FILL_SOLID;
    r.CullMode = D3D11_CULL_NONE;
    r.DepthClipEnable = TRUE;
    int ok =
        SUCCEEDED(compile(hlsl, sizeof hlsl - 1, 0, 0, 0, "vs", "vs_4_0", 0, 0, &v, 0)) &&
        SUCCEEDED(compile(hlsl, sizeof hlsl - 1, 0, 0, 0, "ps", "ps_4_0", 0, 0, &p, 0)) &&
        SUCCEEDED(dev->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), 0, &vs)) &&
        SUCCEEDED(dev->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), 0, &ps)) &&
        SUCCEEDED(dev->CreateInputLayout(in, 2, v->GetBufferPointer(), v->GetBufferSize(), &d3d_layout)) &&
        SUCCEEDED(dev->CreateRasterizerState(&r, &raster));
    drop(v);
    drop(p);
    if (!ok) d3d_discard();
    return ok;
}

static int d3d_render(Canvas *c, const float *vertices, unsigned count) {
    ID3D11Buffer *buffer = 0;
    ID3D11Texture2D *color = 0, *depth = 0, *copy = 0;
    ID3D11RenderTargetView *target = 0;
    ID3D11DepthStencilView *zview = 0;
    ID2D1Bitmap *bmp = 0;
    D3D11_BUFFER_DESC b = {};
    b.ByteWidth = count * 6 * sizeof(float);
    b.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA data = { vertices, 0, 0 };
    D3D11_TEXTURE2D_DESC t = {};
    t.Width = c->w;
    t.Height = c->h;
    t.MipLevels = t.ArraySize = t.SampleDesc.Count = 1;
    t.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    t.BindFlags = D3D11_BIND_RENDER_TARGET;
    D3D11_TEXTURE2D_DESC z = t, s = t;
    z.Format = DXGI_FORMAT_D32_FLOAT;
    z.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    s.Usage = D3D11_USAGE_STAGING;
    s.BindFlags = 0;
    s.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    int ok =
        SUCCEEDED(dev->CreateBuffer(&b, &data, &buffer)) &&
        SUCCEEDED(dev->CreateTexture2D(&t, 0, &color)) &&
        SUCCEEDED(dev->CreateTexture2D(&z, 0, &depth)) &&
        SUCCEEDED(dev->CreateTexture2D(&s, 0, &copy)) &&
        SUCCEEDED(dev->CreateRenderTargetView(color, 0, &target)) &&
        SUCCEEDED(dev->CreateDepthStencilView(depth, 0, &zview));
    if (ok) {
        const float nothing[4] = { 0, 0, 0, 0 };
        UINT stride = 6 * sizeof(float), offset = 0;
        D3D11_VIEWPORT view = { 0, 0, (float)c->w, (float)c->h, 0, 1 };
        ctx->ClearRenderTargetView(target, nothing);
        ctx->ClearDepthStencilView(zview, D3D11_CLEAR_DEPTH, 1, 0);
        ctx->OMSetRenderTargets(1, &target, zview);
        ctx->RSSetViewports(1, &view);
        ctx->RSSetState(raster);
        ctx->IASetInputLayout(d3d_layout);
        ctx->IASetVertexBuffers(0, 1, &buffer, &stride, &offset);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(vs, 0, 0);
        ctx->PSSetShader(ps, 0, 0);
        ctx->Draw(count, 0);
        ctx->CopyResource(copy, color);
        D3D11_MAPPED_SUBRESOURCE m;
        ok = SUCCEEDED(ctx->Map(copy, 0, D3D11_MAP_READ, 0, &m));
        if (ok) {
            D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
            ok = SUCCEEDED(c->dc->ID2D1RenderTarget::CreateBitmap(
                D2D1::SizeU(c->w, c->h), m.pData, m.RowPitch, bp, &bmp));
            ctx->Unmap(copy, 0);
        }
        if (ok) {
            c->dc->SetTransform(D2D1::Matrix3x2F::Identity());
            c->dc->ID2D1RenderTarget::DrawBitmap(bmp, D2D1::RectF(0, 0, (float)c->w, (float)c->h));
        }
        ctx->ClearState();
    }
    drop(bmp); drop(zview); drop(target); drop(copy); drop(depth); drop(color); drop(buffer);
    if (dev && FAILED(dev->GetDeviceRemovedReason())) d3d_discard();
    return ok;
}

extern "C" {

int gpu_3d(HWND h, const int *in, unsigned count) {
    Canvas *c = draw(h);
    if (!c || !count || !d3d_start()) return 0;
    float *out = (float *)malloc(count * 6 * sizeof(float));
    if (!out) return 0;
    for (unsigned i = 0; i < count; i++, in += 4) {
        float *o = out + i * 6;
        o[0] = 2 * in[0] * scale / c->w - 1;
        o[1] = 1 - 2 * in[1] * scale / c->h;
        o[2] = in[2] / 65535.0f;
        o[3] = ((in[3] >> 16) & 255) / 255.0f;
        o[4] = ((in[3] >> 8) & 255) / 255.0f;
        o[5] = (in[3] & 255) / 255.0f;
    }
    int ok = d3d_render(c, out, count);
    free(out);
    return ok;
}

void gpu_scale(int dpi) { scale = dpi / 96.0f; }
int gpu_hardware(void) { return hardware; }

void gpu_drop(HWND hwnd) {
    for (int i = 0; i < CANVASES; i++) if (canvases[i].hwnd == hwnd) discard(&canvases[i]);
}

void gpu_present(HWND hwnd) {
    Canvas *c = canvas(hwnd);
    ID2D1Bitmap *bmp = 0;
    if (!c) return;
    if (c->drawing) {
        c->drawing = 0;
        if (c->dc->EndDraw() == D2DERR_RECREATE_TARGET) {   /* driver restarted */
            discard(c);
            return;
        }
    }
    if (FAILED(c->back->GetBitmap(&bmp))) return;
    c->screen->BeginDraw();
    D2D1_RECT_F all = D2D1::RectF(0, 0, (float)c->w, (float)c->h);
    c->screen->DrawBitmap(bmp, all, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR, all);
    bmp->Release();
    if (c->screen->EndDraw() == D2DERR_RECREATE_TARGET) discard(c);
}

void gpu_clear(HWND h, unsigned rgb) {
    Canvas *c = draw(h);
    if (c) c->dc->Clear(D2D1::ColorF(rgb & 0xFFFFFF));
}

void gpu_rect(HWND h, float x, float y, float w, float ht, float r, unsigned rgb, int alpha) {
    Canvas *c = draw(h);
    if (c) fill(c, colour(c, rgb, alpha), x, y, w, ht, r);
}

void gpu_gradient(HWND h, float x, float y, float w, float ht, float r, unsigned a, unsigned b, int vertical) {
    Canvas *c = draw(h);
    if (!c) return;
    D2D1_GRADIENT_STOP s[2] = { { 0, D2D1::ColorF(a & 0xFFFFFF) }, { 1, D2D1::ColorF(b & 0xFFFFFF) } };
    ID2D1GradientStopCollection *stops = 0;
    ID2D1LinearGradientBrush *brush = 0;
    if (SUCCEEDED(c->dc->ID2D1RenderTarget::CreateGradientStopCollection(s, 2, &stops)) &&
        SUCCEEDED(c->dc->ID2D1RenderTarget::CreateLinearGradientBrush(
            D2D1::LinearGradientBrushProperties(D2D1::Point2F(x, y),
                D2D1::Point2F(vertical ? x : x + w, vertical ? y + ht : y)), stops, &brush)))
        fill(c, brush, x, y, w, ht, r);
    drop(brush);
    drop(stops);
}

void gpu_border(HWND h, float x, float y, float w, float ht, float r, unsigned rgb, float thick, int alpha) {
    Canvas *c = draw(h);
    if (c && w > 0 && ht > 0) c->dc->DrawRoundedRectangle(rounded(x, y, w, ht, r), colour(c, rgb, alpha), thick);
}

void gpu_shadow(HWND h, float x, float y, float w, float ht, float r, int size, int strength) {
    Canvas *c = draw(h);
    if (!c || size <= 0 || w <= 0 || ht <= 0) return;
    if (size > 40) size = 40;
    /* at most 8 translucent layers: the card may be as tall as the window */
    int layers = size < 8 ? size : 8, step = strength / layers;
    ID2D1SolidColorBrush *b = colour(c, 0, step < 1 ? 1 : step);
    for (int i = layers; i > 0; i--) {
        float grow = (float)size * i / layers;
        fill(c, b, x - grow, y + size / 3.0f - grow, w + grow * 2, ht + grow * 2, r + grow);
    }
}

void gpu_ellipse(HWND h, float x, float y, float w, float ht, unsigned rgb, int alpha) {
    Canvas *c = draw(h);
    if (c) c->dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x + w / 2, y + ht / 2), w / 2, ht / 2),
                              colour(c, rgb, alpha));
}

void gpu_line(HWND h, float x1, float y1, float x2, float y2, unsigned rgb, float width, int alpha) {
    static ID2D1StrokeStyle *ends;
    Canvas *c = draw(h);
    if (!c) return;
    if (!ends) factory->ID2D1Factory::CreateStrokeStyle(
        D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND), 0, 0, &ends);
    c->dc->DrawLine(D2D1::Point2F(x1, y1), D2D1::Point2F(x2, y2), colour(c, rgb, alpha), width, ends);
}

void gpu_triangle(HWND h, float x1, float y1, float x2, float y2, float x3, float y3,
                  unsigned rgb, int alpha) {
    Canvas *c = draw(h);
    if (!c) return;
    ID2D1PathGeometry1 *path = 0;
    ID2D1GeometrySink *sink = 0;
    if (FAILED(factory->CreatePathGeometry(&path))) return;
    if (SUCCEEDED(path->Open(&sink))) {
        sink->BeginFigure(D2D1::Point2F(x1, y1), D2D1_FIGURE_BEGIN_FILLED);
        sink->AddLine(D2D1::Point2F(x2, y2));
        sink->AddLine(D2D1::Point2F(x3, y3));
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        if (SUCCEEDED(sink->Close())) c->dc->FillGeometry(path, colour(c, rgb, alpha));
        sink->Release();
    }
    path->Release();
}

/* ---------------------------------------------------------- glass */

void gpu_glass(HWND h, float x, float y, float w, float ht, float r) {
    Canvas *c = draw(h);
    if (!c || w < 4 || ht < 4) return;
    /* the part of the canvas behind the panel, in pixels */
    int left = (int)(x * scale), top = (int)(y * scale);
    int right = (int)((x + w) * scale), bottom = (int)((y + ht) * scale);
    if (left < 0) left = 0;
    if (top < 0) top = 0;
    if (right > (int)c->w) right = (int)c->w;
    if (bottom > (int)c->h) bottom = (int)c->h;
    if (right - left < 4 || bottom - top < 4) return;
    unsigned gw = right - left, gh = bottom - top;

    Grab *g = 0, *old = &c->grab[0];
    for (int i = 0; i < GRABS; i++) {
        if (c->grab[i].bmp && c->grab[i].w == gw && c->grab[i].h == gh) { g = &c->grab[i]; break; }
        if (c->grab[i].used < old->used) old = &c->grab[i];
    }
    if (!g) {
        drop(old->bmp);
        D2D1_BITMAP_PROPERTIES p = D2D1::BitmapProperties(c->dc->GetPixelFormat(), 96, 96);
        if (FAILED(c->dc->ID2D1RenderTarget::CreateBitmap(D2D1::SizeU(gw, gh), 0, 0, p, &old->bmp))) return;
        old->w = gw;
        old->h = gh;
        g = old;
    }
    g->used = ++tick;
    c->dc->SetTransform(D2D1::Matrix3x2F::Identity());
    c->dc->Flush();
    D2D1_POINT_2U to = D2D1::Point2U(0, 0);
    D2D1_RECT_U from = D2D1::RectU(left, top, right, bottom);
    if (FAILED(g->bmp->CopyFromRenderTarget(&to, c->dc, &from))) return;

    if (!c->blur) {
        if (FAILED(c->dc->CreateEffect(CLSID_D2D1GaussianBlur, &c->blur))) return;
        c->blur->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, 6.0f * scale);
        c->blur->SetValue(D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, D2D1_BORDER_MODE_HARD);
    }
    c->blur->SetInput(0, g->bmp);

    ID2D1RoundedRectangleGeometry *shape = 0;
    if (FAILED(factory->ID2D1Factory::CreateRoundedRectangleGeometry(
            rounded(x * scale, y * scale, w * scale, ht * scale, r * scale), &shape))) return;
    c->dc->ID2D1RenderTarget::PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), shape), 0);
    D2D1_POINT_2F at = D2D1::Point2F((float)left, (float)top);
    c->dc->DrawImage(c->blur, &at);
    c->dc->FillRectangle(D2D1::RectF((float)left, (float)top, (float)right, (float)bottom),
                         colour(c, 0xFFFFFF, 18));
    c->dc->PopLayer();
    shape->Release();
}

/* ---------------------------------------------------------- text */

static IDWriteTextFormat *format(float size, int bold) {
    static struct { float size; int bold; IDWriteTextFormat *f; } cache[24];
    static int next;
    for (int i = 0; i < 24; i++)
        if (cache[i].f && cache[i].size == size && cache[i].bold == bold) return cache[i].f;
    IDWriteTextFormat *f = 0;
    if (FAILED(writer->CreateTextFormat(L"Segoe UI", 0, bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"", &f))) return 0;
    int i = next++ % 24;
    drop(cache[i].f);
    cache[i].size = size;
    cache[i].bold = bold;
    cache[i].f = f;
    return f;
}

/* Shaping text is the costly part, so a laid out text is kept for next frames. */
#define LAYOUTS 1024
struct Layout { WCHAR *text; size_t n; float size, w, h; int bold, align, middle, wrap; IDWriteTextLayout *layout; };

static IDWriteTextLayout *layout(const WCHAR *s, float size, int bold, float w, float h,
                                 int align, int middle, int wrap) {
    static Layout cache[LAYOUTS];
    size_t n = wcslen(s);
    unsigned long long key = 1469598103934665603ULL;
    for (size_t i = 0; i < n; i++) key = (key ^ s[i]) * 1099511628211ULL;
    key = (key ^ (unsigned)(size * 16) ^ (unsigned)(w * 4) << 12 ^ (unsigned)bold << 30) * 1099511628211ULL;
    Layout *l = &cache[(key >> 20) % LAYOUTS];
    if (l->layout && l->n == n && l->size == size && l->w == w && l->h == h && l->bold == bold &&
        l->align == align && l->middle == middle && l->wrap == wrap && !memcmp(l->text, s, n * sizeof(WCHAR)))
        return l->layout;
    IDWriteTextFormat *f = format(size, bold);
    IDWriteTextLayout *t = 0;
    if (!f || FAILED(writer->CreateTextLayout(s, (UINT32)n, f, w, h, &t))) return 0;
    t->SetTextAlignment(align == 1 ? DWRITE_TEXT_ALIGNMENT_CENTER
                        : align == 2 ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING);
    t->SetParagraphAlignment(middle ? DWRITE_PARAGRAPH_ALIGNMENT_CENTER : DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    t->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
    if (!wrap) {
        IDWriteInlineObject *dots = 0;
        DWRITE_TRIMMING trim = { DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
        if (SUCCEEDED(writer->CreateEllipsisTrimmingSign(f, &dots))) {
            t->SetTrimming(&trim, dots);
            dots->Release();
        }
    }
    drop(l->layout);
    free(l->text);
    l->text = (WCHAR *)malloc((n + 1) * sizeof(WCHAR));
    if (!l->text) { l->n = 0; t->Release(); return 0; }
    memcpy(l->text, s, (n + 1) * sizeof(WCHAR));
    l->n = n; l->size = size; l->w = w; l->h = h;
    l->bold = bold; l->align = align; l->middle = middle; l->wrap = wrap;
    l->layout = t;
    return t;
}

void gpu_text(HWND h, const WCHAR *s, float x, float y, float w, float ht, float size, int bold,
              unsigned rgb, int align, int middle) {
    Canvas *c = draw(h);
    if (!c || w <= 0 || ht <= 0 || size <= 0 || !*s) return;
    /* one line with "..." unless the box has room for two or the text says so */
    int wrap = !middle || ht >= size * 2.6f || wcschr(s, L'\n') != 0;
    IDWriteTextLayout *t = layout(s, size, bold, w, ht, align, middle, wrap);
    if (t) c->dc->DrawTextLayout(D2D1::Point2F(x, y), t, colour(c, rgb, 255),
                                 (D2D1_DRAW_TEXT_OPTIONS)4 /* colour emoji */);
}

void gpu_measure(const WCHAR *s, float size, int bold, float max_width, float *w, float *h) {
    DWRITE_TEXT_METRICS m;
    *w = *h = 0;
    if (!factories() || size <= 0) return;
    IDWriteTextLayout *t = layout(s, size, bold, max_width > 0 ? max_width : 100000.0f, 100000.0f,
                                  0, 0, max_width > 0);
    if (t && SUCCEEDED(t->GetMetrics(&m))) {
        *w = m.widthIncludingTrailingWhitespace;
        *h = m.height;
    }
}

/* ---------------------------------------------------------- pictures */

/* uploads the picture to the video card once */
static ID2D1Bitmap *texture(Canvas *c, GpuImage *m) {
    if (m->texture && m->owner == c && m->generation == c->generation) return (ID2D1Bitmap *)m->texture;
    gpu_forget(m);
    ID2D1Bitmap *b = 0;
    D2D1_BITMAP_PROPERTIES p = D2D1::BitmapProperties(
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
    if (FAILED(c->dc->ID2D1RenderTarget::CreateBitmap(D2D1::SizeU(m->w, m->h), m->pixels, m->w * 4, p, &b)))
        return 0;
    m->texture = b;
    m->owner = c;
    m->generation = c->generation;
    return b;
}

void gpu_forget(GpuImage *m) {
    if (m->texture) ((ID2D1Bitmap *)m->texture)->Release();
    m->texture = 0;
}

static ID2D1BitmapBrush1 *picture_brush(Canvas *c, ID2D1Bitmap *b, float x, float y, float sx, float sy, float alpha) {
    ID2D1BitmapBrush1 *brush = 0;
    D2D1_BITMAP_BRUSH_PROPERTIES1 p = { D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP,
                                        D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC };
    D2D1_BRUSH_PROPERTIES bp = D2D1::BrushProperties(alpha,
        D2D1::Matrix3x2F::Scale(sx, sy) * D2D1::Matrix3x2F::Translation(x, y));
    if (FAILED(c->dc->CreateBitmapBrush(b, &p, &bp, &brush))) return 0;
    return brush;
}

void gpu_image(HWND h, GpuImage *m, float x, float y, float w, float ht, float r, int alpha, int mode) {
    Canvas *c = draw(h);
    if (!c || w <= 0 || ht <= 0 || m->w < 1 || m->h < 1) return;
    ID2D1Bitmap *b = texture(c, m);
    if (!b) return;
    float sx = w / m->w, sy = ht / m->h;
    if (mode == 0) { float s = sx > sy ? sx : sy; sx = sy = s; }
    if (mode == 1) {
        float s = sx < sy ? sx : sy;
        sx = sy = s;
        x += (w - m->w * s) / 2; w = m->w * s;
        y += (ht - m->h * s) / 2; ht = m->h * s;
    }
    if (alpha < 0) alpha = 0;
    if (alpha > 255) alpha = 255;
    ID2D1BitmapBrush1 *brush = picture_brush(c, b, x + (w - m->w * sx) / 2, y + (ht - m->h * sy) / 2,
                                             sx, sy, alpha / 255.0f);
    if (brush) {
        fill(c, brush, x, y, w, ht, r);
        brush->Release();
    }
}

/* a white picture painted in any colour: the picture is the opacity of a layer */
void gpu_icon(HWND h, GpuImage *m, float x, float y, float size, unsigned rgb) {
    Canvas *c = draw(h);
    if (!c || size <= 0 || m->w < 1 || m->h < 1) return;
    ID2D1Bitmap *b = texture(c, m);
    if (!b) return;
    ID2D1BitmapBrush1 *mask = picture_brush(c, b, x, y, size / m->w, size / m->h, 1);
    if (!mask) return;
    D2D1_RECT_F box = D2D1::RectF(x, y, x + size, y + size);
    c->dc->ID2D1RenderTarget::PushLayer(D2D1::LayerParameters(box, 0, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                        D2D1::IdentityMatrix(), 1, mask), 0);
    c->dc->FillRectangle(box, colour(c, rgb, 255));
    c->dc->PopLayer();
    mask->Release();
}

}
