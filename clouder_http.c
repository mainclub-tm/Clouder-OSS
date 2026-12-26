/* clouder_http.c - HTTP and HTTPS client for Clouder: any method, headers,
 * JSON, cookies, blocking and background requests.
 * Worker threads use only the C heap: the collected heap is not thread safe.
 */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>
#pragma comment(lib, "winhttp.lib")
#else
#include <pthread.h>
#endif
#include <stdio.h>
#include "clouder_ext.h"
#include "clouder_http.h"
#include "clouder_files.h"

#define MAX_JOBS 64
static HttpJob *jobs[MAX_JOBS];
static i64 next_id = 1;

static char *heap_copy(const char *s, size_t n) {
    char *p = malloc(n + 1);
    if (!p) die("out of memory", 0);
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}

/* ---------------------------------------------------------- transport */
#ifdef _WIN32
static HINTERNET session;           /* one for all requests: keeps cookies */

static WCHAR *wide_heap(const char *s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, 0, 0);
    WCHAR *w = malloc((size_t)(n > 0 ? n : 1) * sizeof(WCHAR));
    if (!w) return 0;
    w[0] = 0;
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
    return w;
}

static void transport_start(void) {
    if (!session)
        session = WinHttpOpen(L"Clouder", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, 0, 0, 0);
}

static void transfer(HttpJob *j) {
    WCHAR *url = wide_heap(j->url), *method = wide_heap(j->method);
    WCHAR *headers = wide_heap(j->headers), *path = 0, host[256];
    URL_COMPONENTS u = { 0 };
    HINTERNET connect = 0, req = 0;
    DWORD status = 0, size = sizeof status, bytes = 0;
    int ms = j->timeout, complete = 0;

    u.dwStructSize = sizeof u;
    u.lpszHostName = host; u.dwHostNameLength = 256;
    u.dwUrlPathLength = (DWORD)-1;          /* point into url */
    u.dwExtraInfoLength = (DWORD)-1;
    if (!session || !url || !method || !headers || !WinHttpCrackUrl(url, 0, 0, &u)) goto done;
    path = u.lpszUrlPath && *u.lpszUrlPath ? u.lpszUrlPath : L"/";   /* includes ?query */
    connect = WinHttpConnect(session, host, u.nPort, 0);
    if (!connect) goto done;
    req = WinHttpOpenRequest(connect, method, path, 0, 0, 0,
                             u.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    if (!req) goto done;
    WinHttpSetTimeouts(req, ms, ms, ms, ms);
    if (!WinHttpSendRequest(req, *headers ? headers : 0, *headers ? (DWORD)-1 : 0,
                            j->body_len ? j->body : 0, (DWORD)j->body_len, (DWORD)j->body_len, 0)) goto done;
    if (!WinHttpReceiveResponse(req, 0)) goto done;
    if (!WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, 0,
                             &status, &size, 0)) goto done;

    WinHttpQueryHeaders(req, WINHTTP_QUERY_RAW_HEADERS_CRLF, 0, 0, &bytes, 0);
    if (bytes) {
        WCHAR *raw = malloc(bytes);
        if (raw && WinHttpQueryHeaders(req, WINHTTP_QUERY_RAW_HEADERS_CRLF, 0, raw, &bytes, 0)) {
            int n = WideCharToMultiByte(CP_UTF8, 0, raw, -1, 0, 0, 0, 0);
            j->reply_headers = malloc((size_t)n + 1);
            if (j->reply_headers) WideCharToMultiByte(CP_UTF8, 0, raw, -1, j->reply_headers, n, 0, 0);
        }
        free(raw);
    }

    for (;;) {
        DWORD have = 0, got = 0;
        char *bigger;
        if (!WinHttpQueryDataAvailable(req, &have)) goto done;
        if (!have) break;
        if (j->reply_len + have > HTTP_MAX_REPLY) goto done;
        bigger = realloc(j->reply, j->reply_len + have + 1);
        if (!bigger) goto done;
        j->reply = bigger;
        if (!WinHttpReadData(req, j->reply + j->reply_len, have, &got)) goto done;
        if (!got) break;
        j->reply_len += got;
        j->reply[j->reply_len] = 0;
    }
    j->status = (int)status;
    complete = 1;
done:
    if (!complete)
        snprintf(j->error, sizeof j->error, "request failed (Windows error %lu)", GetLastError());
    if (req) WinHttpCloseHandle(req);
    if (connect) WinHttpCloseHandle(connect);
    free(url); free(method); free(headers);
}

