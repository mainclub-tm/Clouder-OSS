/* clouder_std.c - native library: math, text, lists, maps, system.
 * A program's own function with the same name takes priority. */
#include <stdio.h>
#include <stdint.h>
#include <time.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#include <direct.h>
#include <process.h>
#else
#include <unistd.h>
#endif
#include "clouder_ext.h"

#define LIMIT 10000000

/* ---------------------------------------------------------- helpers */
static Arr *arr(int i, i64 argc, const i64 *v, const i64 *t) {
    if (i >= argc || t[i] != V_ARR) die("array expected", 0);
    return (Arr *)v[i];
}
static Map *mp(int i, i64 argc, const i64 *v, const i64 *t) {
    if (i >= argc || t[i] != V_MAP) die("map expected", 0);
    return (Map *)v[i];
}
#define ARR(i) arr(i, argc, v, t)
#define MAP(i) mp(i, argc, v, t)
static void push(Arr *a, Val x) {
    if (a->n >= LIMIT) die("bad array size", 0);
    cld_push_val(a, x.v, x.t);
}
static Val varr(Arr *a) { Val r = { (i64)a, V_ARR }; return r; }
static Val vstrn(const char *s, size_t n) { Val r = { (i64)cld_dup(s, n), V_STR }; return r; }
static void ret_n(Val *out, const char *s, size_t n) { *out = vstrn(s, n); }
static char *blank(size_t n) {
    if (n > (size_t)LIMIT * 8) die("string is too big", 0);
    return cld_alloc_atomic(n + 1);
}
static void ret_owned(Val *out, const char *s) { out->v = (i64)s; out->t = V_STR; }

/* order: numbers before strings before others */
static int order(const Val *a, const Val *b) {
    if (a->t != b->t) return a->t < b->t ? -1 : 1;
    if (a->t == V_STR) return strcmp((const char *)a->v, (const char *)b->v);
    return a->v < b->v ? -1 : a->v > b->v;
}
static int by_order(const void *a, const void *b) { return order(a, b); }
static int equal(Val a, Val b, int level) {
    i64 i;
    if (a.t != b.t) return 0;
    if (a.t == V_STR) return !strcmp((const char *)a.v, (const char *)b.v);
    if (a.t == V_INT || a.v == b.v) return a.v == b.v;
    if (level > 100) die("value is nested too deeply", 0);
    if (a.t == V_ARR) {
        Arr *x = (Arr *)a.v, *y = (Arr *)b.v;
        if (x->n != y->n) return 0;
        for (i = 0; i < x->n; i++) if (!equal(x->items[i], y->items[i], level + 1)) return 0;
        return 1;
    } else {
        Map *x = (Map *)a.v, *y = (Map *)b.v;
        i64 j;
        if (x->keys->n != y->keys->n) return 0;
        for (i = 0; i < x->keys->n; i++) {
            for (j = 0; j < y->keys->n; j++)
                if (!strcmp((char *)x->keys->items[i].v, (char *)y->keys->items[j].v)) break;
            if (j == y->keys->n || !equal(x->vals->items[i], y->vals->items[j], level + 1)) return 0;
        }
        return 1;
    }
}
static int has_value(Arr *a, Val x) {
    i64 i;
    for (i = 0; i < a->n; i++) if (equal(a->items[i], x, 0)) return 1;
    return 0;
}

