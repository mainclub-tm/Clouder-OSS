/* clouder_ext.c - values, events, TCP messages and JSON for Clouder */
#ifdef _WIN32
#define FD_SETSIZE 256
#define WIN32_LEAN_AND_MEAN
#define _WINSOCK_DEPRECATED_NO_WARNINGS
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#pragma comment(lib, "ws2_32.lib")
#define BAD_SOCK INVALID_SOCKET
#define ticks() ((i64)GetTickCount64())
#else                               /* Linux, Android, FreeBSD */
#include <sys/socket.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>
#include <dirent.h>
#include <sys/stat.h>
typedef int SOCKET;
#define BAD_SOCK (-1)
#define closesocket close
static long long ticks(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}
#endif
#include "clouder_ext.h"
#include "clouder_http.h"
#include "clouder_files.h"
#include <stdio.h>

/* ---------------------------------------------------------- values */

char *cld_dup(const char *s, size_t n) {
    char *p = cld_alloc_atomic(n + 1);
    memcpy(p, s, n);
    return p;
}

Arr *cld_array(void) {
    Arr *a = cld_alloc(sizeof *a);
    a->cap = 4;
    a->items = cld_alloc(4 * sizeof(Val));
    return a;
}

void cld_push_val(Arr *a, i64 v, i64 t) {
    if (a->n == a->cap) {
        Val *items = cld_alloc((size_t)a->cap * 2 * sizeof(Val));
        memcpy(items, a->items, (size_t)a->n * sizeof(Val));
        a->items = items;       /* the caller may still hold the old one */
        a->cap *= 2;
    }
    a->items[a->n].v = v;
    a->items[a->n].t = t;
    a->n++;
}

Map *cld_map(void) {
    Map *m = cld_alloc(sizeof *m);
    m->keys = cld_array();
    m->vals = cld_array();
    return m;
}

void cld_set(Map *m, const char *key, i64 v, i64 t) {
    i64 i;
    for (i = 0; i < m->keys->n; i++)
        if (strcmp((const char *)m->keys->items[i].v, key) == 0) {
            m->vals->items[i].v = v;
            m->vals->items[i].t = t;
            return;
        }
    cld_push_val(m->keys, (i64)cld_dup(key, strlen(key)), V_STR);
    cld_push_val(m->vals, v, t);
}

i64 arg_int(int i, i64 argc, const i64 *v, const i64 *t) {
    if (i >= argc || t[i] != V_INT) die("number expected", 0);
    return v[i];
}

const char *arg_str(int i, i64 argc, const i64 *v, const i64 *t) {
    if (i >= argc || t[i] != V_STR) die("string expected", 0);
    return (const char *)v[i];
}

void ret_int(Val *out, i64 v) { out->v = v; out->t = V_INT; }
void ret_str(Val *out, const char *s) { out->v = (i64)cld_dup(s, strlen(s)); out->t = V_STR; }
void ret_arr(Val *out, Arr *a) { out->v = (i64)a; out->t = V_ARR; }

/* ---------------------------------------------------------- event queue */

#define QUEUE 1024
static Event queue[QUEUE];
static int q_head, q_count;

void cld_post(Event e) {
    cld_gc_root(queue, sizeof queue);
    /* merge with the newest event, so a slow frame does not build a backlog.
     * Moves with a button held stay: drawing programs need every point. */
    if (q_count) {
        Event *last = &queue[(q_head + q_count - 1) % QUEUE];
        if (last->id == e.id && last->win == e.win && strcmp(last->kind, e.kind) == 0) {
            if (strcmp(e.kind, "resize") == 0 ||
                (strcmp(e.kind, "mousemove") == 0 && !e.key && !last->key)) { *last = e; return; }
            if (strcmp(e.kind, "wheel") == 0) { last->key += e.key; return; }
        }
    }
    /* one pending tick per timer is enough */
    if (strcmp(e.kind, "timer") == 0) {
        int i;
        for (i = 0; i < q_count; i++) {
            Event *old = &queue[(q_head + i) % QUEUE];
            if (old->key == e.key && strcmp(old->kind, "timer") == 0) { cld_free(e.text); return; }
        }
    }
    if (q_count == QUEUE) {                 /* drop the oldest */
        cld_free(queue[q_head].text);
        q_head = (q_head + 1) % QUEUE;
        q_count--;
    }
    queue[(q_head + q_count) % QUEUE] = e;
    q_count++;
}

