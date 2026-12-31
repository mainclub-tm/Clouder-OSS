/* clouder_core.c - portable interpreter for Linux, Android (Termux) and FreeBSD.
 * Same language and built-ins as clouder.asm (which stays the Windows build):
 * when you change the language, change both.
 */
#include <stdint.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#ifdef _WIN32                /* same behaviour as clouder.asm */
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
       T_ADDA, T_SUBA, T_MULA, T_DIVA, T_MODA, T_DOTDOT };
enum { S_NEXT, S_BREAK, S_CONT, S_RET };

extern const CldEntry *CLD_ABI cld_ext_find(const char *name);

/* roots of the garbage collector */
static i64 tok_val[MAX_TOKENS], v_val[MAX_VARS], arg_val[MAX_ARGS];
static char *imports[MAX_IMPORTS];
static Val ret, ext_result;
static i64 var_top, arg_sp;
static int tok_count;

static int tok_kind[MAX_TOKENS], tok_line[MAX_TOKENS], tok_after[MAX_TOKENS];
static const char *tok_file[MAX_TOKENS], *v_name[MAX_VARS], *f_name[MAX_FUNCS], *cur_file;
static i64 v_type[MAX_VARS], arg_type[MAX_ARGS];
static char v_mut[MAX_VARS];
static int f_params[MAX_FUNCS], f_body[MAX_FUNCS], f_after[MAX_FUNCS];
static int tok_idx, cur_line = 1, func_count, lexing, n_imports, depth;
static i64 frame_base, global_top;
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

/* ---------------------------------------------------------- tokenizer */

static void tokenize(const char *s);

static void add_token(int kind, i64 value) {
    if (tok_count >= MAX_TOKENS - 1) die("program is too big", 0);
    tok_kind[tok_count] = kind;
    tok_val[tok_count] = value;
    tok_line[tok_count] = cur_line;
    tok_file[tok_count] = cur_file;
    tok_count++;
}

static char *load_source(const char *path) {
    FILE *f = fopen(path, "rb");
    char *p;
    size_t n;
    if (!f) die("cannot open file:", path);
    p = cld_alloc_atomic(SRC_MAX);
    n = fread(p, 1, SRC_MAX - 1, f);
    if (ferror(f)) die("cannot open file:", path);
    fclose(f);
    if (n >= SRC_MAX - 1) die("source file is too big", path);
    return p;
}

static void load_import(char *path) {
    int i, line = cur_line;
    const char *file = cur_file;
    char *source;
    for (i = 0; i < n_imports; i++) if (!strcmp(imports[i], path)) return;
    if (n_imports >= MAX_IMPORTS) die("too many imports", 0);
    imports[n_imports++] = path;
    source = load_source(path);
    cur_file = path;
    cur_line = 1;
    tokenize(source);
    cur_file = file;
    cur_line = line;
}