/* ---------------------------------------------------------- math */
FN(f_mod) {         /* result has the sign of the divisor */
    i64 a = INT(0), b = INT(1), r;
    if (!b) die("division by zero", 0);
    r = b == -1 ? 0 : a % b;
    if (r && ((r < 0) != (b < 0))) r += b;
    ret_int(out, r);
}
FN(f_div_floor) {
    i64 a = INT(0), b = INT(1), q;
    if (!b) die("division by zero", 0);
    if (b == -1) { ret_int(out, (i64)(0 - (uint64_t)a)); return; }
    q = a / b;
    if (a % b && ((a < 0) != (b < 0))) q--;
    ret_int(out, q);
}
FN(f_mod_pow) {
    i64 b = INT(0), e = INT(1), m = INT(2);
    uint64_t r, x;
    if (m <= 0 || e < 0) die("bad argument", 0);
    r = 1 % (uint64_t)m;
    x = (uint64_t)((b % m + m) % m);
    while (e) {
        if (e & 1) r = (uint64_t)((unsigned __int128)r * x % (uint64_t)m);
        x = (uint64_t)((unsigned __int128)x * x % (uint64_t)m);
        e >>= 1;
    }
    ret_int(out, (i64)r);
}
FN(f_popcount) { ret_int(out, __builtin_popcountll((unsigned long long)INT(0))); }
FN(f_bit_length) { uint64_t x = (uint64_t)INT(0); ret_int(out, x ? 64 - __builtin_clzll(x) : 0); }
FN(f_to_base) {
    i64 n = INT(0), base = INT(1);
    char b[70], *p = b + sizeof b;
    uint64_t u = n < 0 ? 0 - (uint64_t)n : (uint64_t)n;
    if (base < 2 || base > 36) die("base must be 2..36", 0);
    do { *--p = "0123456789abcdefghijklmnopqrstuvwxyz"[u % (uint64_t)base]; u /= (uint64_t)base; } while (u);
    if (n < 0) *--p = '-';
    ret_n(out, p, (size_t)(b + sizeof b - p));
}
static int parse(const char *s, int base, i64 *to) {
    uint64_t n = 0, max;
    int neg = 0, any = 0, d;
    while (*s == ' ' || *s == '\t') s++;
    if (*s == '-' || *s == '+') neg = *s++ == '-';
    max = (uint64_t)INT64_MAX + (uint64_t)neg;
    for (; *s; s++) {
        d = *s >= '0' && *s <= '9' ? *s - '0' : *s >= 'a' && *s <= 'z' ? *s - 'a' + 10 :
            *s >= 'A' && *s <= 'Z' ? *s - 'A' + 10 : 99;
        if (d >= base) break;
        if (n > (max - (uint64_t)d) / (uint64_t)base) return 0;
        n = n * (uint64_t)base + (uint64_t)d;
        any = 1;
    }
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
    if (!any || *s) return 0;
    *to = (i64)(neg ? 0 - n : n);
    return 1;
}
FN(f_from_base) {
    i64 base = INT(1), r = 0;
    if (base < 2 || base > 36) die("base must be 2..36", 0);
    if (!parse(STR(0), (int)base, &r)) die("not a number", 0);
    ret_int(out, r);
}
FN(f_parse_int) {   /* (text, fallback) */
    i64 r = 0;
    ret_int(out, parse(STR(0), 10, &r) ? r : (argc > 1 ? INT(1) : 0));
}