/* ---------------------------------------------------------- network */
/* every message is sent as 4 bytes of length (big endian) + text */

#define MAX_SOCKS 200
#define MAX_MESSAGE (16 * 1024 * 1024)
typedef struct {
    SOCKET s;
    int used, listening;
    unsigned char *buf;
    size_t len, cap;
} Sock;
static Sock socks[MAX_SOCKS];

static void net_start(void) {
#ifdef _WIN32
    static int ready;
    WSADATA data;
    if (!ready) { WSAStartup(MAKEWORD(2, 2), &data); ready = 1; }
#endif
}

static void send_timeout(SOCKET s) {
#ifdef _WIN32
    DWORD ms = 5000;
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&ms, sizeof ms);
#else
    struct timeval tv = { 5, 0 };
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
#endif
}

static int add_sock(SOCKET s, int listening) {
    int i;
    for (i = 0; i < MAX_SOCKS; i++)
        if (!socks[i].used) {
            memset(&socks[i], 0, sizeof socks[i]);
            socks[i].s = s;
            socks[i].used = 1;
            socks[i].listening = listening;
            return i + 1;
        }
    closesocket(s);
    return -1;
}

static void drop_sock(int id) {
    Sock *k;
    if (id < 1 || id > MAX_SOCKS || !socks[id - 1].used) return;
    k = &socks[id - 1];
    closesocket(k->s);
    free(k->buf);
    memset(k, 0, sizeof *k);
}

static void post_net(const char *kind, int id, char *text) {
    Event e = { 0 };
    e.kind = kind;
    e.sock = id;
    e.text = text;
    cld_post(e);
}

static void receive(int id) {
    Sock *k = &socks[id - 1];
    char chunk[16384];
    int got = (int)recv(k->s, chunk, sizeof chunk, 0);
    size_t at = 0;
    if (got <= 0) { drop_sock(id); post_net("net_close", id, 0); return; }
    if (k->len + got > k->cap) {
        unsigned char *bigger;
        k->cap = (k->len + got) * 2;
        bigger = realloc(k->buf, k->cap);
        if (!bigger) die("out of memory", 0);
        k->buf = bigger;
    }
    memcpy(k->buf + k->len, chunk, got);
    k->len += got;
    while (k->len - at >= 4) {
        unsigned char *p = k->buf + at;
        size_t n = ((size_t)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
        if (n > MAX_MESSAGE) { drop_sock(id); post_net("net_close", id, 0); return; }
        if (k->len - at - 4 < n) break;
        post_net("net_message", id, cld_dup((char *)p + 4, n));
        at += 4 + n;
    }
    memmove(k->buf, k->buf + at, k->len - at);
    k->len -= at;
}

static void net_check(void) {
    fd_set read;
    struct timeval zero = { 0, 0 };
    int i, any = 0;
    SOCKET top = 0;
    FD_ZERO(&read);
    for (i = 0; i < MAX_SOCKS; i++)
        if (socks[i].used) {
            FD_SET(socks[i].s, &read);
            if (socks[i].s > top) top = socks[i].s;
            any = 1;
        }
    if (!any || select((int)top + 1, &read, 0, 0, &zero) <= 0) return;
    for (i = 0; i < MAX_SOCKS; i++) {
        if (!socks[i].used || !FD_ISSET(socks[i].s, &read)) continue;
        if (socks[i].listening) {
            struct sockaddr_in from;
            socklen_t size = sizeof from;
            SOCKET c = accept(socks[i].s, (struct sockaddr *)&from, &size);
            if (c != BAD_SOCK) {
                int id;
                const char *ip;
                send_timeout(c);
                id = add_sock(c, 0);
                if (id > 0) {
                    Event e = { 0 };
                    ip = inet_ntoa(from.sin_addr);
                    e.kind = "net_connect";
                    e.sock = id;
                    e.id = i + 1;           /* the server socket */
                    e.text = cld_dup(ip, strlen(ip));
                    cld_post(e);
                    FD_CLR(c, &read);
                }
            }
        } else receive(i + 1);
    }
}

FN(f_net_listen) {
    struct sockaddr_in a;
    SOCKET s;
    net_start();
    s = socket(AF_INET, SOCK_STREAM, 0);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((unsigned short)INT(0));
    a.sin_addr.s_addr = htonl(INADDR_ANY);
#ifndef _WIN32
    { int yes = 1; setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes); }
#endif
    if (s == BAD_SOCK || bind(s, (struct sockaddr *)&a, sizeof a) != 0 || listen(s, 16) != 0) {
        if (s != BAD_SOCK) closesocket(s);
        ret_int(out, -1);
        return;
    }
    ret_int(out, add_sock(s, 1));
}

