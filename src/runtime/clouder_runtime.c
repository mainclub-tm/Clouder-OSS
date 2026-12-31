/* clouder_runtime.c - values, errors and built-in functions of compiled
 * programs. It runs no source code: clouderc turns programs into machine code.
 * Included by clouder_rt.c (programs) and clouderc.c (for the built-in names).
 */
#include <stdint.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#ifdef _WIN32                /* Windows console and files */
#include <windows.h>
#include <conio.h>
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <process.h>
#else
#include <termios.h>
#include <sys/select.h>
#include <sys/wait.h>
#endif
#include "clouder_ext.h"

_Static_assert(sizeof(void *) == 8, "Clouder needs a 64-bit system");

#define MAX_TOKENS 65536
#define MAX_VARS 65536
#define MAX_FUNCS 1024
#define MAX_ARGS 4096
#define MAX_DEPTH 5000
#define MAX_ARRAY 10000000
#define SRC_MAX 1048576
#define MAX_IMPORTS 64
#define LINE_MAX_ 4096

enum { T_EOF, T_NUM, T_STR, T_ID, T_FN = 200, T_LET, T_VAR, T_IF, T_ELSE, T_WHILE,
       T_BREAK, T_CONTINUE, T_RETURN, T_FOR, T_IN, T_IMPORT,
       T_EQ = 300, T_NE, T_LE, T_GE, T_ANDAND, T_OROR, T_ARROW,
       T_ADDA, T_SUBA, T_MULA, T_DIVA, T_MODA, T_POWA, T_ANDA, T_ORA, T_XORA, T_SHLA, T_SHRA,
       T_DOTDOT, T_DOTDOTEQ, T_POW, T_SHL, T_SHR, T_FATARROW, T_PIPE, T_ORWHEN };

extern const CldEntry *CLD_ABI cld_ext_find(const char *name);

/* roots of the garbage collector */
static i64 tok_val[MAX_TOKENS], v_val[MAX_VARS], arg_val[MAX_ARGS];
static char *imports[MAX_IMPORTS];
static Val ret, ext_result;
static i64 var_top, arg_sp;
static int tok_count;

static int tok_kind[MAX_TOKENS], tok_line[MAX_TOKENS], tok_after[MAX_TOKENS];
static const char *tok_file[MAX_TOKENS], *cur_file;
static i64 v_type[MAX_VARS], arg_type[MAX_ARGS];
static char v_mut[MAX_VARS];
static int tok_idx, cur_line = 1, lexing, depth;
static uint64_t rng;

/* ---------------------------------------------------------- errors */

void CLD_ABI die(const char *message, const char *extra) {
    const char *file = lexing ? cur_file : tok_file[tok_idx];
    printf("Error (line %d", lexing ? cur_line : tok_line[tok_idx]);
    if (file) printf(", %s", file);
    printf("): %s", message);
    if (extra) printf(" %s", extra);
    printf("\n");
    exit(1);
}

/* ---------------------------------------------------------- values */

static Val num(i64 v) { Val x = { v, V_INT }; return x; }
static Val text(const char *s) { Val x = { (i64)s, V_STR }; return x; }
static Val array_val(Arr *a) { Val x = { (i64)a, V_ARR }; return x; }
static const char *S(Val x) { return (const char *)x.v; }

static i64 need_int(Val x) { if (x.t != V_INT) die("number expected", 0); return x.v; }

static const char *to_text(Val x) {
    char b[32];
    if (x.t == V_STR) return S(x);
    snprintf(b, sizeof b, "%lld", need_int(x));
    return cld_dup(b, strlen(b));
}

static const char *concat(const char *a, const char *b) {
    size_t n = strlen(a), m = strlen(b);
    char *r = cld_alloc_atomic(n + m + 1);
    memcpy(r, a, n);
    memcpy(r + n, b, m);
    return r;
}

static Arr *new_array(i64 count) {
    Arr *a = cld_alloc(sizeof *a);
    a->n = count;
    a->cap = count < 4 ? 4 : count;
    a->items = cld_alloc((size_t)a->cap * sizeof(Val));
    return a;
}