static DWORD WINAPI worker(LPVOID p) {
    HttpJob *j = p;
    transfer(j);
    InterlockedExchange(&j->done, 1);
    return 0;
}
static int run(HttpJob *j) {
    HANDLE h = CreateThread(0, 0, worker, j, 0, 0);
    if (!h) return 0;
    CloseHandle(h);
    return 1;
}
#define IS_DONE(j) (InterlockedCompareExchange(&(j)->done, 0, 0) != 0)
#else
static void transport_start(void) { http_unix_start(); }
static void *worker(void *p) {
    HttpJob *j = p;
    http_unix_transfer(j);
    __atomic_store_n(&j->done, 1, __ATOMIC_SEQ_CST);
    return 0;
}
static int run(HttpJob *j) {
    pthread_t th;
    if (pthread_create(&th, 0, worker, j)) return 0;
    pthread_detach(th);
    return 1;
}
#define IS_DONE(j) (__atomic_load_n(&(j)->done, __ATOMIC_SEQ_CST) != 0)
#endif

/* ---------------------------------------------------------- jobs */

static void job_free(int i) {
    HttpJob *j = jobs[i];
    free(j->method); free(j->url); free(j->headers); free(j->body);
    free(j->reply); free(j->reply_headers); free(j);
    jobs[i] = 0;
}

static int job_index(i64 id) {
    int i;
    for (i = 0; i < MAX_JOBS; i++)
        if (jobs[i] && jobs[i]->id == id && !jobs[i]->cancelled) return i;
    die("http: unknown or already finished request id", 0);
    return -1;
}

static int has_newline(const char *s) { return strchr(s, '\r') || strchr(s, '\n'); }

static i64 submit(const char *method, const char *url, Map *m, char *body, size_t body_len,
                  const char *content_type, i64 timeout);

/* (method, url, [body], [headers], [timeout_ms]) starting at argument "first" */
static i64 start(int first, const char *method, i64 argc, const i64 *v, const i64 *t) {
    char *body = 0;
    const char *url;
    int auto_json = 0;
    i64 timeout = 15000;
    Map *m = 0;

    url = STR(first);
    if (!*method || strlen(method) > 16 || has_newline(method) || strchr(method, ' '))
        die("http: bad method", 0);

    /* body: text is sent as is, a map or a list becomes JSON, 0 means none */
    if (argc > first + 1) {
        i64 type = t[first + 1];
        if (type == V_STR) body = heap_copy((const char *)v[first + 1], strlen((const char *)v[first + 1]));
        else if (type == V_MAP || type == V_ARR) { body = cld_json_text(v[first + 1], type); auto_json = 1; }
        else if (v[first + 1] != 0) die("http: the body must be text, a map, a list or 0", 0);
    }
    if (argc > first + 2) {
        if (t[first + 2] == V_MAP) m = (Map *)v[first + 2];
        else if (t[first + 2] != V_INT || v[first + 2] != 0) die("http: headers must be a map or 0", 0);
    }
    if (argc > first + 3) timeout = INT(first + 3);
    return submit(method, url, m, body, body ? strlen(body) : 0,
                  auto_json ? "application/json" : "text/plain; charset=utf-8", timeout);
}