/* ---------------------------------------------------------- text */
FN(f_ord) { ret_int(out, (unsigned char)*STR(0)); }
FN(f_char_at) {
    const char *s = STR(0);
    i64 i = INT(1);
    if (i < 0 || (uint64_t)i >= strlen(s)) die("index out of range", 0);
    ret_n(out, s + i, 1);
}
FN(f_rfind) {
    const char *s = STR(0), *p = STR(1), *at, *last = 0;
    for (at = s; (at = strstr(at, p)) != 0; at++) { last = at; if (!*at) break; }
    ret_int(out, last ? last - s : -1);
}
static int space(char c) { return c && (unsigned char)c <= ' '; }
FN(f_trim_left) { const char *s = STR(0); while (space(*s)) s++; ret_str(out, s); }
FN(f_trim_right) {
    const char *s = STR(0);
    size_t n = strlen(s);
    while (n && space(s[n - 1])) n--;
    ret_n(out, s, n);
}
static void pad(Val *out, const char *s, i64 width, char fill, int mode) {
    size_t n = strlen(s), total, left;
    char *r;
    if (width <= (i64)n) { ret_str(out, s); return; }
    r = blank((size_t)width);
    total = (size_t)width - n;
    left = mode == 0 ? total / 2 : total;
    memset(r, fill, (size_t)width);
    memcpy(r + left, s, n);
    ret_owned(out, r);
}
FN(f_center) { pad(out, STR(0), INT(1), argc > 2 && *STR(2) ? *STR(2) : ' ', 0); }
FN(f_zfill) {       /* (number, width): keeps the minus sign in front */
    i64 n = INT(0), w = INT(1);
    char b[32];
    snprintf(b, sizeof b, "%lld", n);
    pad(out, b + (n < 0), n < 0 ? w - 1 : w, '0', 1);
    if (n < 0) {
        const char *s = (const char *)out->v;
        char *r = blank(strlen(s) + 1);
        r[0] = '-';
        strcpy(r + 1, s);
        ret_owned(out, r);
    }
}
static int up(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
static int low(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static int alpha(int c) { return (up(c) >= 'A' && up(c) <= 'Z'); }
static int digit(int c) { return c >= '0' && c <= '9'; }
FN(f_title_case) {
    const char *s = STR(0);
    char *r = cld_dup(s, strlen(s)), *p;
    int start = 1;
    for (p = r; *p; p++) {
        *p = (char)(start ? up((unsigned char)*p) : low((unsigned char)*p));
        start = space(*p) || *p == '-';
    }
    ret_owned(out, r);
}
FN(f_swap_case) {
    const char *s = STR(0);
    char *r = cld_dup(s, strlen(s)), *p;
    for (p = r; *p; p++) *p = (char)(up(*p) == *p ? low(*p) : up(*p));
    ret_owned(out, r);
}
static int all(const char *s, int (*test)(int)) {
    if (!*s) return 0;
    for (; *s; s++) if (!test((unsigned char)*s)) return 0;
    return 1;
}
static int is_sp(int c) { return c <= ' '; }
static int is_up(int c) { return c >= 'A' && c <= 'Z'; }
static int is_low(int c) { return c >= 'a' && c <= 'z'; }
static int is_alnum_(int c) { return alpha(c) || digit(c); }
FN(f_is_alpha) { ret_int(out, all(STR(0), alpha)); }
FN(f_is_numeric) { ret_int(out, all(STR(0), digit)); }
FN(f_is_alnum) { ret_int(out, all(STR(0), is_alnum_)); }
FN(f_is_space) { ret_int(out, all(STR(0), is_sp)); }
FN(f_is_upper) { ret_int(out, all(STR(0), is_up)); }
FN(f_is_lower) { ret_int(out, all(STR(0), is_low)); }
FN(f_lines) {
    const char *s = STR(0), *p;
    Arr *a = cld_array();
    while (*s) {
        size_t n;
        p = strchr(s, '\n');
        n = p ? (size_t)(p - s) : strlen(s);
        push(a, vstrn(s, n && s[n - 1] == '\r' ? n - 1 : n));
        s += n + (p != 0);
    }
    ret_arr(out, a);
}
FN(f_words) {
    const char *s = STR(0), *p;
    Arr *a = cld_array();
    for (;;) {
        while (space(*s)) s++;
        if (!*s) break;
        for (p = s; *p && !space(*p); p++) {}
        push(a, vstrn(s, (size_t)(p - s)));
        s = p;
    }
    ret_arr(out, a);
}
static size_t utf8_width(const char *s) {
    size_t n = 1;
    while (((unsigned char)s[n] & 0xC0) == 0x80) n++;
    return n;
}
FN(f_chars) {       /* UTF-8 aware */
    const char *s = STR(0);
    Arr *a = cld_array();
    while (*s) { size_t n = utf8_width(s); push(a, vstrn(s, n)); s += n; }
    ret_arr(out, a);
}
FN(f_utf8_len) {
    const char *s = STR(0);
    i64 n = 0;
    for (; *s; s++) if (((unsigned char)*s & 0xC0) != 0x80) n++;
    ret_int(out, n);
}
typedef struct { char *p; size_t n, cap; } Text;
static void add(Text *b, const char *s, size_t n) {
    if (b->n + n + 1 > b->cap) {
        size_t cap = (b->n + n + 1) * 2;
        char *bigger = blank(cap);
        if (b->n) memcpy(bigger, b->p, b->n);
        b->p = bigger;
        b->cap = cap;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}
static void done(Val *out, Text *b) { add(b, "", 0); ret_owned(out, b->p); }
FN(f_format) {      /* format("{} + {} = {}", 1, 2, 3); {{ and }} are braces */
    const char *s = STR(0);
    Text b = { 0 };
    i64 next = 1;
    char num[32];
    while (*s) {
        if ((s[0] == '{' && s[1] == '{') || (s[0] == '}' && s[1] == '}')) { add(&b, s, 1); s += 2; }
        else if (s[0] == '{' && s[1] == '}') {
            if (next >= argc) die("format: not enough arguments", 0);
            if (t[next] == V_STR) add(&b, (const char *)v[next], strlen((const char *)v[next]));
            else if (t[next] == V_INT) add(&b, num, (size_t)snprintf(num, sizeof num, "%lld", v[next]));
            else die("format: number or string expected", 0);
            next++; s += 2;
        } else add(&b, s++, 1);
    }
    done(out, &b);
}
FN(f_strip_prefix) {
    const char *s = STR(0), *p = STR(1);
    ret_str(out, strncmp(s, p, strlen(p)) ? s : s + strlen(p));
}
FN(f_strip_suffix) {
    const char *s = STR(0), *p = STR(1);
    size_t n = strlen(s), m = strlen(p);
    ret_n(out, s, m <= n && !strcmp(s + n - m, p) ? n - m : n);
}
FN(f_str_compare) { int c = strcmp(STR(0), STR(1)); ret_int(out, c < 0 ? -1 : c > 0); }
FN(f_escape_html) {
    const char *s = STR(0);
    Text b = { 0 };
    for (; *s; s++) {
        const char *r = *s == '&' ? "&amp;" : *s == '<' ? "&lt;" : *s == '>' ? "&gt;" :
                        *s == '"' ? "&quot;" : *s == '\'' ? "&#39;" : 0;
        if (r) add(&b, r, strlen(r)); else add(&b, s, 1);
    }
    done(out, &b);
}
FN(f_url_encode) {
    const unsigned char *s = (const unsigned char *)STR(0);
    Text b = { 0 };
    for (; *s; s++) {
        if (is_alnum_(*s) || strchr("-_.~", *s)) add(&b, (const char *)s, 1);
        else { char h[4]; snprintf(h, sizeof h, "%%%02X", *s); add(&b, h, 3); }
    }
    done(out, &b);
}
static int hexv(int c) { return digit(c) ? c - '0' : up(c) >= 'A' && up(c) <= 'F' ? up(c) - 'A' + 10 : -1; }
FN(f_url_decode) {
    const char *s = STR(0);
    Text b = { 0 };
    while (*s) {
        char c = *s++;
        if (c == '%' && hexv(s[0]) >= 0 && hexv(s[1]) >= 0) {
            c = (char)(hexv(s[0]) * 16 + hexv(s[1]));
            s += 2;
        } else if (c == '+') c = ' ';
        if (c) add(&b, &c, 1);
    }
    done(out, &b);
}
FN(f_levenshtein) {     /* edit distance in bytes */
    const char *a = STR(0), *c = STR(1);
    size_t n = strlen(a), m = strlen(c), i, j;
    i64 *row;
    if (n > 5000 || m > 5000) die("string is too big", 0);
    row = cld_alloc_atomic((m + 1) * sizeof *row);
    for (j = 0; j <= m; j++) row[j] = (i64)j;
    for (i = 1; i <= n; i++) {
        i64 diag = row[0];
        row[0] = (i64)i;
        for (j = 1; j <= m; j++) {
            i64 old = row[j], best = diag + (a[i - 1] != c[j - 1]);
            if (old + 1 < best) best = old + 1;
            if (row[j - 1] + 1 < best) best = row[j - 1] + 1;
            row[j] = best;
            diag = old;
        }
    }
    ret_int(out, row[m]);
}
FN(f_fnv1a) {
    const unsigned char *s = (const unsigned char *)STR(0);
    uint64_t h = 1469598103934665603ULL;
    for (; *s; s++) h = (h ^ *s) * 1099511628211ULL;
    ret_int(out, (i64)h);
}
FN(f_crc32) {
    const unsigned char *s = (const unsigned char *)STR(0);
    uint32_t c = 0xffffffffu;
    int k;
    for (; *s; s++) {
        c ^= *s;
        for (k = 0; k < 8; k++) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1)));
    }
    ret_int(out, (i64)(c ^ 0xffffffffu));
}
FN(f_csv_parse) {       /* text -> array of rows; quotes and "" supported */
    const char *s = STR(0);
    Arr *rows = cld_array(), *row = cld_array();
    Text b = { 0 };
    int quoted = 0, pending = 0;
    while (*s) {
        char c = *s++;
        if (quoted) {
            if (c == '"' && *s == '"') add(&b, s++, 1);
            else if (c == '"') quoted = 0;
            else add(&b, &c, 1);
        } else if (c == '"') { quoted = 1; pending = 1; }
        else if (c == ',') { push(row, vstrn(b.n ? b.p : "", b.n)); b.n = 0; pending = 1; }
        else if (c == '\n') {
            if (pending || b.n) push(row, vstrn(b.n ? b.p : "", b.n));
            push(rows, varr(row));
            row = cld_array(); b.n = 0; pending = 0;
        } else if (c != '\r') { add(&b, &c, 1); pending = 1; }
    }
    if (pending || b.n) { push(row, vstrn(b.n ? b.p : "", b.n)); push(rows, varr(row)); }
    ret_arr(out, rows);
}
FN(f_csv_line) {        /* array -> one CSV line */
    Arr *a = ARR(0);
    Text b = { 0 };
    char num[32];
    i64 i;
    for (i = 0; i < a->n; i++) {
        const char *s, *p;
        if (i) add(&b, ",", 1);
        if (a->items[i].t == V_INT) { snprintf(num, sizeof num, "%lld", a->items[i].v); s = num; }
        else if (a->items[i].t == V_STR) s = (const char *)a->items[i].v;
        else die("csv: number or string expected", 0);
        if (!strpbrk(s, ",\"\r\n")) { add(&b, s, strlen(s)); continue; }
        add(&b, "\"", 1);
        for (p = s; *p; p++) { if (*p == '"') add(&b, "\"", 1); add(&b, p, 1); }
        add(&b, "\"", 1);
    }
    done(out, &b);
}