/* connect with a 5 second limit; -1 on failure */
static SOCKET open_tcp(const char *host, int port) {
    struct addrinfo hints, *list, *p;
    char service[16];
    SOCKET s = BAD_SOCK;
    int i = 15, n = port;
    service[i] = 0;
    do { service[--i] = (char)('0' + n % 10); n /= 10; } while (n > 0 && i > 0);
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, service + i, &hints, &list) != 0) return BAD_SOCK;
    for (p = list; p && s == BAD_SOCK; p = p->ai_next) {
        fd_set write, failed;
        struct timeval wait = { 5, 0 };
        int error = 0;
        socklen_t size = sizeof error;
        SOCKET c = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (c == BAD_SOCK) continue;
#ifdef _WIN32
        { u_long on = 1; ioctlsocket(c, FIONBIO, &on); }
#else
        fcntl(c, F_SETFL, O_NONBLOCK);
#endif
        connect(c, p->ai_addr, (int)p->ai_addrlen);
        FD_ZERO(&write); FD_SET(c, &write);
        FD_ZERO(&failed); FD_SET(c, &failed);
        if (select((int)c + 1, 0, &write, &failed, &wait) > 0 && FD_ISSET(c, &write)
            && getsockopt(c, SOL_SOCKET, SO_ERROR, (char *)&error, &size) == 0 && error == 0) {
#ifdef _WIN32
            { u_long off = 0; ioctlsocket(c, FIONBIO, &off); }
#else
            fcntl(c, F_SETFL, 0);
#endif
            send_timeout(c);
            s = c;
        } else closesocket(c);
    }
    freeaddrinfo(list);
    return s;
}

FN(f_net_connect) {
    SOCKET s;
    net_start();
    s = open_tcp(STR(0), (int)INT(1));
    ret_int(out, s == BAD_SOCK ? -1 : add_sock(s, 0));
}

static int send_all(SOCKET s, const char *p, size_t n) {
    while (n > 0) {
#ifdef _WIN32
        int sent = send(s, p, (int)n, 0);
#else
        int sent = (int)send(s, p, n, MSG_NOSIGNAL);
#endif
        if (sent <= 0) return 0;
        p += sent;
        n -= sent;
    }
    return 1;
}

FN(f_net_send) {
    i64 id = INT(0);
    const char *text = STR(1);
    size_t n = strlen(text);
    unsigned char head[4];
    if (id < 1 || id > MAX_SOCKS || !socks[id - 1].used || socks[id - 1].listening || n > MAX_MESSAGE) {
        ret_int(out, 0);
        return;
    }
    head[0] = (unsigned char)(n >> 24); head[1] = (unsigned char)(n >> 16);
    head[2] = (unsigned char)(n >> 8);  head[3] = (unsigned char)n;
    if (send_all(socks[id - 1].s, (char *)head, 4) && send_all(socks[id - 1].s, text, n)) {
        ret_int(out, 1);
    } else {
        drop_sock((int)id);
        post_net("net_close", (int)id, 0);
        ret_int(out, 0);
    }
}

FN(f_net_close) {
    drop_sock((int)INT(0));
    ret_int(out, 0);
}

/* IPv4 addresses of this computer */
FN(f_net_ip) {
    char host[256];
    struct addrinfo hints, *list, *p;
    Arr *a = cld_array();
    net_start();
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (gethostname(host, sizeof host) == 0 && getaddrinfo(host, 0, &hints, &list) == 0) {
        for (p = list; p; p = p->ai_next) {
            const char *ip = inet_ntoa(((struct sockaddr_in *)p->ai_addr)->sin_addr);
            cld_push_val(a, (i64)cld_dup(ip, strlen(ip)), V_STR);
        }
        freeaddrinfo(list);
    }
    ret_arr(out, a);
}

