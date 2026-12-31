/* clouder_aot.h - helpers for programs produced by clouderc.
 * Included after clouder_core.c, so values, built-ins and errors are the same
 * ones the interpreter uses. */
#ifndef CLOUDER_AOT_H
#define CLOUDER_AOT_H

#ifndef _WIN32
#include <sys/resource.h>
#endif

#define AT(k) (tok_idx = (k))       /* source position for error messages */

static inline i64 aot_int(Val x, int at) { if (x.t != V_INT) { AT(at); need_int(x); } return x.v; }

static inline Val aot_bin(int op, Val a, Val b, int at) {
    if (a.t == V_INT && b.t == V_INT) {
        uint64_t x = (uint64_t)a.v, y = (uint64_t)b.v;
        if (op == '+') return num((i64)(x + y));
        if (op == '-') return num((i64)(x - y));
        if (op == '*') return num((i64)(x * y));
    }
    AT(at);
    return binop(op, a, b);
}

/* op: '<' '>' T_EQ T_NE T_LE T_GE; same rules as compare() */
static inline Val aot_cmp(int op, Val a, Val b, int at) {
    i64 l = a.v, r = b.v;
    if (a.t != b.t) {
        if (op != T_EQ && op != T_NE) { AT(at); die("wrong value type", 0); }
        l = 1; r = 0;
    } else if (a.t == V_STR) {
        const unsigned char *p = (const unsigned char *)S(a), *q = (const unsigned char *)S(b);
        while (*p && *p == *q) p++, q++;
        l = *p; r = *q;
    } else if (a.t != V_INT && op != T_EQ && op != T_NE) { AT(at); die("wrong value type", 0); }
    return num(op == '<' ? l < r : op == '>' ? l > r : op == T_EQ ? l == r :
               op == T_NE ? l != r : op == T_LE ? l <= r : l >= r);
}

static inline Val aot_index(Val x, Val key, int at) {
    AT(at);
    if (x.t == V_STR) {
        i64 i = need_int(key);
        if ((uint64_t)i >= strlen(S(x))) die("index out of range", 0);
        return num((unsigned char)S(x)[i]);
    }
    return *slot(x, key, 0);
}

static void aot_push_arg(Val x) {
    if (arg_sp >= MAX_ARGS) die("recursion is too deep", 0);
    arg_val[arg_sp] = x.v;
    arg_type[arg_sp++] = x.t;
}

static void aot_init(char *stack_top) {
    static const void *table[9];
    table[0] = v_val;    table[1] = &var_top;
    table[2] = arg_val;  table[3] = &arg_sp;
    table[4] = &ret;     table[5] = &ext_result;
    table[6] = tok_val;  table[7] = &tok_count;
    table[8] = imports;
    cld_gc_init(table, stack_top);
    cld_console_init();
#ifndef _WIN32
    {   /* room for MAX_DEPTH nested calls of large functions */
        struct rlimit r;
        if (!getrlimit(RLIMIT_STACK, &r) && r.rlim_cur != RLIM_INFINITY && r.rlim_cur < (64u << 20)) {
            r.rlim_cur = r.rlim_max == RLIM_INFINITY || r.rlim_max > (64u << 20) ? (64u << 20) : r.rlim_max;
            setrlimit(RLIMIT_STACK, &r);
        }
    }
#endif
    rng = (uint64_t)milliseconds() * 2654435761u | 1;
}
#endif