/* ---------------------------------------------------------- lists */
static Arr *part(Arr *a, i64 from, i64 to) {
    Arr *r = cld_array();
    i64 i;
    if (from < 0) from = 0;
    if (to > a->n) to = a->n;
    for (i = from; i < to; i++) push(r, a->items[i]);
    return r;
}
FN(f_sorted) {          /* new array, numbers first, then text */
    Arr *a = ARR(0), *r = part(a, 0, a->n);
    qsort(r->items, (size_t)r->n, sizeof(Val), by_order);
    ret_arr(out, r);
}
FN(f_reversed) {
    Arr *a = ARR(0), *r = cld_array();
    i64 i;
    for (i = a->n; i-- > 0; ) push(r, a->items[i]);
    ret_arr(out, r);
}
FN(f_first) { Arr *a = ARR(0); if (!a->n) die("index out of range", 0); *out = a->items[0]; }
FN(f_last) { Arr *a = ARR(0); if (!a->n) die("index out of range", 0); *out = a->items[a->n - 1]; }
FN(f_take) { Arr *a = ARR(0); ret_arr(out, part(a, 0, INT(1))); }
FN(f_drop) { Arr *a = ARR(0); ret_arr(out, part(a, INT(1), a->n)); }
FN(f_insert) {
    Arr *a = ARR(0);
    i64 i = INT(1);
    Val x = { v[2], t[2] };
    if (i < 0 || i > a->n) die("index out of range", 0);
    push(a, x);
    memmove(a->items + i + 1, a->items + i, (size_t)(a->n - 1 - i) * sizeof(Val));
    a->items[i] = x;
    ret_int(out, 0);
}
FN(f_clear_items) { ARR(0)->n = 0; ret_int(out, 0); }
FN(f_fill) {
    Arr *a = ARR(0);
    Val x = { v[1], t[1] };
    i64 i;
    for (i = 0; i < a->n; i++) a->items[i] = x;
    ret_arr(out, a);
}
FN(f_concat_arrays) {
    Arr *a = ARR(0), *b = ARR(1), *r = part(a, 0, a->n);
    i64 i;
    for (i = 0; i < b->n; i++) push(r, b->items[i]);
    ret_arr(out, r);
}
FN(f_flatten) {         /* one level */
    Arr *a = ARR(0), *r = cld_array();
    i64 i, j;
    for (i = 0; i < a->n; i++) {
        if (a->items[i].t != V_ARR) push(r, a->items[i]);
        else {
            Arr *s = (Arr *)a->items[i].v;
            for (j = 0; j < s->n; j++) push(r, s->items[j]);
        }
    }
    ret_arr(out, r);
}
FN(f_chunk) {
    Arr *a = ARR(0), *r = cld_array();
    i64 n = INT(1), i;
    if (n <= 0) die("bad argument", 0);
    for (i = 0; i < a->n; i += n) {
        push(r, varr(part(a, i, n < a->n - i ? i + n : a->n)));
        if (n >= a->n) break;
    }
    ret_arr(out, r);
}
FN(f_zip) {
    Arr *a = ARR(0), *b = ARR(1), *r = cld_array();
    i64 i;
    for (i = 0; i < a->n && i < b->n; i++) {
        Arr *p = cld_array();
        push(p, a->items[i]);
        push(p, b->items[i]);
        push(r, varr(p));
    }
    ret_arr(out, r);
}
FN(f_rotate) {          /* positive: to the left */
    Arr *a = ARR(0), *r = cld_array();
    i64 k = INT(1), i;
    if (a->n) {
        k %= a->n;
        if (k < 0) k += a->n;
        for (i = 0; i < a->n; i++) push(r, a->items[(i + k) % a->n]);
    }
    ret_arr(out, r);
}
FN(f_product) {
    Arr *a = ARR(0);
    uint64_t p = 1;
    i64 i;
    for (i = 0; i < a->n; i++) {
        if (a->items[i].t != V_INT) die("number expected", 0);
        p *= (uint64_t)a->items[i].v;
    }
    ret_int(out, (i64)p);
}
FN(f_median) {
    Arr *a = ARR(0), *r = part(a, 0, a->n);
    i64 i, x, y;
    if (!r->n) die("index out of range", 0);
    for (i = 0; i < r->n; i++) if (r->items[i].t != V_INT) die("number expected", 0);
    qsort(r->items, (size_t)r->n, sizeof(Val), by_order);
    x = r->items[(r->n - 1) / 2].v;
    y = r->items[r->n / 2].v;
    ret_int(out, x + (i64)(((uint64_t)y - (uint64_t)x) / 2));
}
static void set_ops(i64 argc, const i64 *v, const i64 *t, Val *out, int mode) {
    Arr *a = ARR(0), *b = ARR(1), *r = cld_array();
    i64 i;
    for (i = 0; i < a->n; i++) {
        int in = has_value(b, a->items[i]);
        if ((mode == 0 || (mode == 1 ? in : !in)) && !has_value(r, a->items[i])) push(r, a->items[i]);
    }
    if (mode == 0) for (i = 0; i < b->n; i++) if (!has_value(r, b->items[i])) push(r, b->items[i]);
    ret_arr(out, r);
}
FN(f_union) { set_ops(argc, v, t, out, 0); }
FN(f_intersect) { set_ops(argc, v, t, out, 1); }
FN(f_difference) { set_ops(argc, v, t, out, 2); }
FN(f_deep_equal) {
    Val a = { v[0], t[0] }, b = { v[1], t[1] };
    ret_int(out, equal(a, b, 0));
}
static Val clone(Val x, int level) {
    i64 i;
    if (level > 100) die("value is nested too deeply", 0);
    if (x.t == V_ARR) {
        Arr *a = (Arr *)x.v, *r = cld_array();
        for (i = 0; i < a->n; i++) push(r, clone(a->items[i], level + 1));
        return varr(r);
    }
    if (x.t == V_MAP) {
        Map *m = (Map *)x.v, *r = cld_map();
        Val y = { (i64)r, V_MAP };
        for (i = 0; i < m->keys->n; i++) {
            push(r->keys, m->keys->items[i]);
            push(r->vals, clone(m->vals->items[i], level + 1));
        }
        return y;
    }
    return x;
}
FN(f_deep_copy) { Val x = { v[0], t[0] }; *out = clone(x, 0); }

