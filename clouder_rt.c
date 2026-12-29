/* clouder_rt.c - runtime of compiled programs, part of clouderc. Values, built-ins and errors are
 * in clouder_runtime.c. Every helper takes at most four
 * integer or pointer arguments, which keeps the code generator simple. */
#include "clouder_runtime.c"
#include "clouder_rt.h"
#ifndef _WIN32
#include <sys/resource.h>
#endif

typedef void (CG *Program)(void);     /* generated code */

static char *gdef;                    /* which globals exist already */

#define AT(k) (tok_idx = (int)(k))

CG void rt_line(i64 at, i64 line, const char *file) { tok_line[at] = (int)line; tok_file[at] = file; }
CG void rt_at(i64 at) { AT(at); }
CG void rt_die(i64 at, const char *msg, const char *extra) { AT(at); die(msg, extra); }
CG void rt_setup(i64 globals) { var_top = globals; gdef = calloc(globals + 1, 1); }

CG void rt_need_int(const Val *x, i64 at) { AT(at); need_int(*x); }
CG void rt_bin(Val *a, const Val *b, i64 op, i64 at) { AT(at); *a = binop((int)op, *a, *b); }
CG void rt_neg(Val *x, i64 at) { AT(at); *x = num((i64)(0 - (uint64_t)need_int(*x))); }
CG void rt_not(Val *x, i64 at) { AT(at); *x = num(!need_int(*x)); }

/* op: '<' '>' T_EQ T_NE T_LE T_GE */
CG void rt_cmp(Val *pa, const Val *pb, i64 op, i64 at) {
    Val a = *pa, b = *pb;
    i64 l = a.v, r = b.v;
    AT(at);
    if (a.t != b.t) {
        if (op != T_EQ && op != T_NE) die("wrong value type", 0);
        l = 1; r = 0;
    } else if (a.t == V_STR) {
        const unsigned char *p = (const unsigned char *)S(a), *q = (const unsigned char *)S(b);
        while (*p && *p == *q) p++, q++;
        l = *p; r = *q;
    } else if (a.t != V_INT && op != T_EQ && op != T_NE) die("wrong value type", 0);
    *pa = num(op == '<' ? l < r : op == '>' ? l > r : op == T_EQ ? l == r :
              op == T_NE ? l != r : op == T_LE ? l <= r : l >= r);
}

CG void rt_index(Val *x, const Val *key, i64 at) {
    AT(at);
    if (x->t == V_STR) {
        i64 i = need_int(*key);
        if ((uint64_t)i >= strlen(S(*x))) die("index out of range", 0);
        *x = num((unsigned char)S(*x)[i]);
    } else *x = *slot(*x, *key, 0);
}

CG void rt_bnot(Val *x, i64 at) { AT(at); *x = num(~need_int(*x)); }

/* a = (a in b) */
CG void rt_in(Val *a, const Val *b, i64 at) {
    i64 i, found = 0;
    AT(at);
    if (b->t == V_STR) {
        if (a->t != V_STR) die("wrong value type", 0);
        found = strstr(S(*b), S(*a)) != 0;
    } else if (b->t == V_MAP) found = map_find((Map *)b->v, to_text(*a)) >= 0;
    else if (b->t == V_ARR) {
        Arr *x = (Arr *)b->v;
        for (i = 0; i < x->n && !found; i++)
            found = x->items[i].t == a->t &&
                    (a->t == V_STR ? !strcmp(S(x->items[i]), S(*a)) : x->items[i].v == a->v);
    } else die("wrong value type", 0);
    *a = num(found);
}

/* for-each: turn x into the array to walk */
CG void rt_iter(Val *x, i64 at) {
    Arr *a;
    i64 i;
    AT(at);
    if (x->t == V_ARR) return;
    a = new_array(0);
    if (x->t == V_MAP) {
        Map *m = (Map *)x->v;
        for (i = 0; i < m->keys->n; i++) push_item(a, m->keys->items[i]);
    } else if (x->t == V_STR) {
        const char *s = S(*x);
        while (*s) {                            /* one UTF-8 character each */
            size_t n = 1;
            while (((unsigned char)s[n] & 0xC0) == 0x80) n++;
            push_item(a, text(slice(s, n)));
            s += n;
        }
    } else die("wrong value type", 0);
    *x = array_val(a);
}