/* wait(ms): next event as a map, or 0 after ms. ms < 0 waits forever */
FN(f_wait) {
    i64 ms = argc ? INT(0) : -1;
    i64 end = ticks() + ms;
    Event e;
    Map *m;
    for (;;) {
        i64 left;
        ui_pump();
        if (!q_count) net_check();
        /* always: animation timers may keep the queue busy for good, and a
         * finished request must not wait for it to run empty */
        http_check();
        if (q_count) break;
        left = ms < 0 ? 10 : end - ticks();
        if (ms >= 0 && left <= 0) { ret_int(out, 0); return; }
        ui_idle(left > 10 ? 10 : (int)left);
    }
    e = queue[q_head];
    q_head = (q_head + 1) % QUEUE;
    q_count--;
    m = cld_map();
    cld_set(m, "kind", (i64)cld_dup(e.kind, strlen(e.kind)), V_STR);
    cld_set(m, "id", e.id, V_INT);
    cld_set(m, "win", e.win, V_INT);
    cld_set(m, "sock", e.sock, V_INT);
    cld_set(m, "x", e.x, V_INT);
    cld_set(m, "y", e.y, V_INT);
    cld_set(m, "key", e.key, V_INT);
    cld_set(m, "text", (i64)(e.text ? e.text : cld_dup("", 0)), V_STR);
    out->v = (i64)m;
    out->t = V_MAP;
}

/* ---------------------------------------------------------- folders */

static int by_name(const void *a, const void *b) {
    return strcmp((const char *)((const Val *)a)->v, (const char *)((const Val *)b)->v);
}

/* dir_list(folder) -> sorted names of the files in it ([] if there is no folder) */
FN(f_dir_list) {
    const char *folder = STR(0);
    Arr *a = cld_array();
    (void)argc;
#ifdef _WIN32
    {
        WCHAR pattern[1024];
        WIN32_FIND_DATAW d;
        HANDLE h;
        int n = MultiByteToWideChar(CP_UTF8, 0, folder, -1, pattern, 1000);
        if (n > 0) {
            lstrcatW(pattern, L"\\*");
            h = FindFirstFileW(pattern, &d);
            if (h != INVALID_HANDLE_VALUE) {
                do {
                    char name[1024];
                    if (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                    if (!WideCharToMultiByte(CP_UTF8, 0, d.cFileName, -1, name, sizeof name, 0, 0)) continue;
                    cld_push_val(a, (i64)cld_dup(name, strlen(name)), V_STR);
                } while (FindNextFileW(h, &d));
                FindClose(h);
            }
        }
    }
#else
    {
        DIR *dir = opendir(folder);
        struct dirent *d;
        while (dir && (d = readdir(dir)) != 0) {
            char path[2048];
            struct stat s;
            snprintf(path, sizeof path, "%s/%s", folder, d->d_name);
            if (stat(path, &s) == 0 && S_ISREG(s.st_mode))
                cld_push_val(a, (i64)cld_dup(d->d_name, strlen(d->d_name)), V_STR);
        }
        if (dir) closedir(dir);
    }
#endif
    qsort(a->items, (size_t)a->n, sizeof(Val), by_name);
    ret_arr(out, a);
}

/* ---------------------------------------------------------- JSON */

typedef struct { char *p; size_t n, cap; } Buf;

static void put(Buf *b, const char *s, size_t n) {
    if (b->n + n + 1 > b->cap) {
        char *bigger;
        b->cap = (b->n + n + 1) * 2;
        bigger = realloc(b->p, b->cap);
        if (!bigger) die("out of memory", 0);
        b->p = bigger;
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}

static void put_c(Buf *b, char c) { put(b, &c, 1); }

static void put_text(Buf *b, const char *s) {
    const char *hex = "0123456789abcdef";
    put_c(b, '"');
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { put_c(b, '\\'); put_c(b, c); }
        else if (c == '\n') put(b, "\\n", 2);
        else if (c == '\r') put(b, "\\r", 2);
        else if (c == '\t') put(b, "\\t", 2);
        else if (c < 32) { put(b, "\\u00", 4); put_c(b, hex[c >> 4]); put_c(b, hex[c & 15]); }
        else put_c(b, c);
    }
    put_c(b, '"');
}

static void encode(Buf *b, i64 v, i64 t, int depth) {
    i64 i;
    if (depth > 64) die("json: nesting is too deep", 0);
    if (t == V_STR) put_text(b, (const char *)v);
    else if (t == V_ARR) {
        Arr *a = (Arr *)v;
        put_c(b, '[');
        for (i = 0; i < a->n; i++) {
            if (i) put_c(b, ',');
            encode(b, a->items[i].v, a->items[i].t, depth + 1);
        }
        put_c(b, ']');
    } else if (t == V_MAP) {
        Map *m = (Map *)v;
        put_c(b, '{');
        for (i = 0; i < m->keys->n; i++) {
            if (i) put_c(b, ',');
            put_text(b, (const char *)m->keys->items[i].v);
            put_c(b, ':');
            encode(b, m->vals->items[i].v, m->vals->items[i].t, depth + 1);
        }
        put_c(b, '}');
    } else {
        char digits[24];
        unsigned long long u = v < 0 ? 0ULL - (unsigned long long)v : (unsigned long long)v;
        int n = 24;
        do { digits[--n] = (char)('0' + u % 10); u /= 10; } while (u);
        if (v < 0) digits[--n] = '-';
        put(b, digits + n, 24 - n);
    }
}

FN(f_json_encode) {
    Buf b = { 0 };
    (void)argc;
    put(&b, "", 0);
    encode(&b, v[0], t[0], 0);
    ret_str(out, b.p);
    free(b.p);
}

typedef struct { const char *p; int bad; } Parser;

static void blanks(Parser *j) { while (*j->p && (unsigned char)*j->p <= ' ') j->p++; }

static int hex4(Parser *j) {
    int i, n = 0;
    for (i = 0; i < 4; i++) {
        char c = *j->p;
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
              : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) { j->bad = 1; return 0; }
        n = n * 16 + d;
        j->p++;
    }
    return n;
}

