/* clouder_files.c - photos and other binary files for Clouder.
 * Script strings stop at the first zero byte, so binary data travels as Base64.
 * Paths are UTF-8 on every system.
 */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif
#include <stdio.h>
#include "clouder_files.h"

static FILE *open_file(const char *path, const char *mode) {
#ifdef _WIN32
    WCHAR p[1024], m[8];
    if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, p, 1024) ||
        !MultiByteToWideChar(CP_UTF8, 0, mode, -1, m, 8)) return 0;
    return _wfopen(p, m);
#else
    return fopen(path, mode);
#endif
}

unsigned char *cld_load_file(const char *path, size_t *n) {
    FILE *f = open_file(path, "rb");
    unsigned char *p = 0, *bigger;
    size_t len = 0, cap = 0, got;
    if (!f) return 0;
    do {
        if (len == cap) {
            cap = cap ? cap * 2 : 65536;
            bigger = realloc(p, cap);
            if (!bigger) goto failed;
            p = bigger;
        }
        got = fread(p + len, 1, cap - len, f);
        len += got;
        if (len > CLD_FILE_MAX) goto failed;
    } while (got);
    if (ferror(f)) goto failed;
    fclose(f);
    *n = len;
    return p;
failed:
    free(p);
    fclose(f);
    return 0;
}

int cld_save_file(const char *path, const void *p, size_t n) {
    FILE *f = open_file(path, "wb");
    int ok;
    if (!f) return 0;
    ok = fwrite(p, 1, n, f) == n;
    return !fclose(f) && ok;
}

const char *cld_file_mime(const unsigned char *p, size_t n) {
    if (n >= 3 && !memcmp(p, "\xFF\xD8\xFF", 3)) return "image/jpeg";
    if (n >= 8 && !memcmp(p, "\x89PNG\r\n\x1a\n", 8)) return "image/png";
    if (n >= 6 && (!memcmp(p, "GIF87a", 6) || !memcmp(p, "GIF89a", 6))) return "image/gif";
    if (n >= 12 && !memcmp(p, "RIFF", 4) && !memcmp(p + 8, "WEBP", 4)) return "image/webp";
    if (n >= 12 && !memcmp(p + 4, "ftyphei", 7)) return "image/heic";
    if (n >= 5 && !memcmp(p, "%PDF-", 5)) return "application/pdf";
    if (n >= 2 && !memcmp(p, "BM", 2)) return "image/bmp";
    return "application/octet-stream";
}

static const char abc[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

char *cld_b64_encode(const unsigned char *s, size_t n, const char *prefix) {
    size_t at = strlen(prefix), i;
    char *r = cld_alloc_atomic(at + (n + 2) / 3 * 4 + 1), *p = r + at;
    memcpy(r, prefix, at);
    for (i = 0; i < n; i += 3) {
        unsigned x = (unsigned)s[i] << 16 | (i + 1 < n ? (unsigned)s[i + 1] << 8 : 0) | (i + 2 < n ? s[i + 2] : 0);
        *p++ = abc[x >> 18];
        *p++ = abc[(x >> 12) & 63];
        *p++ = i + 1 < n ? abc[(x >> 6) & 63] : '=';
        *p++ = i + 2 < n ? abc[x & 63] : '=';
    }
    return r;
}

/* accepts plain and URL-safe Base64, line breaks and a "data:...;base64," start */
unsigned char *cld_b64_decode(const char *s, size_t *n) {
    unsigned char *r, *p;
    unsigned x = 0;
    int bits = 0;
    if (!strncmp(s, "data:", 5)) {
        s = strstr(s, ";base64,");
        if (!s) return 0;
        s += 8;
    }
    r = p = malloc(strlen(s) / 4 * 3 + 4);
    if (!r) return 0;
    for (; *s && *s != '='; s++) {
        const char *at;
        char c = *s == '-' ? '+' : *s == '_' ? '/' : *s;
        if (c == '\r' || c == '\n' || c == ' ') continue;
        at = strchr(abc, c);
        if (!at) { free(r); return 0; }
        x = (x << 6) | (unsigned)(at - abc);
        bits += 6;
        if (bits >= 8) { bits -= 8; *p++ = (unsigned char)(x >> bits); }
    }
    *n = (size_t)(p - r);
    return r;
}

static void encoded_file(Val *out, const char *path, int data_url) {
    size_t n;
    unsigned char *p = cld_load_file(path, &n);
    char prefix[64] = "";
    if (!p) { ret_str(out, ""); return; }
    if (data_url) snprintf(prefix, sizeof prefix, "data:%s;base64,", cld_file_mime(p, n));
    out->v = (i64)cld_b64_encode(p, n, prefix);
    out->t = V_STR;
    free(p);
}

FN(f_read_base64) { (void)argc; encoded_file(out, STR(0), 0); }
FN(f_data_url) { (void)argc; encoded_file(out, STR(0), 1); }

FN(f_write_base64) {
    const char *path = STR(0), *s = STR(1);
    size_t n;
    unsigned char *p = cld_b64_decode(s, &n);
    (void)argc;
    ret_int(out, p ? cld_save_file(path, p, n) : 0);
    free(p);
}
FN(f_file_size) {
    FILE *f = open_file(STR(0), "rb");
    i64 n = -1;
    (void)argc;
    if (f) {
        if (!fseek(f, 0, SEEK_END)) n = ftell(f);
        fclose(f);
    }
    ret_int(out, n);
}
FN(f_file_type) {
    FILE *f = open_file(STR(0), "rb");
    unsigned char head[16];
    size_t n;
    (void)argc;
    if (!f) { ret_str(out, ""); return; }
    n = fread(head, 1, sizeof head, f);
    fclose(f);
    ret_str(out, cld_file_mime(head, n));
}
FN(f_copy_file) {
    const char *from = STR(0), *to = STR(1);
    size_t n;
    unsigned char *p = cld_load_file(from, &n);
    (void)argc;
    ret_int(out, p ? cld_save_file(to, p, n) : 0);
    free(p);
}

const CldEntry files_functions[] = {
    { "read_base64", f_read_base64, 1, 1 },
    { "write_base64", f_write_base64, 2, 2 },
    { "data_url", f_data_url, 1, 1 },
    { "file_size", f_file_size, 1, 1 },
    { "file_type", f_file_type, 1, 1 },
    { "copy_file", f_copy_file, 2, 2 },
    { 0, 0, 0, 0 }
};
