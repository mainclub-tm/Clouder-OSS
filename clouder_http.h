/* shared between clouder_http.c, clouder_ext.c and the Linux test */
#ifndef CLOUDER_HTTP_H
#define CLOUDER_HTTP_H
#include "clouder_ext.h"

#define HTTP_MAX_REPLY (64 * 1024 * 1024)

typedef struct {
    i64 id;
    char *method, *url, *headers, *body;
    size_t body_len;
    int timeout;
    volatile long done;
    int cancelled, announced;
    int status;                     /* 0: no answer */
    char *reply, *reply_headers;
    size_t reply_len;
    char error[128];
} HttpJob;

extern const CldEntry http_functions[];
void http_check(void);
char *cld_json_text(i64 v, i64 t);      /* malloc'ed */
Val cld_json_value(const char *text);   /* 0 if it is not JSON */
#ifndef _WIN32
void http_unix_transfer(HttpJob *j);    /* clouder_unix.c, libcurl */
void http_unix_start(void);
#endif
#endif
