/* clouder_crypto.c - SHA-256, HMAC, PBKDF2 and ChaCha20-Poly1305 encryption.
 * No external libraries. Same data format on every system.
 * Encrypted data: "CLD1" | salt 16 | nonce 12 | ciphertext | tag 16
 */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")
#endif
#include <stdint.h>
#include <stdio.h>
#include "clouder_ext.h"
#include "clouder_files.h"

#define ROUNDS 600000
#define HEAD 32                     /* magic + salt + nonce */

static void random_bytes(uint8_t *p, size_t n) {
#ifdef _WIN32
    if (BCryptGenRandom(0, p, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG)) die("crypto: no random source", 0);
#else
    FILE *f = fopen("/dev/urandom", "rb");
    if (!f || fread(p, 1, n, f) != n) die("crypto: no random source", 0);
    fclose(f);
#endif
}

/* ---------------------------------------------------------- SHA-256 */

typedef struct { uint32_t h[8]; uint64_t len; uint8_t buf[64]; } Sha;

#define ROR(x, n) ((x) >> (n) | (x) << (32 - (n)))
#define ROL(x, n) ((x) << (n) | (x) >> (32 - (n)))

static void sha_block(uint32_t *h, const uint8_t *p) {
    static const uint32_t K[64] = {
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2 };
    uint32_t w[64], a[8];
    int i;
    for (i = 0; i < 16; i++)
        w[i] = (uint32_t)p[4*i] << 24 | (uint32_t)p[4*i+1] << 16 | (uint32_t)p[4*i+2] << 8 | p[4*i+3];
    for (; i < 64; i++)
        w[i] = w[i-16] + (ROR(w[i-15], 7) ^ ROR(w[i-15], 18) ^ (w[i-15] >> 3))
             + w[i-7] + (ROR(w[i-2], 17) ^ ROR(w[i-2], 19) ^ (w[i-2] >> 10));
    memcpy(a, h, sizeof a);
    for (i = 0; i < 64; i++) {
        uint32_t t1 = a[7] + (ROR(a[4], 6) ^ ROR(a[4], 11) ^ ROR(a[4], 25))
                    + ((a[4] & a[5]) ^ (~a[4] & a[6])) + K[i] + w[i];
        uint32_t t2 = (ROR(a[0], 2) ^ ROR(a[0], 13) ^ ROR(a[0], 22))
                    + ((a[0] & a[1]) ^ (a[0] & a[2]) ^ (a[1] & a[2]));
        memmove(a + 1, a, 7 * sizeof *a);
        a[4] += t1;
        a[0] = t1 + t2;
    }
    for (i = 0; i < 8; i++) h[i] += a[i];
}

static void sha_start(Sha *s) {
    static const uint32_t init[8] = { 0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,
                                      0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19 };
    memcpy(s->h, init, sizeof init);
    s->len = 0;
}
static void sha_add(Sha *s, const void *data, size_t n) {
    const uint8_t *p = data;
    while (n--) {
        s->buf[s->len++ % 64] = *p++;
        if (!(s->len % 64)) sha_block(s->h, s->buf);
    }
}
static void sha_end(Sha *s, uint8_t out[32]) {
    uint64_t bits = s->len * 8;
    uint8_t c = 0x80, len[8];
    int i;
    sha_add(s, &c, 1);
    for (c = 0; s->len % 64 != 56; ) sha_add(s, &c, 1);
    for (i = 0; i < 8; i++) len[i] = (uint8_t)(bits >> (56 - 8 * i));
    sha_add(s, len, 8);
    for (i = 0; i < 32; i++) out[i] = (uint8_t)(s->h[i / 4] >> (24 - 8 * (i % 4)));
}

/* inner and outer states of HMAC, so PBKDF2 does not repeat the key setup */
static void hmac_key(const uint8_t *key, size_t n, Sha *in, Sha *outer) {
    uint8_t k[64] = { 0 }, pad[64];
    int i;
    if (n > 64) { Sha s; sha_start(&s); sha_add(&s, key, n); sha_end(&s, k); }
    else memcpy(k, key, n);
    for (i = 0; i < 64; i++) pad[i] = k[i] ^ 0x36;
    sha_start(in); sha_add(in, pad, 64);
    for (i = 0; i < 64; i++) pad[i] = k[i] ^ 0x5c;
    sha_start(outer); sha_add(outer, pad, 64);
}
static void hmac_finish(Sha in, Sha outer, const void *m, size_t n, uint8_t out[32]) {
    sha_add(&in, m, n);
    sha_end(&in, out);
    sha_add(&outer, out, 32);
    sha_end(&outer, out);
}