/* ---------------------------------------------------------- maps */
static void ret_map(Val *out, Map *m) { out->v = (i64)m; out->t = V_MAP; }
static void put_all(Map *to, Map *from) {
    i64 i;
    for (i = 0; i < from->keys->n; i++)
        cld_set(to, (const char *)from->keys->items[i].v, from->vals->items[i].v, from->vals->items[i].t);
}
FN(f_values) { Map *m = MAP(0); ret_arr(out, part(m->vals, 0, m->vals->n)); }
FN(f_entries) {
    Map *m = MAP(0);
    Arr *r = cld_array();
    i64 i;
    for (i = 0; i < m->keys->n; i++) {
        Arr *p = cld_array();
        push(p, m->keys->items[i]);
        push(p, m->vals->items[i]);
        push(r, varr(p));
    }
    ret_arr(out, r);
}
FN(f_from_entries) {
    Arr *a = ARR(0);
    Map *m = cld_map();
    i64 i;
    for (i = 0; i < a->n; i++) {
        Arr *p;
        if (a->items[i].t != V_ARR) die("pair expected", 0);
        p = (Arr *)a->items[i].v;
        if (p->n != 2 || p->items[0].t != V_STR) die("pair expected", 0);
        cld_set(m, (const char *)p->items[0].v, p->items[1].v, p->items[1].t);
    }
    ret_map(out, m);
}
FN(f_get) {             /* (map, key, fallback) */
    Map *m = MAP(0);
    const char *k = STR(1);
    i64 i;
    for (i = 0; i < m->keys->n; i++)
        if (!strcmp((const char *)m->keys->items[i].v, k)) { *out = m->vals->items[i]; return; }
    out->v = v[2]; out->t = t[2];
}
FN(f_merge) { Map *a = MAP(0), *b = MAP(1), *r = cld_map(); put_all(r, a); put_all(r, b); ret_map(out, r); }
FN(f_invert) {
    Map *m = MAP(0), *r = cld_map();
    char num[32];
    i64 i;
    for (i = 0; i < m->vals->n; i++) {
        Val x = m->vals->items[i];
        const char *k = (const char *)x.v;
        if (x.t == V_INT) { snprintf(num, sizeof num, "%lld", x.v); k = num; }
        else if (x.t != V_STR) die("invert: number or string expected", 0);
        cld_set(r, k, m->keys->items[i].v, V_STR);
    }
    ret_map(out, r);
}
FN(f_frequencies) {     /* array of numbers or text -> {item: count} */
    Arr *a = ARR(0);
    Map *m = cld_map();
    char num[32];
    i64 i, j;
    for (i = 0; i < a->n; i++) {
        const char *k = (const char *)a->items[i].v;
        if (a->items[i].t == V_INT) { snprintf(num, sizeof num, "%lld", a->items[i].v); k = num; }
        else if (a->items[i].t != V_STR) die("number or string expected", 0);
        for (j = 0; j < m->keys->n; j++) if (!strcmp((char *)m->keys->items[j].v, k)) break;
        if (j < m->keys->n) m->vals->items[j].v++;
        else cld_set(m, k, 1, V_INT);
    }
    ret_map(out, m);
}