static void push_item(Arr *a, Val x) {
    if (a->n >= MAX_ARRAY) die("bad array size", 0);
    cld_push_val(a, x.v, x.t);
}

static void remove_at(Arr *a, i64 i) {
    memmove(a->items + i, a->items + i + 1, (size_t)(a->n - i - 1) * sizeof(Val));
    a->n--;
}

static i64 map_find(Map *m, const char *key) {
    i64 i;
    for (i = 0; i < m->keys->n; i++) if (!strcmp((const char *)m->keys->items[i].v, key)) return i;
    return -1;
}

static Val *elem(Arr *a, i64 i) {
    if ((uint64_t)i >= (uint64_t)a->n) die("index out of range", 0);
    return a->items + i;
}

/* address of container[key]; create = a map may add a missing key */
static Val *slot(Val box, Val key, int create) {
    if (box.t == V_ARR) return elem((Arr *)box.v, need_int(key));
    if (box.t == V_MAP) {
        Map *m = (Map *)box.v;
        const char *k = to_text(key);
        i64 i = map_find(m, k);
        if (i < 0) {
            if (!create) die("no such key:", k);
            push_item(m->keys, text(k));
            push_item(m->vals, num(0));
            i = m->keys->n - 1;
        }
        return elem(m->vals, i);
    }
    die("wrong value type", 0);
    return 0;
}

static Val binop(int op, Val a, Val b) {
    uint64_t x, y;
    if (op == '+' && (a.t == V_STR || b.t == V_STR)) {
        const char *l = to_text(a);
        return text(concat(l, to_text(b)));
    }
    x = (uint64_t)need_int(a);
    y = (uint64_t)need_int(b);
    if (op == '+') return num((i64)(x + y));
    if (op == '-') return num((i64)(x - y));
    if (op == '*') return num((i64)(x * y));
    if (op == '&') return num((i64)(x & y));
    if (op == '|') return num((i64)(x | y));
    if (op == '^') return num((i64)(x ^ y));
    if (op == T_SHL) return num((i64)(x << (y & 63)));
    if (op == T_SHR) return num((i64)x >> (y & 63));
    if (op == T_POW) {
        uint64_t r = 1;
        if ((i64)y < 0) die("negative exponent", 0);
        for (; y; y >>= 1, x *= x) if (y & 1) r *= x;
        return num((i64)r);
    }
    if (!y) die("division by zero", 0);
    if ((i64)y == -1) return num(op == '%' ? 0 : (i64)(0 - x));
    return num(op == '%' ? (i64)x % (i64)y : (i64)x / (i64)y);
}

/* ---------------------------------------------------------- built-ins */

static int argn;
static Val arg(int i) { Val x = { arg_val[argn + i], arg_type[argn + i] }; return x; }
static Val typed(int i, int t) { Val x = arg(i); if (x.t != t) die("wrong value type", 0); return x; }
#define AI(i) (typed(i, V_INT).v)
#define AS(i) ((const char *)typed(i, V_STR).v)
#define AA(i) ((Arr *)typed(i, V_ARR).v)
#define AM(i) ((Map *)typed(i, V_MAP).v)

static void print_value(Val x, int level) {
    i64 i;
    if (x.t == V_STR) fputs(S(x), stdout);
    else if (x.t == V_MAP) fputs("{map}", stdout);
    else if (x.t == V_INT) printf("%lld", x.v);
    else if (level >= 4) fputs("[...]", stdout);
    else {
        Arr *a = (Arr *)x.v;
        putchar('[');
        for (i = 0; i < a->n; i++) {
            if (i) fputs(", ", stdout);
            print_value(a->items[i], level + 1);
        }
        putchar(']');
    }
}

static void print_args(int n) {
    int i;
    for (i = 0; i < n; i++) {
        if (i) putchar(' ');
        print_value(arg(i), 0);
    }
    fflush(stdout);
}

static const char *read_line(void) {
    char b[LINE_MAX_];
    size_t n = 0;
    char c;
    fflush(stdout);
    while (n < sizeof b - 1 && read(0, &c, 1) == 1 && c != '\n')
        if (c != '\r') b[n++] = c;
    return cld_dup(b, n);
}

