/* clouder_unix.c - what Windows gives for free: HTTP(S) through libcurl (loaded
 * when first used, no headers needed to compile) and clear errors for windows.
 */
#include <dlfcn.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <time.h>
#include "clouder_ext.h"
#include "clouder_http.h"

/* ---------------------------------------------------------- libcurl */

static struct {
    int (*global_init)(long);
    void *(*init)(void);
    int (*setopt)(void *, int, ...);
    int (*perform)(void *);
    int (*getinfo)(void *, int, ...);
    void (*cleanup)(void *);
    const char *(*strerror)(int);
    void *(*append)(void *, const char *);
    void (*free_list)(void *);
    void *(*share_init)(void);
    int (*share_setopt)(void *, int, ...);
    int ready;
} curl;
static void *share;                 /* cookies of all requests */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static void lock_share(void *h, int data, int access, void *u) { (void)h; (void)data; (void)access; (void)u; pthread_mutex_lock(&lock); }
static void unlock_share(void *h, int data, void *u) { (void)h; (void)data; (void)u; pthread_mutex_unlock(&lock); }

/* called on the main thread before a request thread starts */
void http_unix_start(void) {
    static const char *names[] = { "libcurl.so.4", "libcurl.so", "libcurl-gnutls.so.4",
        "/usr/local/lib/libcurl.so.4", "/usr/local/lib/libcurl.so",    /* FreeBSD, OpenBSD */
        "/usr/pkg/lib/libcurl.so", 0 };                                /* NetBSD */
    static int tried;
    void *lib = 0;
    int i;
    if (tried) return;
    tried = 1;
    for (i = 0; names[i] && !lib; i++) lib = dlopen(names[i], RTLD_NOW);
    if (!lib) return;
#define GET(field, name) if (!(*(void **)&curl.field = dlsym(lib, name))) return
    GET(global_init, "curl_global_init");
    GET(init, "curl_easy_init");
    GET(setopt, "curl_easy_setopt");
    GET(perform, "curl_easy_perform");
    GET(getinfo, "curl_easy_getinfo");
    GET(cleanup, "curl_easy_cleanup");
    GET(strerror, "curl_easy_strerror");
    GET(append, "curl_slist_append");
    GET(free_list, "curl_slist_free_all");
    GET(share_init, "curl_share_init");
    GET(share_setopt, "curl_share_setopt");
#undef GET
    if (curl.global_init(3)) return;
    share = curl.share_init();
    if (share) {
        curl.share_setopt(share, 3, lock_share);
        curl.share_setopt(share, 4, unlock_share);
        curl.share_setopt(share, 1, 2);             /* share cookies */
    }
    curl.ready = 1;
}

static int grow(char **to, size_t *len, const char *p, size_t n) {
    char *bigger;
    if (*len + n > HTTP_MAX_REPLY) return 0;
    bigger = realloc(*to, *len + n + 1);
    if (!bigger) return 0;
    memcpy(bigger + *len, p, n);
    *len += n;
    bigger[*len] = 0;
    *to = bigger;
    return 1;
}
typedef struct { HttpJob *j; size_t head_len; } Sink;
static size_t on_body(char *p, size_t a, size_t b, void *u) {
    Sink *s = u;
    return grow(&s->j->reply, &s->j->reply_len, p, a * b) ? a * b : 0;
}
static size_t on_header(char *p, size_t a, size_t b, void *u) {
    Sink *s = u;
    if (a * b >= 5 && !memcmp(p, "HTTP/", 5)) s->head_len = 0;   /* redirect: keep the last */
    return grow(&s->j->reply_headers, &s->head_len, p, a * b) ? a * b : 0;
}