static void utf8(Buf *b, unsigned c) {
    if (c < 0x80) put_c(b, (char)c);
    else if (c < 0x800) { put_c(b, (char)(0xC0 | c >> 6)); put_c(b, (char)(0x80 | (c & 63))); }
    else if (c < 0x10000) {
        put_c(b, (char)(0xE0 | c >> 12)); put_c(b, (char)(0x80 | ((c >> 6) & 63)));
        put_c(b, (char)(0x80 | (c & 63)));
    } else {
        put_c(b, (char)(0xF0 | c >> 18)); put_c(b, (char)(0x80 | ((c >> 12) & 63)));
        put_c(b, (char)(0x80 | ((c >> 6) & 63))); put_c(b, (char)(0x80 | (c & 63)));
    }
}

static char *text_value(Parser *j) {
    Buf b = { 0 };
    char *s;
    put(&b, "", 0);
    j->p++;                                     /* opening quote */
    while (*j->p && *j->p != '"' && !j->bad) {
        char c = *j->p++;
        if (c != '\\') { put_c(&b, c); continue; }
        c = *j->p;
        if (!c) break;
        j->p++;
        if (c == 'n') put_c(&b, '\n');
        else if (c == 't') put_c(&b, '\t');
        else if (c == 'r') put_c(&b, '\r');
        else if (c == 'b') put_c(&b, '\b');
        else if (c == 'f') put_c(&b, '\f');
        else if (c == 'u') {
            unsigned u = hex4(j);
            if (u >= 0xD800 && u < 0xDC00 && j->p[0] == '\\' && j->p[1] == 'u') {
                unsigned low;
                j->p += 2;
                low = hex4(j);
                u = 0x10000 + ((u - 0xD800) << 10) + (low & 0x3FF);
            }
            if (u) utf8(&b, u);
        } else put_c(&b, c);
    }
    if (*j->p == '"') j->p++; else j->bad = 1;
    s = cld_dup(b.p, b.n);
    free(b.p);
    return s;
}