/* ---------------------------------------------------------- system */
#ifndef _WIN32
int cld_argc;
char **cld_argv;
#endif
FN(f_args) {            /* command line arguments, without the program name */
    Arr *a = cld_array();
    (void)argc; (void)v; (void)t;
#ifdef _WIN32
    {
        int i;
        for (i = 1; i < __argc; i++) push(a, vstrn(__argv[i], strlen(__argv[i])));
    }
#else
    {
        int i;
        for (i = 1; i < cld_argc; i++) push(a, vstrn(cld_argv[i], strlen(cld_argv[i])));
    }
#endif
    ret_arr(out, a);
}
FN(f_eprint) {
    i64 i;
    fflush(stdout);
    for (i = 0; i < argc; i++) {
        if (i) fputc(' ', stderr);
        if (t[i] == V_STR) fputs((const char *)v[i], stderr);
        else if (t[i] == V_INT) fprintf(stderr, "%lld", v[i]);
        else fputs("{...}", stderr);
    }
    fputc('\n', stderr);
    ret_int(out, 0);
}
FN(f_cwd) {
    char b[4096];
    (void)argc; (void)v; (void)t;
#ifdef _WIN32
    ret_str(out, _getcwd(b, sizeof b) ? b : "");
#else
    ret_str(out, getcwd(b, sizeof b) ? b : "");
#endif
}
#ifdef _WIN32
FN(f_chdir) { ret_int(out, _chdir(STR(0)) == 0); }
FN(f_rmdir) { ret_int(out, _rmdir(STR(0)) == 0); }
FN(f_pid) { (void)argc; (void)v; (void)t; ret_int(out, _getpid()); }
FN(f_set_env) { ret_int(out, _putenv_s(STR(0), STR(1)) == 0); }
#else
FN(f_chdir) { ret_int(out, chdir(STR(0)) == 0); }
FN(f_rmdir) { ret_int(out, rmdir(STR(0)) == 0); }
FN(f_pid) { (void)argc; (void)v; (void)t; ret_int(out, getpid()); }
FN(f_set_env) { ret_int(out, setenv(STR(0), STR(1), 1) == 0); }
#endif
FN(f_platform) {
    (void)argc; (void)v; (void)t;
#ifdef _WIN32
    ret_str(out, "windows");
#else
    ret_str(out, "unix");
#endif
}
FN(f_is_dir) {
    struct stat st;
    ret_int(out, !stat(STR(0), &st) && S_ISDIR(st.st_mode));
}
FN(f_file_size) {
    struct stat st;
    ret_int(out, stat(STR(0), &st) ? -1 : (i64)st.st_size);
}
FN(f_copy_file) {       /* fails if both names are the same file */
    const char *from = STR(0), *to = STR(1);
    char b[65536];
    size_t n;
    FILE *in, *o;
    int ok = 1;
#ifdef _WIN32
    ret_int(out, CopyFileA(from, to, FALSE) != 0);
    (void)b; (void)n; (void)in; (void)o; (void)ok;
#else
    struct stat x, y;
    if (!stat(from, &x) && !stat(to, &y) && x.st_dev == y.st_dev && x.st_ino == y.st_ino) { ret_int(out, 0); return; }
    in = fopen(from, "rb");
    if (!in) { ret_int(out, 0); return; }
    o = fopen(to, "wb");
    if (!o) { fclose(in); ret_int(out, 0); return; }
    while ((n = fread(b, 1, sizeof b, in)) > 0) if (fwrite(b, 1, n, o) != n) { ok = 0; break; }
    ok = !ferror(in) && ok;
    fclose(in);
    ok = !fclose(o) && ok;
    ret_int(out, ok);
#endif
}
static int is_sep(char c) {
#ifdef _WIN32
    return c == '/' || c == '\\';
#else
    return c == '/';
#endif
}
static const char *base_of(const char *s) {
    const char *p, *base = s;
    for (p = s; *p; p++) if (is_sep(*p)) base = p + 1;
    return base;
}
FN(f_path_join) {
    const char *a = STR(0), *b = STR(1);
    Text r = { 0 };
    if (!is_sep(*b)) {
        add(&r, a, strlen(a));
        if (r.n && !is_sep(r.p[r.n - 1])) add(&r, "/", 1);
    }
    add(&r, b, strlen(b));
    done(out, &r);
}
FN(f_path_base) { ret_str(out, base_of(STR(0))); }
FN(f_path_dir) {
    const char *s = STR(0), *b = base_of(s);
    size_t n = (size_t)(b - s);
    if (n > 1) n--;
    ret_n(out, s, n);
}
FN(f_path_ext) {
    const char *b = base_of(STR(0)), *d = strrchr(b, '.');
    ret_str(out, d && d != b ? d : "");
}
FN(f_unix_time) { (void)argc; (void)v; (void)t; ret_int(out, (i64)time(0)); }
FN(f_format_time) {     /* (unix seconds, strftime pattern), local time */
    time_t when = (time_t)INT(0);
    const char *f = STR(1), *p;
    char b[256];
    struct tm *tm = localtime(&when);
    for (p = f; *p; p++)
        if (*p == '%' && !(p[1] && strchr("YmdHMSyjaAbB%", *++p))) die("format_time: unsupported pattern", 0);
    if (!tm || !strftime(b, sizeof b, f, tm)) b[0] = 0;
    ret_str(out, b);
}
static void random_bytes(unsigned char *p, size_t n) {
#ifdef _WIN32
    if (BCryptGenRandom(0, p, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG)) die("no random source", 0);
#else
    FILE *f = fopen("/dev/urandom", "rb");
    if (!f || fread(p, 1, n, f) != n) die("no random source", 0);
    fclose(f);
#endif
}
FN(f_uuid4) {
    unsigned char r[16];
    char s[37], *p = s;
    int i;
    (void)argc; (void)v; (void)t;
    random_bytes(r, sizeof r);
    r[6] = (r[6] & 15) | 64;
    r[8] = (r[8] & 63) | 128;
    for (i = 0; i < 16; i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10) *p++ = '-';
        p += snprintf(p, 3, "%02x", r[i]);
    }
    ret_n(out, s, 36);
}