void http_unix_transfer(HttpJob *j) {
    void *h, *list = 0;
    char *line, *save = 0, *headers;
    Sink sink = { j, 0 };
    long status = 0;
    int code;
    if (!curl.ready) {
        snprintf(j->error, sizeof j->error, "libcurl is not installed");
        return;
    }
    h = curl.init();
    if (!h) { snprintf(j->error, sizeof j->error, "cannot start libcurl"); return; }
    headers = strdup(j->headers ? j->headers : "");
    for (line = headers ? strtok_r(headers, "\r\n", &save) : 0; line; line = strtok_r(0, "\r\n", &save))
        list = curl.append(list, line);
    curl.setopt(h, 10002, j->url);
    curl.setopt(h, 181, 3L);                        /* only http and https */
    curl.setopt(h, 182, 3L);
    curl.setopt(h, 99, 1L);                         /* no signals: threads */
    curl.setopt(h, 52, 1L);                         /* follow redirects */
    curl.setopt(h, 68, 10L);
    curl.setopt(h, 10018, "Clouder");
    curl.setopt(h, 156, (long)j->timeout);          /* connect */
    curl.setopt(h, 19, 1L);                         /* stop when nothing moves */
    curl.setopt(h, 20, (long)((j->timeout + 999) / 1000));
    if (share) curl.setopt(h, 10100, share);
    curl.setopt(h, 10031, "");                      /* enable cookies */
    if (list) curl.setopt(h, 10023, list);
    if (j->body_len) {
        curl.setopt(h, 30120, (long long)j->body_len);
        curl.setopt(h, 10015, j->body);
    }
    if (!strcmp(j->method, "HEAD")) curl.setopt(h, 44, 1L);
    else if (strcmp(j->method, j->body_len ? "POST" : "GET")) curl.setopt(h, 10036, j->method);
    curl.setopt(h, 20011, on_body);
    curl.setopt(h, 10001, &sink);
    curl.setopt(h, 20079, on_header);
    curl.setopt(h, 10029, &sink);
    code = curl.perform(h);
    if (code) snprintf(j->error, sizeof j->error, "request failed: %s", curl.strerror(code));
    else { curl.getinfo(h, 0x200002, &status); j->status = (int)status; }
    curl.cleanup(h);
    curl.free_list(list);
    free(headers);
}

/* ---------------------------------------------------------- short HTTP forms */

static void simple(Val *out, const char *method, const char *url, const char *body, const char *type) {
    HttpJob j;
    char headers[256];
    if (strncmp(url, "http://", 7) && strncmp(url, "https://", 8)) { ret_str(out, ""); return; }
    memset(&j, 0, sizeof j);
    snprintf(headers, sizeof headers, type && !strpbrk(type, "\r\n") ? "Content-Type: %s\r\n" : "",
             type ? type : "");
    j.method = (char *)method;
    j.url = (char *)url;
    j.headers = headers;
    j.body = (char *)body;
    j.body_len = body ? strlen(body) : 0;
    j.timeout = 15000;
    http_unix_start();
    http_unix_transfer(&j);
    ret_str(out, j.status >= 200 && j.status < 300 && j.reply ? j.reply : "");
    free(j.reply);
    free(j.reply_headers);
}
FN(f_http_get) { (void)argc; simple(out, "GET", STR(0), 0, 0); }
FN(f_http_post) { simple(out, "POST", STR(0), STR(1), argc > 2 ? STR(2) : "application/json"); }
FN(f_rgb) { (void)argc; ret_int(out, ((INT(0) & 255) << 16) | ((INT(1) & 255) << 8) | (INT(2) & 255)); }

/* ---------------------------------------------------------- windows */

FN(f_nogui) {
    (void)argc; (void)v; (void)t; (void)out;
    die("windows and graphics (ui_, draw_, gfx_, kit) work only on Windows", 0);
}

const CldEntry ui_functions[] = {
    { "http_get", f_http_get, 1, 1 },
    { "http_post", f_http_post, 2, 3 },
    { "rgb", f_rgb, 3, 3 },
#include "gui_names.inc"
    { 0, 0, 0, 0 }
};
const CldEntry gfx_functions[] = { { 0, 0, 0, 0 } };

void ui_pump(void) {}
void ui_idle(int ms) {
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    if (ms > 0) nanosleep(&ts, 0);
}