static int is_word(char c) {
    return c == '_' || (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static void tokenize(const char *s) {
    static const struct { const char *name; int kind; } words[] = {
        { "fn", T_FN }, { "let", T_LET }, { "var", T_VAR }, { "if", T_IF }, { "else", T_ELSE },
        { "while", T_WHILE }, { "break", T_BREAK }, { "continue", T_CONTINUE },
        { "return", T_RETURN }, { "for", T_FOR }, { "in", T_IN }, { "import", T_IMPORT }, { 0, 0 } };
    static const struct { char a, b; int kind; } pairs[] = {
        { '=', '=', T_EQ }, { '!', '=', T_NE }, { '<', '=', T_LE }, { '>', '=', T_GE },
        { '+', '=', T_ADDA }, { '-', '=', T_SUBA }, { '*', '=', T_MULA }, { '/', '=', T_DIVA },
        { '%', '=', T_MODA }, { '.', '.', T_DOTDOT }, { '&', '&', T_ANDAND },
        { '|', '|', T_OROR }, { '-', '>', T_ARROW }, { 0, 0, 0 } };
    if (!strncmp(s, "\xEF\xBB\xBF", 3)) s += 3;
    while (*s) {
        unsigned char c = (unsigned char)*s;
        if (c == '\n') { cur_line++; s++; }
        else if (c <= ' ') s++;
        else if (c == '/' && s[1] == '/') { while (*s && *s != '\n') s++; }
        else if (c == '"') {
            size_t n = 0;
            char *text, *p;
            s++;
            for (;;) {
                if (!s[n] || s[n] == '\n') die("unterminated string", 0);
                if (s[n] == '"') break;
                if (s[n] == '\\') { if (!s[n + 1]) die("unterminated string", 0); n++; }
                n++;
            }
            text = p = cld_alloc(n + 1);
            while (*s != '"') {
                char ch = *s++;
                if (ch == '\\') {
                    ch = *s++;
                    if (ch == 'n') ch = '\n';
                    else if (ch == 't') ch = '\t';
                }
                *p++ = ch;
            }
            s++;
            if (tok_count && tok_kind[tok_count - 1] == T_IMPORT) { tok_count--; load_import(text); }
            else add_token(T_STR, (i64)text);
        } else if (c >= '0' && c <= '9') {
            uint64_t n = 0;
            while (*s >= '0' && *s <= '9') n = n * 10 + (uint64_t)(*s++ - '0');
            add_token(T_NUM, (i64)n);
        } else if (is_word((char)c)) {
            size_t n = 0;
            char *word;
            int k;
            while (is_word(s[n])) n++;
            word = cld_dup(s, n);
            s += n;
            for (k = 0; words[k].name && strcmp(words[k].name, word); k++) {}
            if (words[k].name) add_token(words[k].kind, (i64)word);
            else add_token(T_ID, (i64)cld_intern(word));
        } else {
            int k;
            if (c >= 128) die("unexpected character", 0);
            for (k = 0; pairs[k].a && !(pairs[k].a == s[0] && pairs[k].b == s[1]); k++) {}
            if (pairs[k].a) { add_token(pairs[k].kind, 0); s += 2; }
            else { add_token(c, 0); s++; }
        }
    }
}

/* ---------------------------------------------------------- cursor */

static int cur(void) { return tok_kind[tok_idx]; }
static void adv(void) { if (cur() != T_EOF) tok_idx++; }
static int accept_tok(int k) { if (cur() != k) return 0; adv(); return 1; }
static void expect(int k, const char *message) { if (!accept_tok(k)) die(message, 0); }
static const char *expect_name(void) {
    const char *name;
    if (cur() != T_ID) die("name expected", 0);
    name = (const char *)tok_val[tok_idx];
    adv();
    return name;
}

static void skip_block(void) {
    int start = tok_idx, level = 1;
    if (tok_after[start]) { tok_idx = tok_after[start]; return; }
    expect('{', "'{' expected");
    while (level) {
        int k = cur();
        if (k == T_EOF) die("'}' expected", 0);
        adv();
        if (k == '{') level++;
        else if (k == '}') level--;
    }
    tok_after[start] = tok_idx;
}

static void skip_group(void) {
    int level = 0;
    do {
        int k = cur();
        if (k == T_EOF) die("')' expected", 0);
        adv();
        if (k == '(' || k == '[') level++;
        else if (k == ')' || k == ']') level--;
    } while (level);
}

/* move past an expression without running it */
static void skip_operand(int take_and) {
    for (;;) {
        int k = cur();
        if (k == '-' || k == '!') { adv(); continue; }
        if (k == '(' || k == '[') skip_group();
        else if (k == T_NUM || k == T_STR) adv();
        else if (k == T_ID) { adv(); if (cur() == '(') skip_group(); }
        else die("unexpected token", 0);
        for (;;) {
            if (cur() == '[') skip_group();
            else if (cur() == '.') { adv(); adv(); }
            else break;
        }
        k = cur();
        if (k == '+' || k == '-' || k == '*' || k == '/' || k == '%' || k == '<' || k == '>' ||
            k == T_EQ || k == T_NE || k == T_LE || k == T_GE || (k == T_ANDAND && take_and)) {
            adv();
            continue;
        }
        return;
    }
}

/* ---------------------------------------------------------- symbols */

static int find_func(const char *name) {
    int i;
    for (i = 0; i < func_count; i++) if (!strcmp(f_name[i], name)) return i;
    return -1;
}

static void scan_funcs(void) {
    tok_idx = 0;
    while (cur() != T_EOF) {
        const char *name;
        if (cur() == '{') { skip_block(); continue; }
        if (cur() != T_FN) { adv(); continue; }
        adv();
        if (func_count >= MAX_FUNCS) die("too many functions", 0);
        name = expect_name();
        if (find_func(name) >= 0) die("function defined twice:", name);
        f_name[func_count] = name;
        expect('(', "'(' expected");
        f_params[func_count] = tok_idx;
        while (cur() != '{') {
            if (cur() == T_EOF) die("'{' expected", 0);
            adv();
        }
        f_body[func_count] = tok_idx;
        skip_block();
        f_after[func_count++] = tok_idx;
    }
}

static i64 find_var(const char *name) {
    i64 i;
    for (i = var_top - 1; i >= frame_base; i--) if (v_name[i] == name) return i;
    if (frame_base)
        for (i = global_top - 1; i >= 0; i--) if (v_name[i] == name) return i;
    return -1;
}

static void new_var(const char *name, Val x, int mutable) {
    if (var_top >= MAX_VARS) die("too many variables", 0);
    v_name[var_top] = name;
    v_val[var_top] = x.v;
    v_type[var_top] = x.t;
    v_mut[var_top] = (char)mutable;
    var_top++;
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
    if (!y) die("division by zero", 0);
    if ((i64)y == -1) return num(op == '%' ? 0 : (i64)(0 - x));
    return num(op == '%' ? (i64)x % (i64)y : (i64)x / (i64)y);
}

/* ---------------------------------------------------------- expressions */

static Val expression(void);
static Val call(const char *name);
static int exec_block(void);

static Val primary(void) {
    Val x;
    switch (cur()) {
    case T_NUM: x = num(tok_val[tok_idx]); adv(); return x;
    case T_STR: x = text((const char *)tok_val[tok_idx]); adv(); return x;
    case '(':
        adv();
        x = expression();
        expect(')', "')' expected");
        return x;
    case '[': {
        Arr *a = new_array(0);
        adv();
        while (cur() != ']') {
            push_item(a, expression());
            accept_tok(',');
        }
        adv();
        return array_val(a);
    }
    case T_ID: {
        const char *name = (const char *)tok_val[tok_idx];
        i64 i;
        if (tok_idx + 1 < tok_count && tok_kind[tok_idx + 1] == '(') {
            adv(); adv();
            return call(name);
        }
        i = find_var(name);
        if (i < 0) die("undefined variable:", name);
        adv();
        x.v = v_val[i];
        x.t = v_type[i];
        return x;
    }
    default:
        die("unexpected token", 0);
        return num(0);
    }
}

static Val postfix(void) {
    Val x = primary(), key;
    for (;;) {
        if (accept_tok('[')) {
            key = expression();
            expect(']', "']' expected");
        } else if (accept_tok('.')) key = text(expect_name());
        else return x;
        if (x.t == V_STR) {
            i64 i = need_int(key);
            if ((uint64_t)i >= strlen(S(x))) die("index out of range", 0);
            x = num((unsigned char)S(x)[i]);
        } else x = *slot(x, key, 0);
    }
}

static Val unary(void) {
    if (accept_tok('-')) return num((i64)(0 - (uint64_t)need_int(unary())));
    if (accept_tok('!')) return num(!need_int(unary()));
    return postfix();
}

static Val product(void) {
    Val x = unary();
    int op;
    while ((op = cur()) == '*' || op == '/' || op == '%') { adv(); x = binop(op, x, unary()); }
    return x;
}

static Val sum(void) {
    Val x = product();
    int op;
    while ((op = cur()) == '+' || op == '-') { adv(); x = binop(op, x, product()); }
    return x;
}

static Val compare(void) {
    Val a = sum();
    for (;;) {
        int op = cur();
        Val b;
        i64 l, r;
        if (op != '<' && op != '>' && op != T_EQ && op != T_NE && op != T_LE && op != T_GE) return a;
        adv();
        b = sum();
        l = a.v; r = b.v;
        if (a.t != b.t) {
            if (op != T_EQ && op != T_NE) die("wrong value type", 0);
            l = 1; r = 0;
        } else if (a.t == V_STR) {
            const unsigned char *p = (const unsigned char *)S(a), *q = (const unsigned char *)S(b);
            while (*p && *p == *q) p++, q++;
            l = *p; r = *q;
        } else if (a.t != V_INT && op != T_EQ && op != T_NE) die("wrong value type", 0);
        a = num(op == '<' ? l < r : op == '>' ? l > r : op == T_EQ ? l == r :
                op == T_NE ? l != r : op == T_LE ? l <= r : l >= r);
    }
}

static Val conjunction(void) {
    Val x = compare();
    while (accept_tok(T_ANDAND)) {
        if (!need_int(x)) { skip_operand(0); x = num(0); }
        else x = num(need_int(compare()) != 0);
    }
    return x;
}

static Val expression(void) {
    Val x = conjunction();
    while (accept_tok(T_OROR)) {
        if (need_int(x)) { skip_operand(1); x = num(1); }
        else x = num(need_int(conjunction()) != 0);
    }
    return x;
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

/* the cursor is after "(" */
static Val call(const char *name) {
    int user = find_func(name), count, saved_argn;
    const Builtin *b = 0;
    const CldEntry *ext = 0;
    i64 base = arg_sp, saved_base, saved_top, i;
    int back;
    Val result;
    if (user < 0) {
        for (b = builtins; b->name && strcmp(b->name, name); b++) {}
        if (!b->name) {
            b = 0;
            ext = cld_ext_find(name);
            if (!ext) die("undefined function:", name);
        }
    }
    while (cur() != ')') {
        Val x = expression();
        if (arg_sp >= MAX_ARGS) die("recursion is too deep", 0);
        arg_val[arg_sp] = x.v;
        arg_type[arg_sp++] = x.t;
        accept_tok(',');
    }
    adv();
    count = (int)(arg_sp - base);
    if (user < 0) {
        if (count < (b ? b->min : ext->min) || count > (b ? b->max : ext->max))
            die("wrong number of arguments:", name);
        if (b) {
            saved_argn = argn;
            argn = (int)base;
            result = b->fn(count);
            argn = saved_argn;
        } else {
            ext->fn(count, arg_val + base, arg_type + base, &ext_result);
            result = ext_result;
        }
        arg_sp = base;
        return result;
    }
    back = tok_idx;
    saved_base = frame_base;
    saved_top = var_top;
    if (!depth) global_top = var_top;
    if (++depth > MAX_DEPTH) die("recursion is too deep", 0);
    frame_base = var_top;
    tok_idx = f_params[user];
    for (i = base; cur() == T_ID; i++) {
        Val x;
        const char *param;
        if (i >= arg_sp) die("wrong number of arguments:", name);
        param = expect_name();
        x.v = arg_val[i]; x.t = arg_type[i];
        new_var(param, x, 1);
        if (accept_tok(':')) adv();
        accept_tok(',');
    }
    if (i != arg_sp) die("wrong number of arguments:", name);
    arg_sp = base;
    ret = num(0);
    tok_idx = f_body[user];
    i = exec_block();
    if (i == S_BREAK || i == S_CONT) die("break/continue outside of a loop", 0);
    depth--;
    var_top = saved_top;
    frame_base = saved_base;
    tok_idx = back;
    return ret;
}

/* ---------------------------------------------------------- statements */

static int is_assign(int k) { return k == '=' || (k >= T_ADDA && k <= T_MODA); }
static int plain_op(int k) { return "+-*/%"[k - T_ADDA]; }

static int statement(void) {
    int k = cur(), status, next;
    if (k == T_LET || k == T_VAR) {
        const char *name;
        adv();
        name = expect_name();
        if (accept_tok(':')) adv();
        expect('=', "'=' expected");
        new_var(name, expression(), k == T_VAR);
    } else if (k == T_IF) {
        for (;;) {
            adv();
            if (need_int(expression())) {
                status = exec_block();
                if (status) return status;
                while (accept_tok(T_ELSE)) {
                    while (cur() != '{' && cur() != T_EOF) adv();
                    skip_block();
                }
                break;
            }
            skip_block();
            if (!accept_tok(T_ELSE)) break;
            if (cur() == T_IF) continue;
            status = exec_block();
            if (status) return status;
            break;
        }
    } else if (k == T_WHILE) {
        int condition, body = 0;
        adv();
        condition = tok_idx;
        for (;;) {
            tok_idx = condition;
            if (!need_int(expression())) break;
            body = tok_idx;
            status = exec_block();
            if (status == S_RET) return status;
            if (status == S_BREAK) { tok_idx = body; break; }
        }
        skip_block();
    } else if (k == T_FOR) {
        const char *name;
        i64 first, limit, counter;
        int body;
        adv();
        name = expect_name();
        expect(T_IN, "unexpected token");
        first = need_int(expression());
        expect(T_DOTDOT, "unexpected token");
        limit = need_int(expression());
        counter = var_top;
        new_var(name, num(first), 1);
        body = tok_idx;
        while (v_val[counter] < limit) {
            tok_idx = body;
            status = exec_block();
            if (status == S_RET) { var_top = counter; return status; }
            if (status == S_BREAK) break;
            v_val[counter]++;
        }
        var_top = counter;
        tok_idx = body;
        skip_block();
    } else if (k == T_BREAK) { adv(); return S_BREAK; }
    else if (k == T_CONTINUE) { adv(); return S_CONT; }
    else if (k == T_RETURN) {
        adv();
        if (cur() != ';' && cur() != '}') ret = expression();
        return S_RET;
    } else if (k == '{') return exec_block();
    else if (k == ';') {}
    else if (k == T_FN) die("fn is allowed only at top level", 0);
    else {
        next = k == T_ID && tok_idx + 1 < tok_count ? tok_kind[tok_idx + 1] : 0;
        if (is_assign(next)) {
            const char *name = (const char *)tok_val[tok_idx];
            i64 i = find_var(name);
            Val x;
            int op;
            if (i < 0) die("undefined variable:", name);
            if (!v_mut[i]) die("cannot assign to let variable:", name);
            adv();
            op = cur();
            adv();
            x = expression();
            if (op != '=') {
                Val old = { v_val[i], v_type[i] };
                x = binop(plain_op(op), old, x);
            }
            v_val[i] = x.v;
            v_type[i] = x.t;
        } else if (next == '[' || next == '.') {
            int start = tok_idx;
            const char *name = (const char *)tok_val[tok_idx];
            i64 i = find_var(name);
            Val box, key;
            if (i < 0) die("undefined variable:", name);
            adv();
            box.v = v_val[i]; box.t = v_type[i];
            for (;;) {
                if (accept_tok('.')) key = text(expect_name());
                else {
                    adv();
                    key = expression();
                    expect(']', "']' expected");
                }
                if (cur() != '[' && cur() != '.') break;
                box = *slot(box, key, 0);
            }
            if (is_assign(cur())) {
                int op = cur();
                Val x, *target;
                adv();
                x = expression();           /* value first: it may grow the container */
                target = slot(box, key, op == '=');
                if (op != '=') x = binop(plain_op(op), *target, x);
                *target = x;
            } else {
                tok_idx = start;
                expression();
            }
        } else expression();
    }
    accept_tok(';');
    return S_NEXT;
}

static int exec_block(void) {
    i64 top;
    int status = S_NEXT;
    expect('{', "'{' expected");
    top = var_top;
    while (!status) {
        if (accept_tok('}')) break;
        if (cur() == T_EOF) die("'}' expected", 0);
        status = statement();
    }
    var_top = top;
    return status;
}

/* ---------------------------------------------------------- entry */

static __attribute__((noinline)) void run(const char *path) {
    char *source;
    FILE *f = fopen(path, "rb");
    int m;
    if (!f) { printf("Error: cannot open file: %s\n", path); exit(1); }
    fclose(f);
    source = load_source(path);
    lexing = 1;
    tokenize(source);
    add_token(T_EOF, 0);
    lexing = 0;
    scan_funcs();
    tok_idx = 0;
    while (cur() != T_EOF) {
        if (cur() == T_FN) {
            adv();
            tok_idx = f_after[find_func((const char *)tok_val[tok_idx])];
        } else if (cur() == '}') die("unexpected token", 0);
        else statement();
    }
    m = find_func("main");
    if (m < 0) die("fn main() not found", 0);
    tok_idx = f_body[m];
    global_top = frame_base = var_top;
    depth = 1;
    exec_block();
}

/* UTF-8 and ANSI colours; "\n" stays one byte, as in clouder.asm */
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

#ifndef CLD_AOT              /* clouderc and compiled programs bring their own main */
int main(int argc, char **argv) {
    const void *table[9];
    volatile char stack_top[64];
    cld_console_init();
    if (argc < 2) { printf("Usage: clouder <file.cld>\n"); return 1; }
    table[0] = v_val;    table[1] = &var_top;
    table[2] = arg_val;  table[3] = &arg_sp;
    table[4] = &ret;     table[5] = &ext_result;
    table[6] = tok_val;  table[7] = &tok_count;
    table[8] = imports;
    stack_top[0] = 0;
    cld_gc_init(table, (char *)stack_top + sizeof stack_top);
    rng = (uint64_t)milliseconds() * 2654435761u | 1;
    run(argv[1]);
    fflush(stdout);
    return 0;
}
#endif