#ifdef _WIN32
static int terminal_key(int wait) {
    fflush(stdout);
    return wait ? _getch() : _kbhit() != 0;
}

static i64 milliseconds(void) { return (i64)GetTickCount64(); }
#else
/* raw terminal: wait = 0 only checks, 1 reads one key */
static int terminal_key(int wait) {
    struct termios old, raw;
    int tty = !tcgetattr(0, &old), result;
    fflush(stdout);
    if (tty) {
        raw = old;
        raw.c_lflag &= ~(ICANON | ECHO);
        raw.c_cc[VMIN] = 1;
        raw.c_cc[VTIME] = 0;
        tcsetattr(0, TCSANOW, &raw);
    }
    if (wait) {
        unsigned char c;
        result = read(0, &c, 1) == 1 ? (c == '\n' ? 13 : c) : -1;
    } else {
        fd_set set;
        struct timeval zero = { 0, 0 };
        FD_ZERO(&set);
        FD_SET(0, &set);
        result = select(1, &set, 0, 0, &zero) > 0;
    }
    if (tty) tcsetattr(0, TCSANOW, &old);
    return result;
}

static i64 milliseconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}
#endif

static const char *slice(const char *s, size_t n) { return cld_dup(s, n); }

static Val write_to(const char *mode) {
    const char *path = AS(0), *s = AS(1);
    FILE *f = fopen(path, mode);
    size_t n = strlen(s);
    int ok;
    if (!f) return num(0);
    ok = fwrite(s, 1, n, f) == n;
    ok = !fclose(f) && ok;
    return num(ok);
}