static Val decode(Parser *j, int depth) {
    Val r = { 0, V_INT };
    blanks(j);
    if (depth > 64) j->bad = 1;
    if (j->bad) return r;
    if (*j->p == '"') { r.v = (i64)text_value(j); r.t = V_STR; }
    else if (*j->p == '[') {
        Arr *a = cld_array();
        j->p++;
        blanks(j);
        while (*j->p != ']' && !j->bad) {
            Val item = decode(j, depth + 1);
            cld_push_val(a, item.v, item.t);
            blanks(j);
            if (*j->p == ',') j->p++;
            else if (*j->p != ']') j->bad = 1;
        }
        if (*j->p == ']') j->p++;
        r.v = (i64)a; r.t = V_ARR;
    } else if (*j->p == '{') {
        Map *m = cld_map();
        j->p++;
        blanks(j);
        while (*j->p != '}' && !j->bad) {
            char *key;
            Val item;
            if (*j->p != '"') { j->bad = 1; break; }
            key = text_value(j);
            blanks(j);
            if (*j->p != ':') { j->bad = 1; break; }
            j->p++;
            item = decode(j, depth + 1);
            cld_set(m, key, item.v, item.t);
            cld_free(key);
            blanks(j);
            if (*j->p == ',') { j->p++; blanks(j); }
            else if (*j->p != '}') j->bad = 1;
        }
        if (*j->p == '}') j->p++;
        r.v = (i64)m; r.t = V_MAP;
    } else if (strncmp(j->p, "true", 4) == 0) { j->p += 4; r.v = 1; }
    else if (strncmp(j->p, "false", 5) == 0) j->p += 5;
    else if (strncmp(j->p, "null", 4) == 0) j->p += 4;
    else if (*j->p == '-' || (*j->p >= '0' && *j->p <= '9')) {
        int minus = *j->p == '-';
        unsigned long long n = 0;
        if (minus) j->p++;
        while (*j->p >= '0' && *j->p <= '9') n = n * 10 + (*j->p++ - '0');
        while (*j->p && strchr(".eE+-0123456789", *j->p)) j->p++;   /* fraction is dropped */
        r.v = (i64)(minus ? 0ULL - n : n);
    } else j->bad = 1;
    return r;
}

char *cld_json_text(i64 v, i64 t) {
    Buf b = { 0 };
    put(&b, "", 0);
    encode(&b, v, t, 0);
    return b.p;
}

Val cld_json_value(const char *text) {
    Parser j = { text, 0 };
    Val r = decode(&j, 0);
    blanks(&j);
    if (j.bad || *j.p) { r.v = 0; r.t = V_INT; }
    return r;
}

/* json_decode(text) -> value, or 0 if the text is not valid JSON */
FN(f_json_decode) {
    Parser j = { STR(0), 0 };
    Val r = decode(&j, 0);
    blanks(&j);
    if (j.bad || *j.p) ret_int(out, 0);
    else *out = r;
}


static const CldEntry functions[] = {
    { "dir_list", f_dir_list, 1, 1 },
    { "net_listen", f_net_listen, 1, 1 },
    { "net_connect", f_net_connect, 2, 2 },
    { "net_send", f_net_send, 2, 2 },
    { "net_close", f_net_close, 1, 1 },
    { "net_ip", f_net_ip, 0, 0 },
    { "net_wait", f_wait, 0, 1 },
    { "ui_wait", f_wait, 0, 1 },
    { "json_encode", f_json_encode, 1, 1 },
    { "json_decode", f_json_decode, 1, 1 },
    { 0, 0, 0, 0 }
};

const CldEntry *CLD_ABI cld_ext_find(const char *name) {
    const CldEntry *e;
    for (e = functions; e->name; e++) if (strcmp(e->name, name) == 0) return e;
    for (e = http_functions; e->name; e++) if (strcmp(e->name, name) == 0) return e;
    for (e = ui_functions; e->name; e++) if (strcmp(e->name, name) == 0) return e;
    for (e = gfx_functions; e->name; e++) if (strcmp(e->name, name) == 0) return e;
    for (e = crypto_functions; e->name; e++) if (strcmp(e->name, name) == 0) return e;
    for (e = files_functions; e->name; e++) if (strcmp(e->name, name) == 0) return e;
    for (e = gc_functions; e->name; e++) if (strcmp(e->name, name) == 0) return e;
    for (e = std_functions; e->name; e++) if (strcmp(e->name, name) == 0) return e;
    return 0;
}