CG void rt_new_array(Val *out) { *out = array_val(new_array(0)); }
CG void rt_push_item(const Val *arr, const Val *x, i64 at) { AT(at); push_item((Arr *)arr->v, *x); }

/* box = box[key] */
CG void rt_step(Val *box, const Val *key, i64 at) { AT(at); *box = *slot(*box, *key, 0); }
/* box[key] op= x; the slot is looked up after x was computed */
CG void rt_store(const Val *box, const Val *key, const Val *x, i64 op_at) {
    i64 op = op_at >> 32;             /* 0 for plain '=' */
    Val *target;
    AT(op_at & 0xffffffff);
    target = slot(*box, *key, !op);
    *target = op ? binop((int)op, *target, *x) : *x;
}

CG void rt_load_global(Val *out, i64 g, i64 at, const char *name) {
    if (!gdef[g]) { AT(at); die("undefined variable:", name); }
    out->v = v_val[g]; out->t = v_type[g];
}
CG void rt_check_global(i64 g, i64 at, const char *name) {
    AT(at);
    if (!gdef[g]) die("undefined variable:", name);
    if (!v_mut[g]) die("cannot assign to let variable:", name);
}
CG void rt_store_global(i64 g, const Val *x) { v_val[g] = x->v; v_type[g] = x->t; }
CG void rt_def_global(i64 g, const Val *x, i64 mutable) {
    rt_store_global(g, x);
    v_mut[g] = (char)mutable;
    gdef[g] = 1;
}

CG void rt_push_arg(const Val *x) {
    if (arg_sp >= MAX_ARGS) die("recursion is too deep", 0);
    arg_val[arg_sp] = x->v;
    arg_type[arg_sp++] = x->t;
}
/* parameter i of n */
CG void rt_param(Val *out, i64 i, i64 n) { out->v = arg_val[arg_sp - n + i]; out->t = arg_type[arg_sp - n + i]; }
CG void rt_drop_args(i64 n) { arg_sp -= n; }

CG void rt_builtin(i64 index, i64 n, Val *out, i64 at) {
    AT(at);
    argn = (int)(arg_sp - n);
    *out = builtins[index].fn((int)n);
    arg_sp -= n;
}
CG void rt_ext(const char *name, i64 n, Val *out, i64 at) {
    const CldEntry *e = cld_ext_find(name);
    AT(at);
    e->fn(n, arg_val + arg_sp - n, arg_type + arg_sp - n, &ext_result);
    *out = ext_result;
    arg_sp -= n;
}

CG void rt_enter(void) {
    if (++depth > MAX_DEPTH) die("recursion is too deep", 0);
    ret = num(0);
}
CG void rt_enter_main(void) { depth = 1; }
CG void rt_set_ret(const Val *x) { ret = *x; }
CG void rt_leave(Val *out) { *out = ret; depth--; }

static int cld_start(Program program) {
    static const void *table[9];
    volatile char stack_top[64];
    stack_top[0] = 0;
    table[0] = v_val;    table[1] = &var_top;
    table[2] = arg_val;  table[3] = &arg_sp;
    table[4] = &ret;     table[5] = &ext_result;
    table[6] = tok_val;  table[7] = &tok_count;
    table[8] = imports;
    cld_gc_init(table, (char *)stack_top + sizeof stack_top);
    cld_console_init();
    rng = (uint64_t)milliseconds() * 2654435761u | 1;
#ifndef _WIN32
    {   /* room for MAX_DEPTH nested calls of large functions */
        struct rlimit r;
        if (!getrlimit(RLIMIT_STACK, &r) && r.rlim_cur != RLIM_INFINITY && r.rlim_cur < (64u << 20)) {
            r.rlim_cur = r.rlim_max == RLIM_INFINITY || r.rlim_max > (64u << 20) ? (64u << 20) : r.rlim_max;
            setrlimit(RLIMIT_STACK, &r);
        }
    }
#endif
    program();
    fflush(stdout);
    return 0;
}