#define B(name) static Val b_##name(int n)
B(print) { print_args(n); return num(0); }
B(println) { print_args(n); putchar('\n'); fflush(stdout); return num(0); }
B(input) { if (n) print_args(n); return text(read_line()); }
B(len) {
    Val x = arg(0); (void)n;
    if (x.t == V_STR) return num((i64)strlen(S(x)));
    if (x.t == V_ARR) return num(((Arr *)x.v)->n);
    if (x.t == V_MAP) return num(((Map *)x.v)->keys->n);
    die("wrong value type", 0); return x;
}
B(array) {
    i64 count = AI(0), i;
    Arr *a;
    if ((uint64_t)count > MAX_ARRAY) die("bad array size", 0);
    a = new_array(count);
    if (n > 1) for (i = 0; i < count; i++) a->items[i] = arg(1);
    return array_val(a);
}
B(str) { (void)n; return text(to_text(arg(0))); }
B(num) {
    Val x = arg(0); (void)n;
    if (x.t == V_INT) return x;
    return num(strtoll(AS(0), 0, 10));
}
B(chr) { char c = (char)AI(0); (void)n; return text(slice(&c, 1)); }
B(push) { Arr *a = AA(0); (void)n; push_item(a, arg(1)); return num(0); }
B(pop) {
    Arr *a = AA(0); (void)n;
    if (!a->n) die("index out of range", 0);
    return a->items[--a->n];
}
B(map) {
    Map *m;
    Val box;
    int i;
    if (n & 1) die("wrong number of arguments:", "map");
    m = cld_map();
    box.v = (i64)m; box.t = V_MAP;
    for (i = 0; i < n; i += 2) *slot(box, arg(i), 1) = arg(i + 1);
    return box;
}
B(has) { Map *m = AM(0); (void)n; return num(map_find(m, to_text(arg(1))) >= 0); }
B(keys) {
    Map *m = AM(0);
    Arr *a = new_array(0);
    i64 i; (void)n;
    for (i = 0; i < m->keys->n; i++) push_item(a, m->keys->items[i]);
    return array_val(a);
}
B(remove) {
    Val x = arg(0); (void)n;
    if (x.t == V_ARR) {
        Arr *a = (Arr *)x.v;
        i64 i = AI(1);
        elem(a, i);
        remove_at(a, i);
    } else if (x.t == V_MAP) {
        Map *m = (Map *)x.v;
        i64 i = map_find(m, to_text(arg(1)));
        if (i < 0) return num(0);
        remove_at(m->keys, i);
        remove_at(m->vals, i);
    } else die("wrong value type", 0);
    return num(1);
}
B(substr) {
    const char *s = AS(0);
    i64 len = (i64)strlen(s), start = AI(1), count;
    if (start < 0) start = 0;
    if (start > len) start = len;
    count = len - start;
    if (n > 2) {
        i64 want = AI(2);
        if (want < 0) want = 0;
        if (want < count) count = want;
    }
    return text(slice(s + start, (size_t)count));
}
B(find) { const char *s = AS(0), *p = strstr(s, AS(1)); (void)n; return num(p ? p - s : -1); }
static Val recase(char from, int delta) {
    const char *s = AS(0);
    char *r = cld_dup(s, strlen(s)), *p;
    for (p = r; *p; p++) if (*p >= from && *p <= from + 25) *p += delta;
    return text(r);
}
B(upper) { (void)n; return recase('a', -32); }
B(lower) { (void)n; return recase('A', 32); }
B(trim) {
    const char *s = AS(0);
    size_t len; (void)n;
    while (*s && (unsigned char)*s <= ' ') s++;
    len = strlen(s);
    while (len && (unsigned char)s[len - 1] <= ' ') len--;
    return text(slice(s, len));
}
B(split) {
    const char *s = AS(0), *sep = AS(1), *p;
    Arr *a = new_array(0); (void)n;
    if (!*sep) die("wrong value type", 0);
    while ((p = strstr(s, sep)) != 0) {
        push_item(a, text(slice(s, (size_t)(p - s))));
        s = p + strlen(sep);
    }
    push_item(a, text(slice(s, strlen(s))));
    return array_val(a);
}
B(join) {
    Arr *a = AA(0);
    const char *sep = AS(1), *r = "";
    i64 i; (void)n;
    for (i = 0; i < a->n; i++) {
        if (i) r = concat(r, sep);
        r = concat(r, to_text(a->items[i]));
    }
    return text(slice(r, strlen(r)));
}
B(abs) { i64 x = AI(0); (void)n; return num(x < 0 ? (i64)(0 - (uint64_t)x) : x); }
B(min) { i64 a = AI(0), b = AI(1); (void)n; return num(a < b ? a : b); }
B(max) { i64 a = AI(0), b = AI(1); (void)n; return num(a > b ? a : b); }
B(random) {
    i64 limit = AI(0); (void)n;
    if (limit <= 0) die("wrong value type", 0);
    rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
    return num((i64)(rng % (uint64_t)limit));
}
B(time) { (void)n; return num(milliseconds()); }
B(sleep) {
    i64 ms = AI(0); (void)n;
    fflush(stdout);
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000 };
    if (ms > 0) nanosleep(&ts, 0);
