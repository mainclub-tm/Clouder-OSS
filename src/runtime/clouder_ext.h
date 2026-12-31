/* shared between the runtime and the C modules */
#ifndef CLOUDER_EXT_H
#define CLOUDER_EXT_H
#include <stdlib.h>
#include <string.h>

#ifndef CLD_ABI
#define CLD_ABI            /* MSVC x64: the native convention */
#endif

typedef long long i64;
enum { V_INT, V_STR, V_ARR, V_MAP };

typedef struct { i64 v, t; } Val;
typedef struct { i64 n, cap; Val *items; } Arr;
typedef struct { Arr *keys, *vals; } Map;

typedef void (CLD_ABI *CldFn)(i64 argc, const i64 *v, const i64 *t, Val *out);
typedef struct { const char *name; CldFn fn; i64 min, max; } CldEntry;

/* report an error with the script line and stop (clouder_runtime.c) */
extern void CLD_ABI die(const char *message, const char *extra);

/* the collected heap (clouder_gc.c): blocks are zero filled */
void *CLD_ABI cld_alloc(size_t n);
void *CLD_ABI cld_alloc_atomic(size_t n);   /* no pointers inside: text, numbers */
void cld_free(void *p);                     /* optional: give a temporary back now */
void cld_gc(void);
void cld_gc_root(const void *p, size_t bytes);  /* static memory that holds values */
void CLD_ABI cld_gc_init(const void *const *table, void *stack);
char *CLD_ABI cld_intern(char *name);
extern const CldEntry gc_functions[];
extern const CldEntry gfx_functions[];
extern const CldEntry std_functions[];
#ifndef _WIN32
extern int cld_argc;            /* command line, set by main (clouder_std.c) */
extern char **cld_argv;
#endif
char *cld_dup(const char *s, size_t n);
Arr *cld_array(void);
void cld_push_val(Arr *a, i64 v, i64 t);
Map *cld_map(void);
void cld_set(Map *m, const char *key, i64 v, i64 t);

i64 arg_int(int i, i64 argc, const i64 *v, const i64 *t);
const char *arg_str(int i, i64 argc, const i64 *v, const i64 *t);

void ret_int(Val *out, i64 v);
void ret_str(Val *out, const char *s);
void ret_arr(Val *out, Arr *a);

/* events of windows and sockets share one queue */
typedef struct {
    const char *kind;
    i64 id, win, x, y, key, sock;
    char *text;             /* malloc'ed or NULL */
} Event;
void cld_post(Event e);

/* implemented by the UI module */
extern const CldEntry ui_functions[];
void ui_pump(void);             /* handle pending window messages */
void ui_idle(int ms);           /* sleep until a message or for ms */

#define FN(name) static void CLD_ABI name(i64 argc, const i64 *v, const i64 *t, Val *out)
#define INT(i) arg_int(i, argc, v, t)
#define STR(i) arg_str(i, argc, v, t)
#endif