#define F(name, lo, hi) { #name, f_##name, lo, hi }
const CldEntry std_functions[] = {
    F(mod, 2, 2), F(div_floor, 2, 2), F(mod_pow, 3, 3), F(popcount, 1, 1), F(bit_length, 1, 1),
    F(to_base, 2, 2), F(from_base, 2, 2), F(parse_int, 1, 2),
    F(ord, 1, 1), F(char_at, 2, 2), F(rfind, 2, 2), F(trim_left, 1, 1), F(trim_right, 1, 1),
    F(center, 2, 3), F(zfill, 2, 2), F(title_case, 1, 1), F(swap_case, 1, 1),
    F(is_alpha, 1, 1), F(is_numeric, 1, 1), F(is_alnum, 1, 1), F(is_space, 1, 1),
    F(is_upper, 1, 1), F(is_lower, 1, 1), F(lines, 1, 1), F(words, 1, 1), F(chars, 1, 1),
    F(utf8_len, 1, 1), F(format, 1, 64), F(strip_prefix, 2, 2), F(strip_suffix, 2, 2),
    F(str_compare, 2, 2), F(escape_html, 1, 1), F(url_encode, 1, 1), F(url_decode, 1, 1),
    F(levenshtein, 2, 2), F(fnv1a, 1, 1), F(crc32, 1, 1), F(csv_parse, 1, 1), F(csv_line, 1, 1),
    F(sorted, 1, 1), F(reversed, 1, 1), F(first, 1, 1), F(last, 1, 1), F(take, 2, 2), F(drop, 2, 2),
    F(insert, 3, 3), F(clear_items, 1, 1), F(fill, 2, 2), F(concat_arrays, 2, 2), F(flatten, 1, 1),
    F(chunk, 2, 2), F(zip, 2, 2), F(rotate, 2, 2), F(product, 1, 1), F(median, 1, 1),
    F(union, 2, 2), F(intersect, 2, 2), F(difference, 2, 2), F(deep_equal, 2, 2), F(deep_copy, 1, 1),
    F(values, 1, 1), F(entries, 1, 1), F(from_entries, 1, 1), F(get, 3, 3), F(merge, 2, 2),
    F(invert, 1, 1), F(frequencies, 1, 1),
    F(args, 0, 0), F(eprint, 0, 64), F(cwd, 0, 0), F(chdir, 1, 1), F(rmdir, 1, 1), F(pid, 0, 0),
    F(set_env, 2, 2), F(platform, 0, 0), F(is_dir, 1, 1), F(file_size, 1, 1), F(copy_file, 2, 2),
    F(path_join, 2, 2), F(path_base, 1, 1), F(path_dir, 1, 1), F(path_ext, 1, 1),
    F(unix_time, 0, 0), F(format_time, 2, 2), F(uuid4, 0, 0),
    { 0, 0, 0, 0 }
};