#endif
    return num(0);
}
B(exit) { exit(n ? (int)AI(0) : 0); }
B(key) { (void)n; return num(terminal_key(1)); }
B(kbhit) { (void)n; return num(terminal_key(0)); }
B(clear) { (void)n; fputs("\033[2J\033[H", stdout); fflush(stdout); return num(0); }
B(color) { (void)n; printf("\033[%lldm", AI(0)); fflush(stdout); return num(0); }
B(gotoxy) { (void)n; printf("\033[%lld;%lldH", AI(1) + 1, AI(0) + 1); fflush(stdout); return num(0); }
B(type) {
    static const char *names[] = { "int", "str", "array", "map" };
    (void)n; return text(slice(names[arg(0).t], strlen(names[arg(0).t])));
}
B(read_file) {
    const char *path = AS(0);
    FILE *f = fopen(path, "rb");
    struct stat st;
    char *p;
    size_t got; (void)n;
    if (!f || fstat(fileno(f), &st) || !S_ISREG(st.st_mode)) die("cannot open file:", path);
    p = cld_alloc_atomic((size_t)st.st_size + 1);
    got = fread(p, 1, (size_t)st.st_size, f);
    p[got] = 0;
    fclose(f);
    return text(p);
}
B(write_file) { (void)n; return write_to("wb"); }
B(append_file) { (void)n; return write_to("ab"); }
B(exists) {
    (void)n;
#ifdef _WIN32
    FILE *f = fopen(AS(0), "rb");
    if (f) fclose(f);
    return num(f != 0);
#else
    return num(access(AS(0), R_OK) == 0);
#endif
}
B(delete_file) { (void)n; return num(remove(AS(0)) == 0); }
B(rename_file) { const char *a = AS(0), *b = AS(1); (void)n; return num(rename(a, b) == 0); }
#ifdef _WIN32
B(mkdir) { (void)n; return num(_mkdir(AS(0)) == 0); }
B(system) { (void)n; fflush(stdout); return num(system(AS(0))); }
#else
B(mkdir) { (void)n; return num(mkdir(AS(0), 0755) == 0); }
B(system) {
    int r; (void)n;
    fflush(stdout);
    r = system(AS(0));
    return num(r != -1 && WIFEXITED(r) ? WEXITSTATUS(r) : r);
}
#endif
B(env) { const char *s = getenv(AS(0)); (void)n; if (!s) s = ""; return text(slice(s, strlen(s))); }
B(error) { (void)n; die(AS(0), 0); return num(0); }
B(now) {
    Arr *a = new_array(0);
    i64 parts[8];
    int i; (void)n;
#ifdef _WIN32
    SYSTEMTIME st;
    GetLocalTime(&st);
    parts[0] = st.wYear; parts[1] = st.wMonth; parts[2] = st.wDay;
    parts[3] = st.wHour; parts[4] = st.wMinute; parts[5] = st.wSecond;
    parts[6] = st.wDayOfWeek; parts[7] = st.wMilliseconds;
#else
    struct timespec ts;
    struct tm tm;
    clock_gettime(CLOCK_REALTIME, &ts);
    localtime_r(&ts.tv_sec, &tm);
    parts[0] = tm.tm_year + 1900; parts[1] = tm.tm_mon + 1; parts[2] = tm.tm_mday;
    parts[3] = tm.tm_hour; parts[4] = tm.tm_min; parts[5] = tm.tm_sec;
    parts[6] = tm.tm_wday; parts[7] = ts.tv_nsec / 1000000;
#endif
    for (i = 0; i < 8; i++) push_item(a, num(parts[i]));
    return array_val(a);
}

typedef struct { const char *name; Val (*fn)(int); int min, max; } Builtin;
#define E(name, lo, hi) { #name, b_##name, lo, hi }
static const Builtin builtins[] = {
    E(print, 0, 64), E(println, 0, 64), E(input, 0, 64), E(len, 1, 1), E(array, 1, 2),
    E(str, 1, 1), E(num, 1, 1), E(chr, 1, 1), E(push, 2, 2), E(pop, 1, 1), E(map, 0, 64),
    E(has, 2, 2), E(keys, 1, 1), E(remove, 2, 2), E(substr, 2, 3), E(find, 2, 2),
    E(upper, 1, 1), E(lower, 1, 1), E(trim, 1, 1), E(split, 2, 2), E(join, 2, 2),
    E(abs, 1, 1), E(min, 2, 2), E(max, 2, 2), E(random, 1, 1), E(time, 0, 0),
    E(sleep, 1, 1), E(exit, 0, 1), E(key, 0, 0), E(kbhit, 0, 0), E(clear, 0, 0),
    E(color, 1, 1), E(gotoxy, 2, 2), E(type, 1, 1), E(read_file, 1, 1),
    E(write_file, 2, 2), E(append_file, 2, 2), E(exists, 1, 1), E(delete_file, 1, 1),
    E(rename_file, 2, 2), E(mkdir, 1, 1), E(system, 1, 1), E(env, 1, 1), E(error, 1, 1),
    E(now, 0, 0), { 0, 0, 0, 0 }
};

/* UTF-8 and ANSI colours; "\n" stays one byte  */
static void cld_console_init(void) {
#ifdef _WIN32
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode;
    SetConsoleOutputCP(65001);
    if (GetConsoleMode(h, &mode)) SetConsoleMode(h, mode | 5);
    _setmode(0, _O_BINARY);
    _setmode(1, _O_BINARY);
    setvbuf(stdout, 0, _IOFBF, 1 << 16);
#endif
}