/* body is malloc'ed (or 0) and belongs to the job; it may hold binary data */
static i64 submit(const char *method, const char *url, Map *m, char *body, size_t body_len,
                  const char *content_type, i64 timeout) {
    HttpJob *j;
    char *headers;
    size_t len = 0, cap = 1;
    int i, slot = -1, has_type = 0;
    i64 k;

    if (strncmp(url, "http://", 7) && strncmp(url, "https://", 8))
        die("http: the address must start with http:// or https://", 0);
    if (timeout < 100) timeout = 100;
    if (timeout > 600000) timeout = 600000;

    for (k = 0; m && k < m->keys->n; k++) {
        const char *name = (const char *)m->keys->items[k].v;
        if (m->vals->items[k].t != V_STR) die("http: header values must be text:", name);
        if (has_newline(name) || has_newline((const char *)m->vals->items[k].v))
            die("http: line breaks are not allowed in headers:", name);
        cap += strlen(name) + strlen((const char *)m->vals->items[k].v) + 4;
    }
    cap += strlen(content_type) + 64;
    headers = malloc(cap);
    if (!headers) die("out of memory", 0);
    headers[0] = 0;
    for (k = 0; m && k < m->keys->n; k++) {
        const char *name = (const char *)m->keys->items[k].v;
        const char *c = "content-type";
        const char *p = name;
        while (*c && (*p | 32) == *c) p++, c++;
        if (!*c && !*p) has_type = 1;
        len += (size_t)snprintf(headers + len, cap - len, "%s: %s\r\n",
                                name, (const char *)m->vals->items[k].v);
    }
    if (body && !has_type)
        len += (size_t)snprintf(headers + len, cap - len, "Content-Type: %s\r\n", content_type);

    for (i = 0; i < MAX_JOBS; i++) {
        if (jobs[i] && jobs[i]->cancelled && IS_DONE(jobs[i])) job_free(i);
        if (!jobs[i] && slot < 0) slot = i;
    }
    if (slot < 0) die("http: too many unfinished requests, read them with http_poll", 0);

    j = calloc(1, sizeof *j);
    if (!j) die("out of memory", 0);
    j->id = next_id++;
    j->method = heap_copy(method, strlen(method));
    for (i = 0; j->method[i]; i++)
        if (j->method[i] >= 'a' && j->method[i] <= 'z') j->method[i] -= 32;
    j->url = heap_copy(url, strlen(url));
    j->headers = headers;
    j->body = body;
    j->body_len = body_len;
    j->timeout = (int)timeout;
    transport_start();
    jobs[slot] = j;
    if (!run(j)) { snprintf(j->error, sizeof j->error, "cannot start a thread"); j->done = 1; }
    return j->id;
}

/* "Name: value" lines -> map with lower case names */
static Map *header_map(const char *raw) {
    Map *m = cld_map();
    while (raw && *raw) {
        const char *end = strchr(raw, '\n'), *colon;
        size_t line = end ? (size_t)(end - raw) : strlen(raw);
        if (line && raw[line - 1] == '\r') line--;
        colon = memchr(raw, ':', line);
        if (colon && colon > raw) {
            size_t n = (size_t)(colon - raw), i;
            const char *value = colon + 1;
            char *key = cld_dup(raw, n);
            for (i = 0; i < n; i++) if (key[i] >= 'A' && key[i] <= 'Z') key[i] += 32;
            while (value < raw + line && *value == ' ') value++;
            cld_set(m, key, (i64)cld_dup(value, (size_t)(raw + line - value)), V_STR);
        }
        raw = end ? end + 1 : 0;
    }
    return m;
}

/* finished job -> {"ok","status","body","json","headers","error"} */
static void result(Val *out, int i) {
    HttpJob *j = jobs[i];
    Map *m = cld_map();
    const char *body = j->reply ? j->reply : "";
    Val json = cld_json_value(body);
    cld_set(m, "ok", j->status >= 200 && j->status < 300, V_INT);
    cld_set(m, "status", j->status, V_INT);
    cld_set(m, "body", (i64)cld_dup(body, strlen(body)), V_STR);
    cld_set(m, "json", json.v, json.t);
    cld_set(m, "headers", (i64)header_map(j->reply_headers), V_MAP);
    cld_set(m, "error", (i64)cld_dup(j->error, strlen(j->error)), V_STR);
    job_free(i);
    out->v = (i64)m;
    out->t = V_MAP;
}

