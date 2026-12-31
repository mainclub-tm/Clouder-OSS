/* the pixel work of gfx_glass: plain C and SSE2, no Windows calls */
#include <emmintrin.h>
#include <math.h>
#include <stddef.h>
#include <string.h>

static unsigned long long glass_hash(const unsigned *px, size_t n) {
    unsigned long long key = 1469598103934665603ULL, two;
    size_t i;
    for (i = 0; i + 2 <= n; i += 2) {           /* two pixels a step */
        memcpy(&two, px + i, 8);
        key = (key ^ two) * 1099511628211ULL;
        key ^= key >> 29;
    }
    if (i < n) key = (key ^ px[i]) * 1099511628211ULL;
    return key;
}

static __m128i glass_load(unsigned p) {         /* 4 bytes -> 4 words */
    return _mm_unpacklo_epi8(_mm_cvtsi32_si128((int)p), _mm_setzero_si128());
}

/* box blur along rows: all channels of a pixel at once, no division */
static void blur_rows(const unsigned *src, unsigned *dst, int w, int h, int rad) {
    int c = rad * 2 + 1, x, y;
    __m128i inv = _mm_set1_epi16((short)(65536 / c + 1));
    for (y = 0; y < h; y++) {
        const unsigned *s = src + (size_t)y * w;
        unsigned *d = dst + (size_t)y * w;
        __m128i sum = _mm_setzero_si128();
        for (x = -rad; x <= rad; x++) sum = _mm_add_epi16(sum, glass_load(s[x < 0 ? 0 : x >= w ? w - 1 : x]));
        for (x = 0; x < w; x++) {
            int in = x + rad + 1, out = x - rad;
            __m128i avg = _mm_mulhi_epu16(sum, inv);
            d[x] = (unsigned)_mm_cvtsi128_si32(_mm_packus_epi16(avg, avg));
            if (in >= w) in = w - 1;
            if (out < 0) out = 0;
            sum = _mm_sub_epi16(_mm_add_epi16(sum, glass_load(s[in])), glass_load(s[out]));
        }
    }
}

/* the same down the columns, walking memory row by row (sum: w * 4 words) */
static void blur_columns(const unsigned *src, unsigned *dst, int w, int h, int rad, unsigned short *sum) {
    int c = rad * 2 + 1, x, y, i;
    __m128i inv = _mm_set1_epi16((short)(65536 / c + 1)), zero = _mm_setzero_si128();
    memset(sum, 0, (size_t)w * 8);
    for (i = -rad; i <= rad; i++) {
        const unsigned *s = src + (size_t)(i < 0 ? 0 : i >= h ? h - 1 : i) * w;
        for (x = 0; x < w; x++) {
            __m128i t = _mm_loadl_epi64((const __m128i *)(sum + x * 4));
            _mm_storel_epi64((__m128i *)(sum + x * 4), _mm_add_epi16(t, glass_load(s[x])));
        }
    }
    for (y = 0; y < h; y++) {
        int in = y + rad + 1 >= h ? h - 1 : y + rad + 1, out = y - rad < 0 ? 0 : y - rad;
        const unsigned *a = src + (size_t)in * w, *b = src + (size_t)out * w;
        unsigned *d = dst + (size_t)y * w;
        for (x = 0; x + 2 <= w; x += 2) {
            __m128i t = _mm_loadu_si128((const __m128i *)(sum + x * 4));
            __m128i avg = _mm_mulhi_epu16(t, inv);
            __m128i add = _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)(a + x)), zero);
            __m128i sub = _mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i *)(b + x)), zero);
            _mm_storel_epi64((__m128i *)(d + x), _mm_packus_epi16(avg, avg));
            _mm_storeu_si128((__m128i *)(sum + x * 4), _mm_sub_epi16(_mm_add_epi16(t, add), sub));
        }
        if (x < w) {
            __m128i t = _mm_loadl_epi64((const __m128i *)(sum + x * 4));
            __m128i avg = _mm_mulhi_epu16(t, inv);
            d[x] = (unsigned)_mm_cvtsi128_si32(_mm_packus_epi16(avg, avg));
            _mm_storel_epi64((__m128i *)(sum + x * 4), _mm_sub_epi16(_mm_add_epi16(t, glass_load(a[x])), glass_load(b[x])));
        }
    }
}

/* rounded edges bend and shine; the flat middle is only brightened (table) */
static void glass_shade(const unsigned *a, unsigned *px, int W, int H, float R, float bevel) {
    static unsigned char lift[256];
    float hw = W / 2.0f, hh = H / 2.0f;
    int x, y, v;
    if (!lift[0])
        for (v = 0; v < 256; v++) { float f = v * 1.08f + 14; lift[v] = (unsigned char)(f > 255 ? 255 : f); }
    if (R > hw) R = hw;
    if (R > hh) R = hh;
    for (y = 0; y < H; y++) {
        float cy = y + .5f - hh, qy = fabsf(cy) - (hh - R);
        float edge_y = hh - fabsf(cy);
        int from = W, to = W;                   /* the flat part of this row */
        if (edge_y >= bevel) {
            float m = qy > 0 && R > bevel ? R : bevel;
            from = (int)ceilf(m);
            to = W - from;
            if (from >= to) from = to = W;
        }
        for (x = 0; x < W; x++) {
            float cx, qx, ox, oy, in, dist, cov, e, bend, shine;
            int sx, sy, ch;
            unsigned s, o, res = 0;
            if (x == from) {
                for (; x < to; x++) {
                    s = a[(size_t)y * W + x];
                    px[(size_t)y * W + x] = lift[s & 255] | (unsigned)lift[s >> 8 & 255] << 8 |
                                            (unsigned)lift[s >> 16 & 255] << 16;
                }
                x--;
                continue;
            }
            cx = x + .5f - hw; qx = fabsf(cx) - (hw - R);
            ox = qx > 0 ? qx : 0; oy = qy > 0 ? qy : 0; in = qx > qy ? qx : qy;
            dist = sqrtf(ox * ox + oy * oy) + (in < 0 ? in : 0) - R; cov = .5f - dist;
            if (cov <= 0) continue;
            if (cov > 1) cov = 1;
            e = 1 + dist / bevel; if (e < 0) e = 0;
            bend = 1 - .22f * e * e;
            sx = (int)(hw + cx * (qx > qy ? bend : 1)); sy = (int)(hh + cy * (qy >= qx ? bend : 1));
            if (sx < 0) sx = 0; if (sx >= W) sx = W - 1; if (sy < 0) sy = 0; if (sy >= H) sy = H - 1;
            s = a[(size_t)sy * W + sx]; o = px[(size_t)y * W + x];
            shine = 14 + 90 * e * e * e * e * (1 - .55f * y / H);
            for (ch = 0; ch < 24; ch += 8) {
                float val = (s >> ch & 255) * 1.08f + shine; if (val > 255) val = 255;
                res |= (unsigned)(val * cov + (o >> ch & 255) * (1 - cov)) << ch;
            }
            px[(size_t)y * W + x] = res;
        }
    }
}