/* PBKDF2-HMAC-SHA256, one 32 byte block; salt is 16 bytes */
static void derive(const char *password, const uint8_t salt[16], int rounds, uint8_t key[32]) {
    Sha in, outer;
    uint8_t first[20] = { 0 }, u[32];
    int i, j;
    memcpy(first, salt, 16);
    first[19] = 1;
    hmac_key((const uint8_t *)password, strlen(password), &in, &outer);
    hmac_finish(in, outer, first, 20, u);
    memcpy(key, u, 32);
    for (i = 1; i < rounds; i++) {
        hmac_finish(in, outer, u, 32, u);
        for (j = 0; j < 32; j++) key[j] ^= u[j];
    }
}

/* ---------------------------------------------------------- ChaCha20-Poly1305 (RFC 8439) */

static uint32_t le32(const uint8_t *p) {
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

#define QR(a, b, c, d) a += b, d = ROL(d ^ a, 16), c += d, b = ROL(b ^ c, 12), \
                       a += b, d = ROL(d ^ a, 8),  c += d, b = ROL(b ^ c, 7)

static void chacha_block(const uint8_t key[32], uint32_t counter, const uint8_t nonce[12], uint8_t out[64]) {
    uint32_t s[16] = { 0x61707865, 0x3320646e, 0x79622d32, 0x6b206574 }, x[16];
    int i;
    for (i = 0; i < 8; i++) s[4 + i] = le32(key + 4 * i);
    s[12] = counter;
    for (i = 0; i < 3; i++) s[13 + i] = le32(nonce + 4 * i);
    memcpy(x, s, sizeof s);
    for (i = 0; i < 10; i++) {
        QR(x[0], x[4], x[8], x[12]);  QR(x[1], x[5], x[9], x[13]);
        QR(x[2], x[6], x[10], x[14]); QR(x[3], x[7], x[11], x[15]);
        QR(x[0], x[5], x[10], x[15]); QR(x[1], x[6], x[11], x[12]);
        QR(x[2], x[7], x[8], x[13]);  QR(x[3], x[4], x[9], x[14]);
    }
    for (i = 0; i < 64; i++) out[i] = (uint8_t)((x[i / 4] + s[i / 4]) >> (8 * (i % 4)));
}

static void chacha_xor(const uint8_t key[32], const uint8_t nonce[12], uint8_t *p, size_t n) {
    uint8_t block[64];
    size_t i;
    for (i = 0; i < n; i++) {
        if (!(i % 64)) chacha_block(key, (uint32_t)(i / 64 + 1), nonce, block);
        p[i] ^= block[i % 64];
    }
}

typedef struct { uint32_t r[5], h[5]; } Poly;

/* one 16 byte block (shorter input is zero padded, as the AEAD requires) */
static void poly_block(Poly *p, const uint8_t *m, size_t n) {
    uint8_t b[16] = { 0 };
    uint32_t *h = p->h, *r = p->r;
    uint64_t d[5], c = 0;
    int i, j;
    memcpy(b, m, n);
    h[0] += le32(b) & 0x3ffffff;
    h[1] += (le32(b + 3) >> 2) & 0x3ffffff;
    h[2] += (le32(b + 6) >> 4) & 0x3ffffff;
    h[3] += (le32(b + 9) >> 6) & 0x3ffffff;
    h[4] += (le32(b + 12) >> 8) | (1u << 24);
    for (i = 0; i < 5; i++) {
        d[i] = 0;
        for (j = 0; j < 5; j++)
            d[i] += (uint64_t)h[j] * (j <= i ? r[i - j] : 5 * r[5 + i - j]);
    }
    for (i = 0; i < 5; i++) { d[i] += c; h[i] = d[i] & 0x3ffffff; c = d[i] >> 26; }
    c = h[0] + c * 5;
    h[0] = c & 0x3ffffff;
    h[1] += (uint32_t)(c >> 26);
}

static void aead_tag(const uint8_t key[32], const uint8_t nonce[12], const uint8_t *aad, size_t an,
                     const uint8_t *data, size_t n, uint8_t tag[16]) {
    uint8_t k[64], lengths[16];
    Poly p = { { 0 }, { 0 } };
    uint32_t g[5], mask, c;
    uint64_t f = 0;
    size_t i;
    int j;
    chacha_block(key, 0, nonce, k);
    p.r[0] = le32(k) & 0x3ffffff;
    p.r[1] = (le32(k + 3) >> 2) & 0x3ffff03;
    p.r[2] = (le32(k + 6) >> 4) & 0x3ffc0ff;
    p.r[3] = (le32(k + 9) >> 6) & 0x3f03fff;
    p.r[4] = (le32(k + 12) >> 8) & 0x00fffff;
    for (i = 0; i < an; i += 16) poly_block(&p, aad + i, an - i < 16 ? an - i : 16);
    for (i = 0; i < n; i += 16) poly_block(&p, data + i, n - i < 16 ? n - i : 16);
    for (j = 0; j < 8; j++) {
        lengths[j] = (uint8_t)((uint64_t)an >> (8 * j));
        lengths[8 + j] = (uint8_t)((uint64_t)n >> (8 * j));
    }
    poly_block(&p, lengths, 16);
    /* full carry, then reduce modulo 2^130 - 5 */
    for (c = 0, j = 1; j < 5; j++) { p.h[j] += c; c = p.h[j] >> 26; p.h[j] &= 0x3ffffff; }
    p.h[0] += c * 5; c = p.h[0] >> 26; p.h[0] &= 0x3ffffff; p.h[1] += c;
    for (c = 5, j = 0; j < 5; j++) { g[j] = p.h[j] + c; c = g[j] >> 26; g[j] &= 0x3ffffff; }
    mask = 0u - c;                   /* c == 1: h >= p */
    for (j = 0; j < 5; j++) p.h[j] = (p.h[j] & ~mask) | (g[j] & mask);
    g[0] = p.h[0] | p.h[1] << 26;
    g[1] = p.h[1] >> 6 | p.h[2] << 20;
    g[2] = p.h[2] >> 12 | p.h[3] << 14;
    g[3] = p.h[3] >> 18 | p.h[4] << 8;
    for (j = 0; j < 4; j++) {
        f += (uint64_t)g[j] + le32(k + 16 + 4 * j);
        for (i = 0; i < 4; i++) tag[4 * j + i] = (uint8_t)(f >> (8 * i));
        f >>= 32;
    }
}

static int same(const uint8_t *a, const uint8_t *b, size_t n) {
    unsigned d = 0;
    while (n--) d |= *a++ ^ *b++;
    return !d;
}

/* malloc'ed: HEAD + n + 16 bytes */
static uint8_t *seal(const void *plain, size_t n, const char *password) {
    uint8_t *out = malloc(HEAD + n + 16), key[32];
    if (!out) die("out of memory", 0);
    memcpy(out, "CLD1", 4);
    random_bytes(out + 4, 28);
    derive(password, out + 4, ROUNDS, key);
    memcpy(out + HEAD, plain, n);
    chacha_xor(key, out + 20, out + HEAD, n);
    aead_tag(key, out + 20, out, HEAD, out + HEAD, n, out + HEAD + n);
    return out;
}

/* decrypts in place; returns the plain text length or -1 */
static long long unseal(uint8_t *data, size_t total, const char *password) {
    uint8_t key[32], tag[16];
    size_t n;
    if (total < HEAD + 16 || memcmp(data, "CLD1", 4)) return -1;
    n = total - HEAD - 16;
    derive(password, data + 4, ROUNDS, key);
    aead_tag(key, data + 20, data, HEAD, data + HEAD, n, tag);
    if (!same(tag, data + HEAD + n, 16)) return -1;
    chacha_xor(key, data + 20, data + HEAD, n);
    return (long long)n;
}

/* ---------------------------------------------------------- script functions */

static void ret_hex(Val *out, const uint8_t *p, size_t n) {
    char *r = cld_alloc_atomic(n * 2 + 1);
    size_t i;
    for (i = 0; i < n; i++) snprintf(r + 2 * i, 3, "%02x", p[i]);
    out->v = (i64)r;
    out->t = V_STR;
}

FN(f_sha256) {
    const char *s = STR(0);
    uint8_t d[32];
    Sha h;
    (void)argc;
    sha_start(&h); sha_add(&h, s, strlen(s)); sha_end(&h, d);
    ret_hex(out, d, 32);
}
FN(f_sha256_file) {
    size_t n;
    unsigned char *p = cld_load_file(STR(0), &n);
    uint8_t d[32];
    Sha h;
    (void)argc;
    if (!p) { ret_str(out, ""); return; }
    sha_start(&h); sha_add(&h, p, n); sha_end(&h, d);
    free(p);
    ret_hex(out, d, 32);
}
FN(f_hmac) {
    const char *key = STR(0), *m = STR(1);
    uint8_t d[32];
    Sha in, outer;
    (void)argc;
    hmac_key((const uint8_t *)key, strlen(key), &in, &outer);
    hmac_finish(in, outer, m, strlen(m), d);
    ret_hex(out, d, 32);
}
FN(f_random_hex) {
    i64 n = INT(0);
    uint8_t p[256];
    (void)argc;
    if (n < 1 || n > 256) die("random_hex: 1..256 bytes", 0);
    random_bytes(p, (size_t)n);
    ret_hex(out, p, (size_t)n);
}

FN(f_password_hash) {
    const char *password = STR(0);
    uint8_t salt[16], key[32];
    char r[128];
    int i, at;
    (void)argc;
    random_bytes(salt, 16);
    derive(password, salt, ROUNDS, key);
    at = snprintf(r, sizeof r, "pbkdf2$%d$", ROUNDS);
    for (i = 0; i < 16; i++) at += snprintf(r + at, sizeof r - at, "%02x", salt[i]);
    r[at++] = '$';
    for (i = 0; i < 32; i++) at += snprintf(r + at, sizeof r - at, "%02x", key[i]);
    ret_str(out, r);
}
static int unhex(const char *s, uint8_t *p, int n) {
    int i;
    for (i = 0; i < n * 2; i++) {
        char c = s[i];
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (d < 0) return 0;
        p[i / 2] = (uint8_t)(i % 2 ? p[i / 2] | d : d << 4);
    }
    return 1;
}
FN(f_password_check) {
    const char *password = STR(0), *stored = STR(1);
    uint8_t salt[16], want[32], key[32];
    char *end;
    long rounds;
    (void)argc;
    ret_int(out, 0);
    if (strncmp(stored, "pbkdf2$", 7)) return;
    rounds = strtol(stored + 7, &end, 10);
    if (rounds < 1 || rounds > 5000000 || *end != '$' || strlen(end) != 98 || end[33] != '$') return;
    if (!unhex(end + 1, salt, 16) || !unhex(end + 34, want, 32)) return;
    derive(password, salt, (int)rounds, key);
    ret_int(out, same(key, want, 32));
}

/* encrypt(text, password) -> Base64 */
FN(f_encrypt) {
    const char *s = STR(0), *password = STR(1);
    size_t n = strlen(s);
    uint8_t *data;
    (void)argc;
    if (!*password) die("encrypt: empty password", 0);
    data = seal(s, n, password);
    out->v = (i64)cld_b64_encode(data, HEAD + n + 16, "");
    out->t = V_STR;
    free(data);
}
/* decrypt(data, password) -> text, or 0 (wrong password or damaged data) */
FN(f_decrypt) {
    const char *s = STR(0), *password = STR(1);
    size_t total;
    uint8_t *data = cld_b64_decode(s, &total);
    long long n;
    (void)argc;
    ret_int(out, 0);
    if (!data) return;
    n = unseal(data, total, password);
    if (n >= 0 && !memchr(data + HEAD, 0, (size_t)n)) {
        out->v = (i64)cld_dup((char *)data + HEAD, (size_t)n);
        out->t = V_STR;
    }
    free(data);
}
FN(f_encrypt_file) {
    const char *from = STR(0), *to = STR(1), *password = STR(2);
    size_t n;
    unsigned char *plain = cld_load_file(from, &n);
    uint8_t *data;
    (void)argc;
    if (!*password) die("encrypt_file: empty password", 0);
    if (!plain) { ret_int(out, 0); return; }
    data = seal(plain, n, password);
    ret_int(out, cld_save_file(to, data, HEAD + n + 16));
    free(plain);
    free(data);
}
FN(f_decrypt_file) {
    const char *from = STR(0), *to = STR(1), *password = STR(2);
    size_t total;
    unsigned char *data = cld_load_file(from, &total);
    long long n;
    (void)argc;
    ret_int(out, 0);
    if (!data) return;
    n = unseal(data, total, password);          /* nothing is written if it fails */
    if (n >= 0) ret_int(out, cld_save_file(to, data + HEAD, (size_t)n));
    free(data);
}

const CldEntry crypto_functions[] = {
    { "sha256", f_sha256, 1, 1 },
    { "sha256_file", f_sha256_file, 1, 1 },
    { "hmac_sha256", f_hmac, 2, 2 },
    { "random_hex", f_random_hex, 1, 1 },
    { "password_hash", f_password_hash, 1, 1 },
    { "password_check", f_password_check, 2, 2 },
    { "encrypt", f_encrypt, 2, 2 },
    { "decrypt", f_decrypt, 2, 2 },
    { "encrypt_file", f_encrypt_file, 3, 3 },
    { "decrypt_file", f_decrypt_file, 3, 3 },
    { 0, 0, 0, 0 }
};