static void wait_for(Val *out, i64 id) {
    int i = job_index(id);
    while (!IS_DONE(jobs[i])) {     /* the window keeps repainting */
        ui_pump();
        ui_idle(5);
    }
    result(out, i);
}

/* called by ui_wait / net_wait: one "http" event per finished request */
void http_check(void) {
    int i;
    for (i = 0; i < MAX_JOBS; i++) {
        if (!jobs[i] || !IS_DONE(jobs[i])) continue;
        if (jobs[i]->cancelled) job_free(i);
        else if (!jobs[i]->announced) {
            Event e = { 0 };
            e.kind = "http";
            e.sock = jobs[i]->id;
            jobs[i]->announced = 1;
            cld_post(e);
        }
    }
}

/* ---------------------------------------------------------- script functions */

FN(f_request) { wait_for(out, start(1, STR(0), argc, v, t)); }
FN(f_start) { ret_int(out, start(1, STR(0), argc, v, t)); }
FN(f_wait_http) { (void)argc; wait_for(out, INT(0)); }
FN(f_poll) {
    int i = job_index(INT(0));
    (void)argc;
    if (IS_DONE(jobs[i])) result(out, i);
    else ret_int(out, 0);
}
FN(f_cancel) {
    int i = job_index(INT(0));
    (void)argc;
    jobs[i]->cancelled = 1;         /* freed when the thread is done */
    ret_int(out, 0);
}

FN(f_url_encode) {
    const unsigned char *s = (const unsigned char *)STR(0);
    const char *hex = "0123456789ABCDEF";
    char *r = cld_alloc_atomic(strlen((const char *)s) * 3 + 1), *p = r;
    (void)argc;
    for (; *s; s++) {
        if ((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9')
            || strchr("-_.~", *s)) *p++ = (char)*s;
        else { *p++ = '%'; *p++ = hex[*s >> 4]; *p++ = hex[*s & 15]; }
    }
    *p = 0;
    out->v = (i64)r;
    out->t = V_STR;
}

static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

FN(f_base64_encode) {
    const unsigned char *s = (const unsigned char *)STR(0);
    size_t n = strlen((const char *)s), i;
    char *r = cld_alloc_atomic((n + 2) / 3 * 4 + 1), *p = r;
    (void)argc;
    for (i = 0; i < n; i += 3) {
        unsigned x = (unsigned)s[i] << 16 | (i + 1 < n ? (unsigned)s[i + 1] << 8 : 0) | (i + 2 < n ? s[i + 2] : 0);
        *p++ = b64[x >> 18];
        *p++ = b64[(x >> 12) & 63];
        *p++ = i + 1 < n ? b64[(x >> 6) & 63] : '=';
        *p++ = i + 2 < n ? b64[x & 63] : '=';
    }
    *p = 0;
    out->v = (i64)r;
    out->t = V_STR;
}

FN(f_base64_decode) {
    const char *s = STR(0);
    char *r = cld_alloc_atomic(strlen(s) / 4 * 3 + 4), *p = r;
    unsigned x = 0;
    int bits = 0;
    (void)argc;
    for (; *s && *s != '='; s++) {
        const char *at;
        char c = *s == '-' ? '+' : *s == '_' ? '/' : *s;     /* URL-safe form too */
        if (c == '\r' || c == '\n' || c == ' ') continue;
        at = strchr(b64, c);
        if (!at) { ret_str(out, ""); return; }
        x = (x << 6) | (unsigned)(at - b64);
        bits += 6;
        if (bits >= 8) { bits -= 8; *p++ = (char)(x >> bits); }
    }
    *p = 0;
    out->v = (i64)r;
    out->t = V_STR;
}

/* ---------------------------------------------------------- photos and files */

typedef struct { char *p; size_t n; } Body;

static void add(Body *b, const void *s, size_t n) {
    char *bigger = realloc(b->p, b->n + n + 1);
    if (!bigger) die("out of memory", 0);
    b->p = bigger;
    memcpy(b->p + b->n, s, n);
    b->n += n;
}
static void add_s(Body *b, const char *s) { add(b, s, strlen(s)); }
/* a name inside quotes: no quotes or line breaks */
static void add_name(Body *b, const char *s) {
    for (; *s; s++) add(b, *s == '"' || *s == '\r' || *s == '\n' ? "_" : s, 1);
}

static Map *opt_map(int i, i64 argc, const i64 *v, const i64 *t) {
    if (i >= argc || (t[i] == V_INT && !v[i])) return 0;
    if (t[i] != V_MAP) die("http: a map or 0 expected", 0);
    return (Map *)v[i];
}

/* http_upload(url, path, [field], [fields], [headers], [timeout_ms]) multipart/form-data */
FN(f_upload) {
    const char *url = STR(0), *path = STR(1);
    const char *field = argc > 2 ? STR(2) : "file";
    const char *name = path, *p;
    Map *fields = opt_map(3, argc, v, t), *headers = opt_map(4, argc, v, t);
    i64 timeout = argc > 5 ? INT(5) : 60000, k;
    char boundary[64], type[128];
    Body b = { 0, 0 };
    size_t n;
    unsigned char *data = cld_load_file(path, &n);
    if (!data) die("http_upload: cannot read file:", path);
    for (p = path; *p; p++) if (*p == '/' || *p == '\\') name = p + 1;
    snprintf(boundary, sizeof boundary, "----clouder%p%lld", (void *)data, next_id);
    for (k = 0; fields && k < fields->keys->n; k++) {
        Val x = fields->vals->items[k];
        char *text;
        add_s(&b, "--"); add_s(&b, boundary);
        add_s(&b, "\r\nContent-Disposition: form-data; name=\"");
        add_name(&b, (const char *)fields->keys->items[k].v);
        add_s(&b, "\"\r\n\r\n");
        if (x.t == V_STR) add_s(&b, (const char *)x.v);
        else { text = cld_json_text(x.v, x.t); add_s(&b, text); free(text); }
        add_s(&b, "\r\n");
    }
    add_s(&b, "--"); add_s(&b, boundary);
    add_s(&b, "\r\nContent-Disposition: form-data; name=\""); add_name(&b, field);
    add_s(&b, "\"; filename=\""); add_name(&b, name);
    add_s(&b, "\"\r\nContent-Type: "); add_s(&b, cld_file_mime(data, n));
    add_s(&b, "\r\n\r\n");
    add(&b, data, n);
    add_s(&b, "\r\n--"); add_s(&b, boundary); add_s(&b, "--\r\n");
    free(data);
    snprintf(type, sizeof type, "multipart/form-data; boundary=%s", boundary);
    wait_for(out, submit("POST", url, headers, b.p, b.n, type, timeout));
}

/* http_download(url, path, [headers], [timeout_ms]): a 2xx answer goes to the file */
FN(f_download) {
    const char *url = STR(0), *path = STR(1);
    Map *headers = opt_map(2, argc, v, t);
    i64 timeout = argc > 3 ? INT(3) : 60000;
    i64 id = submit("GET", url, headers, 0, 0, "", timeout);
    int i = job_index(id);
    HttpJob *j;
    while (!IS_DONE(jobs[i])) { ui_pump(); ui_idle(5); }
    j = jobs[i];
    if (j->status >= 200 && j->status < 300) {
        if (!cld_save_file(path, j->reply ? j->reply : "", j->reply_len)) {
            j->status = 0;
            snprintf(j->error, sizeof j->error, "cannot write the file");
        }
        if (j->reply) j->reply[0] = 0;     /* the data is in the file, not in "body" */
    }
    result(out, i);
}

const CldEntry http_functions[] = {
    { "http_upload", f_upload, 2, 6 },
    { "http_download", f_download, 2, 4 },
    { "http_request", f_request, 2, 5 },
    { "http_start", f_start, 2, 5 },
    { "http_poll", f_poll, 1, 1 },
    { "http_wait", f_wait_http, 1, 1 },
    { "http_cancel", f_cancel, 1, 1 },
    { "url_encode", f_url_encode, 1, 1 },
    { "base64_encode", f_base64_encode, 1, 1 },
    { "base64_decode", f_base64_decode, 1, 1 },
    { 0, 0, 0, 0 }
};
