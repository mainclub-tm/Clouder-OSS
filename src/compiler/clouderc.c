/* clouderc.c - ahead-of-time compiler: .cld -> x86-64 machine code.
 * Writes the program itself: no C or assembly text, no gcc, no linker.
 * A program is a copy of this executable (which contains the runtime) with the
 * machine code appended; at start it loads that code and jumps into it.
 *
 *   clouderc app.cld [-o app] [--run] [-c] [--target windows|linux]  (--help)
 */
#include "clouder_rt.c"
#ifndef _WIN32
#include <sys/mman.h>
#endif
#if defined(__FreeBSD__) || defined(__DragonFly__) || defined(__NetBSD__)
#include <sys/types.h>
#include <sys/sysctl.h>
#endif

/* ---------------------------------------------------------- lib auto-import */

static const char *cld_exe_path;
static const char *cld_cur_file;

static int cld_file_exists(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fclose(f);
    return 1;
}

static void cld_join_path(char *out, size_t out_sz, const char *dir, const char *name) {
    size_t n = strlen(dir);
    if (n > 0 && (dir[n - 1] == '/' || dir[n - 1] == '\\'))
        snprintf(out, out_sz, "%s%s", dir, name);
    else
        snprintf(out, out_sz, "%s/%s", dir, name);
}

static int cld_try_dir_lib(const char *base_dir, const char *name, char *out, size_t out_sz) {
    char cand[4096];
    if (!base_dir || !*base_dir) return 0;
    cld_join_path(cand, sizeof cand, base_dir, name);
    if (cld_file_exists(cand)) { snprintf(out, out_sz, "%s", cand); return 1; }
    cld_join_path(cand, sizeof cand, base_dir, "lib");
    cld_join_path(cand, sizeof cand, cand, name);
    if (cld_file_exists(cand)) { snprintf(out, out_sz, "%s", cand); return 1; }
    return 0;
}

static FILE *cld_open_import(const char *path, const char *mode) {
    FILE *f = fopen(path, mode);
    char resolved[4096];
    const char *dirs[] = { ".", "..", "../..", "../../..", "../../../..", "../../../../.." };
    size_t i;

    if (f || !path || !*path || strchr(mode, 'w') || strchr(mode, 'a')) return f;

    /* 1. Відносно каталогу файлу, який робить імпорт */
    if (cld_cur_file && *cld_cur_file) {
        const char *s1 = strrchr(cld_cur_file, '/');
        const char *s2 = strrchr(cld_cur_file, '\\');
        const char *sep = s1 > s2 ? s1 : s2;
        if (sep) {
            char dir[4096];
            size_t dlen = (size_t)(sep - cld_cur_file);
            if (dlen < sizeof dir) {
                memcpy(dir, cld_cur_file, dlen);
                dir[dlen] = '\0';
                if (cld_try_dir_lib(dir, path, resolved, sizeof resolved))
                    return fopen(resolved, mode);
            }
        }
    }

    /* 2. Змінна оточення CLOUDER_LIB */
    {
        const char *env_lib = getenv("CLOUDER_LIB");
        if (env_lib && *env_lib) {
            cld_join_path(resolved, sizeof resolved, env_lib, path);
            if (cld_file_exists(resolved)) return fopen(resolved, mode);
        }
    }

    /* 3. Пошук у ./lib, ../lib, ../../lib ... */
    for (i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
        if (cld_try_dir_lib(dirs[i], path, resolved, sizeof resolved))
            return fopen(resolved, mode);
    }

    /* 4. Поруч із бінарником clouderc (наприклад build/../lib або <exe_dir>/lib) */
    if (cld_exe_path && *cld_exe_path) {
        const char *s1 = strrchr(cld_exe_path, '/');
        const char *s2 = strrchr(cld_exe_path, '\\');
        const char *sep = s1 > s2 ? s1 : s2;
        if (sep) {
            char exe_dir[4096], parent[4096];
            size_t dlen = (size_t)(sep - cld_exe_path);
            if (dlen < sizeof exe_dir) {
                memcpy(exe_dir, cld_exe_path, dlen);
                exe_dir[dlen] = '\0';
                if (cld_try_dir_lib(exe_dir, path, resolved, sizeof resolved))
                    return fopen(resolved, mode);
                snprintf(parent, sizeof parent, "%s/..", exe_dir);
                if (cld_try_dir_lib(parent, path, resolved, sizeof resolved))
                    return fopen(resolved, mode);
            }
        }
    }

    return 0;
}

#define fopen cld_open_import
#include "clouder_front.c"
#undef fopen
#include <stdarg.h>

/* ---------------------------------------------------------- buffers */

typedef struct { unsigned char *p; size_t n, cap; } Buf;

static void put(Buf *b, const void *p, size_t n) {
    if (b->n + n > b->cap) {
        b->cap = (b->cap + n) * 2;
        b->p = realloc(b->p, b->cap);
        if (!b->p) { fputs("clouderc: out of memory\n", stderr); exit(1); }
    }
    memcpy(b->p + b->n, p, n);
    b->n += n;
}
static void put_le(Buf *b, uint64_t v, int bytes) {
    while (bytes--) { unsigned char c = (unsigned char)v; put(b, &c, 1); v >>= 8; }
}
static void set32(Buf *b, size_t at, uint32_t v) {
    int i;
    for (i = 0; i < 4; i++) b->p[at + i] = (unsigned char)(v >> (8 * i));
}

static Buf text_, rodata;           /* the two sections of the program */

/* ---------------------------------------------------------- relocations */

typedef struct { size_t at; int sym; uint32_t addend; } Reloc;  /* sym 0 = .rodata */
static Reloc *relocs;
static size_t n_relocs, cap_relocs;
static const char *externs[128];
static int n_externs;

static void add_reloc(int sym, uint32_t addend) {
    if (n_relocs == cap_relocs) {
        cap_relocs = cap_relocs * 2 + 256;
        relocs = realloc(relocs, cap_relocs * sizeof *relocs);
        if (!relocs) { fputs("clouderc: out of memory\n", stderr); exit(1); }
    }
    relocs[n_relocs].at = text_.n;
    relocs[n_relocs].sym = sym;
    relocs[n_relocs++].addend = addend;
    put_le(&text_, 0, 4);
}

/* ---------------------------------------------------------- instructions */
/* a value slot is 16 bytes below rbp: .v at offset 0, .t at offset 8 */

enum { RAX, RCX, RDX, R8 = 8, R9 = 9 };

static void op(const char *bytes, int n) { put(&text_, bytes, n); }
#define OP(s) op(s, sizeof(s) - 1)
static void imm32(uint32_t v) { put_le(&text_, v, 4); }
static int disp(int slot) { return -16 * (slot + 1); }

static void rex_w(int reg) { unsigned char c = (unsigned char)(reg >= 8 ? 0x4C : 0x48); put(&text_, &c, 1); }
static void modrm(int mod, int reg, int rm) { unsigned char c = (unsigned char)(mod << 6 | (reg & 7) << 3 | rm); put(&text_, &c, 1); }

static void mem(int opcode, int reg, int slot, int field) {   /* op reg, [rbp+d] */
    unsigned char c = (unsigned char)opcode;
    rex_w(reg); put(&text_, &c, 1); modrm(2, reg, 5); imm32(disp(slot) + field);
}
static void load(int reg, int slot, int field) { mem(0x8B, reg, slot, field); }
static void store(int slot, int field, int reg) { mem(0x89, reg, slot, field); }
static void addr(int reg, int slot) { mem(0x8D, reg, slot, 0); }
static void mov_imm(int reg, uint64_t v) {
    unsigned char c = (unsigned char)(0xB8 + (reg & 7));
    if (v <= 0xffffffffULL) {                 /* mov r32, imm32 zero extends */
        if (reg >= 8) OP("\x41");
        put(&text_, &c, 1); imm32((uint32_t)v);
    } else {
        unsigned char rex = (unsigned char)(reg >= 8 ? 0x49 : 0x48);
        put(&text_, &rex, 1); put(&text_, &c, 1); put_le(&text_, v, 8);
    }
}
static void lea_str(int reg, const char *s) {
    uint32_t off = (uint32_t)rodata.n;
    put(&rodata, s, strlen(s) + 1);
    rex_w(reg); OP("\x8D"); modrm(0, reg, 5);
    add_reloc(0, off);
}
static void emit_call(const char *name) {
    int i;
    for (i = 0; i < n_externs && strcmp(externs[i], name); i++) {}
    if (i == n_externs) externs[n_externs++] = name;
    OP("\xE8");
    add_reloc(i + 1, 0);
}
static void set_int_tag(int slot, int tag) { OP("\x48\xC7\x85"); imm32(disp(slot) + 8); imm32(tag); }
static void copy(int to, int from) {
    load(RAX, from, 0); store(to, 0, RAX);
    load(RAX, from, 8); store(to, 8, RAX);
}

/* jumps: emit returns the position of the offset, patched later */
enum { JMP = 0, JE = 0x84, JNE = 0x85, JGE = 0x8D };
static size_t jump(int cc) {
    if (cc) { unsigned char c = (unsigned char)cc; OP("\x0F"); put(&text_, &c, 1); }
    else OP("\xE9");
    imm32(0);
    return text_.n - 4;
}
static void land(size_t at) { set32(&text_, at, (uint32_t)(text_.n - at - 4)); }
static void jump_to(int cc, size_t target) { size_t at = jump(cc); set32(&text_, at, (uint32_t)(target - at - 4)); }
static size_t jump_if_not_int(int slot) { OP("\x48\x83\xBD"); imm32(disp(slot) + 8); OP("\x00"); return jump(JNE); }

typedef struct { size_t *p; size_t n, cap; } List;
static void list_add(List *l, size_t v) {
    if (l->n == l->cap) { l->cap = l->cap * 2 + 8; l->p = realloc(l->p, l->cap * sizeof *l->p); }
    l->p[l->n++] = v;
}

/* ---------------------------------------------------------- symbols */

#define MAX_NAMES 8192
static char used_at[MAX_TOKENS];                /* positions needing line info */
static const char *globals[MAX_NAMES];
static int n_globals;
static struct { const char *name; int slot, mutable; } locals[MAX_NAMES];
static int n_locals, top_slot, max_slot;
static int in_function, scope_depth;
static List *breaks, *continues, leaves;        /* leaves: jumps to the end of the body */
static size_t f_entry[MAX_FUNCS + 1];
static struct { size_t at; int func; } calls[MAX_TOKENS];
static int n_calls;

static int at(void) { used_at[tok_idx] = 1; return tok_idx; }

/* what the latest code put into a slot, so that the optimizer can take that
 * code back and use a shorter form. Valid only while end == text_.n. */
enum { I_NONE, I_CONST, I_LOCAL, I_CMP };
typedef struct {
    int kind, src, a, b, op, at, bconst;
    uint64_t v;
    size_t start, end, relocs;
} Info;
static Info info[60001];
static int optimize = 1, n_warnings;
static struct { int folded, immediate, direct, fused, inlined, branches; } stats;

static int fresh(int slot, int kind) { return optimize && info[slot].kind == kind && info[slot].end == text_.n; }
static void rewind_to(const Info *i) { text_.n = i->start; n_relocs = i->relocs; }

static int new_slot(void) {
    if (top_slot >= 60000) die("function is too big", 0);
    info[top_slot].kind = I_NONE;
    if (++top_slot > max_slot) max_slot = top_slot;
    return top_slot - 1;
}
static int find_global(const char *name) {
    int i;
    for (i = 0; i < n_globals; i++) if (globals[i] == name) return i;
    return -1;
}
static int find_local(const char *name) {
    int i;
    for (i = n_locals - 1; i >= 0; i--) if (locals[i].name == name) return i;
    return -1;
}
static void add_local(const char *name, int slot, int mutable) {
    if (n_locals >= MAX_NAMES) die("too many variables", 0);
    locals[n_locals].name = name;
    locals[n_locals].slot = slot;
    locals[n_locals++].mutable = mutable;
}

static void warn(const char *what, const char *name) {
    n_warnings++;
    fprintf(stderr, "warning: line %d%s%s: %s %s (fails only if this code runs)\n",
            tok_line[tok_idx], tok_file[tok_idx] ? ", " : "",
            tok_file[tok_idx] ? tok_file[tok_idx] : "", what, name);
}

static void emit_die(const char *msg, const char *extra) {
    mov_imm(RCX, at());
    lea_str(RDX, msg);
    if (extra) lea_str(R8, extra); else mov_imm(R8, 0);
    emit_call("rt_die");
}

/* helper(&slot, at) */
static void call1(const char *fn, int a) { addr(RCX, a); mov_imm(RDX, at()); emit_call(fn); }
/* helper(&a, &b, op, at) */
static void call_op(const char *fn, int a, int b, int o) {
    addr(RCX, a); addr(RDX, b); mov_imm(R8, o); mov_imm(R9, at()); emit_call(fn);
}
static void check_int(int slot) {
    size_t bad = jump_if_not_int(slot), ok = jump(JMP);
    land(bad);
    call1("rt_need_int", slot);
    land(ok);
}
/* jump taken when the number in slot is zero */
static size_t jump_if_zero(int slot) {
    check_int(slot);
    load(RAX, slot, 0);
    OP("\x48\x85\xC0");                       /* test rax, rax */
    return jump(JE);
}
static void set_num(int slot, uint64_t v) {
    mov_imm(RAX, v); store(slot, 0, RAX);
    set_int_tag(slot, V_INT);
}
static void set_str(int slot, const char *s) {
    lea_str(RAX, s); store(slot, 0, RAX);
    set_int_tag(slot, V_STR);
}

static void literal(int r, uint64_t v) {
    size_t start = text_.n;
    set_num(r, v);
    info[r].kind = I_CONST; info[r].v = v;
    info[r].start = start; info[r].end = text_.n; info[r].relocs = n_relocs;
}
static int fits32(uint64_t v) { return (int64_t)v >= INT32_MIN && (int64_t)v <= INT32_MAX; }
static void sbyte(unsigned v) { unsigned char c = (unsigned char)v; put(&text_, &c, 1); }
/* REX.W opcode /ext on the value in a slot */
static void on_slot(int opcode, int ext, int slot) {
    OP("\x48"); sbyte((unsigned)opcode); modrm(2, ext, 5); imm32((uint32_t)disp(slot));
}
static size_t jump_if_not_tag(int slot, int tag) {
    OP("\x48\x83\xBD"); imm32(disp(slot) + 8); sbyte((unsigned)tag); return jump(JNE);
}

/* compile time evaluation; 0 = leave it to run time (errors stay errors) */
static int fold(int o, uint64_t x, uint64_t y, uint64_t *r) {
    if (o == '+') *r = x + y;
    else if (o == '-') *r = x - y;
    else if (o == '*') *r = x * y;
    else if (o == '&') *r = x & y;
    else if (o == '|') *r = x | y;
    else if (o == '^') *r = x ^ y;
    else if (o == T_SHL) *r = x << (y & 63);
    else if (o == T_SHR) *r = (uint64_t)((int64_t)x >> (y & 63));
    else if (o == T_POW) {
        if ((int64_t)y < 0) return 0;
        for (*r = 1; y; y >>= 1, x *= x) if (y & 1) *r *= x;
    } else if (o == '/' || o == '%') {
        if (!y || y == (uint64_t)-1) return 0;
        *r = (uint64_t)(o == '/' ? (int64_t)x / (int64_t)y : (int64_t)x % (int64_t)y);
    } else if (o == '<') *r = (int64_t)x < (int64_t)y;
    else if (o == '>') *r = (int64_t)x > (int64_t)y;
    else if (o == T_LE) *r = (int64_t)x <= (int64_t)y;
    else if (o == T_GE) *r = (int64_t)x >= (int64_t)y;
    else if (o == T_EQ) *r = x == y;
    else if (o == T_NE) *r = x != y;
    else return 0;
    return 1;
}
static int try_fold(int o, int a, int b) {
    uint64_t r;
    if (!fresh(b, I_CONST) || info[a].kind != I_CONST || info[a].end != info[b].start ||
        !fold(o, info[a].v, info[b].v, &r)) return 0;
    rewind_to(&info[a]);
    literal(a, r);
    stats.folded++;
    return 1;
}

/* a = a o constant, a is known to be fit for an inline form */
static int emit_arith_imm(int o, int a, int b) {
    uint64_t v;
    int k = 0;
    size_t slow, done;
    if (!fresh(b, I_CONST)) return 0;
    v = info[b].v;
    if (!fits32(v) || o == T_POW || ((o == '/' || o == '%') && (!v || v == (uint64_t)-1))) return 0;
    rewind_to(&info[b]);
    stats.immediate++;
    slow = jump_if_not_int(a);
    if (o == '+' || o == '-' || o == '&' || o == '|' || o == '^') {
        on_slot(0x81, o == '+' ? 0 : o == '-' ? 5 : o == '&' ? 4 : o == '|' ? 1 : 6, a);
        imm32((uint32_t)v);
    } else if (o == T_SHL || o == T_SHR) {
        on_slot(0xC1, o == T_SHL ? 4 : 7, a); sbyte((unsigned)(v & 63));
    } else {
        load(RAX, a, 0);
        if (o == '*') { OP("\x48\x69\xC0"); imm32((uint32_t)v); }
        else {
            if ((int64_t)v > 1 && !(v & (v - 1))) {     /* power of two: shifts */
                while ((1ULL << k) < v) k++;
                OP("\x48\x89\xC2\x48\xC1\xFA\x3F");     /* rdx = rax >> 63 */
                OP("\x48\xC1\xEA"); sbyte((unsigned)(64 - k));  /* shr rdx */
                OP("\x48\x01\xD0");                     /* add rax, rdx */
                if (o == '/') { OP("\x48\xC1\xF8"); sbyte((unsigned)k); }
                else { OP("\x48\x25"); imm32((uint32_t)(v - 1)); OP("\x48\x29\xD0"); }
            } else {
                OP("\x48\xC7\xC1"); imm32((uint32_t)v); /* mov rcx, v */
                OP("\x48\x99\x48\xF7\xF9");             /* cqo; idiv rcx */
                if (o == '%') OP("\x48\x89\xD0");
            }
        }
        store(a, 0, RAX);
    }
    done = jump(JMP);
    land(slow);
    set_num(b, v);
    call_op("rt_bin", a, b, o);
    land(done);
    return 1;
}

/* a = a o b, with a fast path for two numbers */
static void emit_arith(int o, int a, int b) {
    size_t slow1, slow2, slow3 = 0, slow4 = 0, done;
    if (optimize) {
        if (try_fold(o, a, b)) return;
        if (emit_arith_imm(o, a, b)) { info[a].kind = I_NONE; return; }
        if (fresh(b, I_LOCAL)) { rewind_to(&info[b]); b = info[b].src; stats.direct++; }
    }
    info[a].kind = I_NONE;
    if (o == T_POW || (!optimize && o != '+' && o != '-' && o != '*')) { call_op("rt_bin", a, b, o); return; }
    slow1 = jump_if_not_int(a);
    slow2 = jump_if_not_int(b);
    if (o == '/' || o == '%') {
        load(RCX, b, 0);
        OP("\x48\x85\xC9"); slow3 = jump(JE);           /* by zero */
        OP("\x48\x83\xF9\xFF"); slow4 = jump(JE);       /* by -1 */
        load(RAX, a, 0);
        OP("\x48\x99\x48\xF7\xF9");
        if (o == '%') OP("\x48\x89\xD0");
    } else if (o == T_SHL || o == T_SHR) {
        load(RCX, b, 0);
        on_slot(0xD3, o == T_SHL ? 4 : 7, a);
    } else {
        load(RAX, a, 0);
        if (o == '*') { OP("\x48\x0F\xAF\x85"); imm32(disp(b)); }
        else mem(o == '+' ? 0x03 : o == '-' ? 0x2B : o == '&' ? 0x23 : o == '|' ? 0x0B : 0x33, RAX, b, 0);
    }
    if (o != T_SHL && o != T_SHR) store(a, 0, RAX);
    done = jump(JMP);
    land(slow1); land(slow2);
    if (slow3) { land(slow3); land(slow4); }
    call_op("rt_bin", a, b, o);
    land(done);
}

static int condition_code(int o) {           /* second byte of jcc */
    return o == '<' ? 0x8C : o == '>' ? 0x8F : o == T_EQ ? 0x84 :
           o == T_NE ? 0x85 : o == T_LE ? 0x8E : 0x8D;
}
static void cmp_values(int a, const Info *c) {
    if (c->bconst) { on_slot(0x81, 7, a); imm32((uint32_t)c->v); }
    else { load(RAX, a, 0); mem(0x3B, RAX, c->b, 0); }
}
static void cmp_slow(const Info *c) {
    if (c->bconst) set_num(c->src, c->v);
    addr(RCX, c->a); addr(RDX, c->b); mov_imm(R8, c->op); mov_imm(R9, c->at); emit_call("rt_cmp");
}

static void emit_compare(int o, int a, int b) {
    Info c;
    size_t slow1, slow2 = 0, done;
    if (optimize && try_fold(o, a, b)) return;
    memset(&c, 0, sizeof c);
    c.kind = I_CMP; c.a = a; c.b = b; c.src = b; c.op = o;
    if (fresh(b, I_CONST) && fits32(info[b].v)) {
        rewind_to(&info[b]); c.bconst = 1; c.v = info[b].v; stats.immediate++;
    } else if (fresh(b, I_LOCAL)) {
        rewind_to(&info[b]); c.b = info[b].src; stats.direct++;
    }
    c.at = at(); c.start = text_.n; c.relocs = n_relocs;
    slow1 = jump_if_not_int(a);
    if (!c.bconst) slow2 = jump_if_not_int(c.b);
    cmp_values(a, &c);
    OP("\x0F"); sbyte((unsigned)condition_code(o) + 0x10); OP("\xC0"); /* setcc al */
    OP("\x0F\xB6\xC0");                       /* movzx eax, al */
    store(a, 0, RAX);
    done = jump(JMP);
    land(slow1); if (slow2) land(slow2);
    cmp_slow(&c);
    land(done);
    c.end = text_.n;
    info[a] = c;
}

/* jumps taken when the condition in slot is false; all of them go to one place */
typedef struct { size_t at[2]; int n; } Exits;
static void land_all(Exits e) { int i; for (i = 0; i < e.n; i++) land(e.at[i]); }
static Exits jump_if_false(int slot) {
    Exits e = { { 0, 0 }, 0 };
    if (fresh(slot, I_CONST)) {               /* dead test */
        uint64_t v = info[slot].v;
        rewind_to(&info[slot]);
        if (!v) e.at[e.n++] = jump(JMP);
        stats.branches++;
    } else if (fresh(slot, I_CMP)) {          /* compare and branch in one */
        Info c = info[slot];
        size_t slow1, slow2 = 0, ok, ok2;
        rewind_to(&c);
        slow1 = jump_if_not_int(c.a);
        if (!c.bconst) slow2 = jump_if_not_int(c.b);
        cmp_values(c.a, &c);
        e.at[e.n++] = jump(condition_code(c.op) ^ 1);
        ok = jump(JMP);
        land(slow1); if (slow2) land(slow2);
        cmp_slow(&c);
        ok2 = jump_if_zero(c.a);
        e.at[e.n++] = ok2;
        land(ok);
        stats.fused++;
    } else e.at[e.n++] = jump_if_zero(slot);
    info[slot].kind = I_NONE;
    return e;
}

/* ---------------------------------------------------------- expressions */
/* every gen_* returns the stack slot that holds the value */

static int gen_expr(void);
static int is_word_tok(const char *word);
static int gen_unary(void);

static int gen_load(const char *name) {
    int l = find_local(name), g = l < 0 ? find_global(name) : -1, r = new_slot();
    if (l >= 0) {
        size_t start = text_.n;
        copy(r, locals[l].slot);
        info[r].kind = I_LOCAL; info[r].src = locals[l].slot;
        info[r].start = start; info[r].end = text_.n; info[r].relocs = n_relocs;
    } else if (g >= 0) {
        addr(RCX, r); mov_imm(RDX, g); mov_imm(R8, at()); lea_str(R9, name);
        emit_call("rt_load_global");
    } else if (!strcmp(name, "true")) literal(r, 1);
    else if (!strcmp(name, "false") || !strcmp(name, "null")) literal(r, 0);
    else {
        warn("undefined variable", name);
        emit_die("undefined variable:", name);
        set_num(r, 0);
    }
    return r;
}

/* short forms of len, abs, min and max; returns the jump over the general call */
static size_t inline_builtin(const char *name, const int *args, int count, int r) {
    size_t slow1, slow2 = 0, done;
    if (count == 1 && !strcmp(name, "len")) {
        slow1 = jump_if_not_tag(args[0], V_ARR);
        load(RAX, args[0], 0);
        OP("\x48\x8B\x00");                             /* mov rax, [rax] */
    } else if (count == 1 && !strcmp(name, "abs")) {
        slow1 = jump_if_not_int(args[0]);
        load(RAX, args[0], 0);
        OP("\x48\x89\xC1\x48\xF7\xD8\x48\x0F\x48\xC1"); /* rcx=rax; neg; cmovs */
    } else if (count == 2 && (!strcmp(name, "min") || !strcmp(name, "max"))) {
        slow1 = jump_if_not_int(args[0]);
        slow2 = jump_if_not_int(args[1]);
        load(RAX, args[0], 0);
        mem(0x3B, RAX, args[1], 0);
        OP("\x48\x0F"); sbyte(name[1] == 'i' ? 0x4F : 0x4C); OP("\x85"); imm32((uint32_t)disp(args[1]));
    } else return 0;
    store(r, 0, RAX);
    done = jump(JMP);
    land(slow1); if (slow2) land(slow2);
    stats.inlined++;
    return done;
}

/* the cursor is after "("; first >= 0 is the value of x in x.name(...) */
static int gen_call(const char *name, int first) {
    int user = find_func(name), r = new_slot(), i, count = 0, index = -1;
    const CldEntry *ext = 0;
    int args[1024];
    size_t done = 0;
    if (user < 0) {
        for (i = 0; builtins[i].name && strcmp(builtins[i].name, name); i++) {}
        if (builtins[i].name) index = i;
        else if (!(ext = cld_ext_find(name))) {
            warn("undefined function", name);
            emit_die("undefined function:", name);
        }
    }
    if (first >= 0) args[count++] = first;
    while (cur() != ')') {
        if (count >= 1024) die("too many arguments", 0);
        args[count++] = gen_expr();
        accept_tok(',');
    }
    adv();
    set_num(r, 0);
    if (user >= 0) {
        int save = tok_idx, params = 0;
        tok_idx = f_params[user];
        while (cur() == T_ID) { adv(); params++; if (is_word_tok("as")) { adv(); adv(); } accept_tok(','); }
        tok_idx = save;
        if (params != count) { emit_die("wrong number of arguments:", name); return r; }
    } else if (index >= 0 || ext) {
        int lo = ext ? (int)ext->min : builtins[index].min, hi = ext ? (int)ext->max : builtins[index].max;
        if (count < lo || count > hi) { emit_die("wrong number of arguments:", name); return r; }
    } else return r;

    if (optimize && index >= 0) done = inline_builtin(name, args, count, r);
    for (i = 0; i < count; i++) { addr(RCX, args[i]); emit_call("rt_push_arg"); }
    if (user >= 0) {
        mov_imm(RCX, at()); emit_call("rt_at");       /* for errors raised while entering */
        addr(RCX, r);
        OP("\xE8"); calls[n_calls].at = text_.n; calls[n_calls++].func = user; imm32(0);
    } else if (ext) {
        lea_str(RCX, name); mov_imm(RDX, count); addr(R8, r); mov_imm(R9, at());
        emit_call("rt_ext");
    } else {
        mov_imm(RCX, index); mov_imm(RDX, count); addr(R8, r); mov_imm(R9, at());
        emit_call("rt_builtin");
    }
    if (done) land(done);
    return r;
}

static int gen_primary(void) {
    int r, x;
    switch (cur()) {
    case T_NUM: r = new_slot(); literal(r, (uint64_t)tok_val[tok_idx]); adv(); return r;
    case T_STR: r = new_slot(); set_str(r, (const char *)tok_val[tok_idx]); adv(); return r;
    case '(':
        adv();
        r = gen_expr();
        expect(')', "')' expected");
        return r;
    case '[':
        r = new_slot();
        addr(RCX, r); emit_call("rt_new_array");
        adv();
        while (cur() != ']') {
            x = gen_expr();
            addr(RCX, r); addr(RDX, x); mov_imm(R8, at()); emit_call("rt_push_item");
            accept_tok(',');
        }
        adv();
        return r;
    case T_ID: {
        const char *name = (const char *)tok_val[tok_idx];
        if (tok_idx + 1 < tok_count && tok_kind[tok_idx + 1] == '(') {
            adv(); adv();
            return gen_call(name, -1);
        }
        r = gen_load(name);
        adv();
        return r;
    }
    default:
        die("unexpected token", 0);
        return 0;
    }
}

static int gen_field(void) {
    int r = new_slot();
    set_str(r, expect_name());
    return r;
}

/* rdx:rax = the 16 byte item of array slot x at number slot key, or jump away */
static void item_address(int x, int key, size_t *slow) {
    slow[0] = jump_if_not_tag(x, V_ARR);
    slow[1] = jump_if_not_int(key);
    load(RAX, x, 0);
    load(RCX, key, 0);
    OP("\x48\x3B\x08\x0F\x83"); imm32(0); slow[2] = text_.n - 4;  /* cmp rcx,[rax]; jae */
    OP("\x48\x8B\x40\x10\x48\xC1\xE1\x04\x48\x01\xC8");           /* rax = items + rcx*16 */
}
static void emit_index(int x, int key) {
    size_t slow[3], done = 0;
    if (optimize) {
        item_address(x, key, slow);
        OP("\x48\x8B\x10"); store(x, 0, RDX);
        OP("\x48\x8B\x50\x08"); store(x, 8, RDX);
        done = jump(JMP);
        land(slow[0]); land(slow[1]); land(slow[2]);
        stats.inlined++;
    }
    addr(RCX, x); addr(RDX, key); mov_imm(R8, at()); emit_call("rt_index");
    if (done) land(done);
    info[x].kind = I_NONE;
}

static int gen_postfix(void) {
    int x = gen_primary(), key;
    for (;;) {
        if (accept_tok('[')) {
            key = gen_expr();
            expect(']', "']' expected");
        } else if (accept_tok('.')) {
            if (cur() == T_ID && tok_idx + 1 < tok_count && tok_kind[tok_idx + 1] == '(') {
                const char *name = (const char *)tok_val[tok_idx];
                adv(); adv();
                x = gen_call(name, x);
                continue;
            }
            key = gen_field();
        } else return x;
        emit_index(x, key);
    }
}

static int gen_power(void) {                /* right associative, binds tighter than '-' */
    int x = gen_postfix(), y;
    if (accept_tok(T_POW)) { y = gen_unary(); emit_arith(T_POW, x, y); }
    return x;
}

static void gen_negate(int x, int o) {      /* o: '-' '!' '~' */
    if (fresh(x, I_CONST)) {
        uint64_t v = info[x].v;
        rewind_to(&info[x]);
        literal(x, o == '-' ? 0 - v : o == '~' ? ~v : !v);
        stats.folded++;
        return;
    }
    if (!optimize) call1(o == '-' ? "rt_neg" : o == '~' ? "rt_bnot" : "rt_not", x);
    else {
        check_int(x);
        if (o == '!') { on_slot(0x83, 7, x); sbyte(0); OP("\x0F\x94\xC0\x0F\xB6\xC0"); store(x, 0, RAX); }
        else on_slot(0xF7, o == '-' ? 3 : 2, x);
    }
    info[x].kind = I_NONE;
}

static int gen_unary(void) {
    int x, o = cur();
    if (o == '-' || o == '!' || o == '~') { adv(); x = gen_unary(); gen_negate(x, o); return x; }
    return gen_power();
}

static int gen_product(void) {
    int x = gen_unary(), y, o;
    while ((o = cur()) == '*' || o == '/' || o == '%') { adv(); y = gen_unary(); emit_arith(o, x, y); }
    return x;
}

static int gen_sum(void) {
    int x = gen_product(), y, o;
    while ((o = cur()) == '+' || o == '-') { adv(); y = gen_product(); emit_arith(o, x, y); }
    return x;
}

static int gen_shift(void) {
    int x = gen_sum(), y, o;
    while ((o = cur()) == T_SHL || o == T_SHR) { adv(); y = gen_sum(); emit_arith(o, x, y); }
    return x;
}
static int gen_bitand(void) {
    int x = gen_shift(), y;
    while (accept_tok('&')) { y = gen_shift(); emit_arith('&', x, y); }
    return x;
}
static int gen_bitxor(void) {
    int x = gen_bitand(), y;
    while (accept_tok('^')) { y = gen_bitand(); emit_arith('^', x, y); }
    return x;
}
static int gen_bitor(void) {
    int x = gen_bitxor(), y;
    while (accept_tok('|')) { y = gen_bitxor(); emit_arith('|', x, y); }
    return x;
}

static int gen_compare(void) {
    int a = gen_bitor(), b;
    for (;;) {
        int o = cur();
        if (o == T_IN) {
            adv();
            b = gen_bitor();
            addr(RCX, a); addr(RDX, b); mov_imm(R8, at()); emit_call("rt_in");
            info[a].kind = I_NONE;
            continue;
        }
        if (o != '<' && o != '>' && o != T_EQ && o != T_NE && o != T_LE && o != T_GE) return a;
        adv();
        b = gen_bitor();
        emit_compare(o, a, b);
    }
}

/* r = (y != 0) */
static void emit_truth(int r, int y) {
    check_int(y);
    load(RAX, y, 0);
    OP("\x48\x85\xC0\x0F\x95\xC0\x0F\xB6\xC0");   /* test; setne; movzx */
    store(r, 0, RAX);
    set_int_tag(r, V_INT);
}

static int gen_conjunction(void) {
    int x = gen_compare(), y;
    while (accept_tok(T_ANDAND)) {
        Exits no = jump_if_false(x);
        size_t done;
        y = gen_compare();
        emit_truth(x, y);
        done = jump(JMP);
        land_all(no);
        set_num(x, 0);
        land(done);
        info[x].kind = I_NONE;
    }
    return x;
}

static int gen_or(void) {
    int x = gen_conjunction(), y;
    while (accept_tok(T_OROR)) {
        Exits no = jump_if_false(x);
        size_t done;
        set_num(x, 1);
        done = jump(JMP);
        land_all(no);
        y = gen_conjunction();
        emit_truth(x, y);
        land(done);
        info[x].kind = I_NONE;
    }
    return x;
}

static int gen_pipe(void) {                  /* x |> f(a) |> g  is  g(f(x, a)) */
    int x = gen_or();
    while (accept_tok(T_PIPE)) {
        const char *name = expect_name();
        if (accept_tok('(')) x = gen_call(name, x);
        else {                               /* no parentheses: only the piped value */
            int close = tok_idx, kind = tok_kind[close];
            tok_kind[close] = ')';           /* let gen_call see an empty list */
            x = gen_call(name, x);
            tok_idx = close;
            tok_kind[close] = kind;
        }
    }
    return x;
}

static int gen_expr(void) {                  /* c ? a : b */
    int x = gen_pipe(), y;
    if (accept_tok('?')) {
        Exits no = jump_if_false(x);
        size_t done;
        y = gen_expr();
        copy(x, y);
        done = jump(JMP);
        land_all(no);
        expect(':', "':' expected");
        y = gen_expr();
        copy(x, y);
        land(done);
        info[x].kind = I_NONE;
    }
    return x;
}

/* ---------------------------------------------------------- statements */

static void gen_statement(void);

static void gen_block(void) {
    int top = n_locals, slots = top_slot;
    expect('{', "'{' expected");
    scope_depth++;
    while (!accept_tok('}')) {
        if (cur() == T_EOF) die("'}' expected", 0);
        gen_statement();
    }
    scope_depth--;
    n_locals = top;
    top_slot = slots;
}

/* break / continue / return that leaves top-level code ends that statement */
static void gen_jump(List *loop) {
    if (loop) list_add(loop, jump(JMP));
    else if (in_function) emit_die("break/continue outside of a loop", 0);
    else list_add(&leaves, jump(JMP));
}

static void gen_loop_body(List *b, List *c) {
    List *ob = breaks, *oc = continues;
    breaks = b; continues = c;
    gen_block();
    breaks = ob; continues = oc;
}

static void patch_to(const List *l, size_t target) {
    size_t i;
    for (i = 0; i < l->n; i++) set32(&text_, l->p[i], (uint32_t)(target - l->p[i] - 4));
}
static int is_word_tok(const char *word) {
    return cur() == T_ID && !strcmp((const char *)tok_val[tok_idx], word);
}

/* if / unless, with else if, elif and else */
static void gen_if(int negated) {
    int c, slots = top_slot;
    Exits no;
    size_t done;
    adv();
    c = gen_expr();
    if (negated) gen_negate(c, '!');
    no = jump_if_false(c);
    top_slot = slots;
    gen_block();
    if (cur() == T_ORWHEN) {
        done = jump(JMP);
        land_all(no);
        gen_if(0);
        land(done);
        return;
    }
    if (!accept_tok(T_ELSE)) { land_all(no); return; }
    done = jump(JMP);
    land_all(no);
    if (cur() == T_IF) gen_if(0);
    else {
        gen_block();
        while (accept_tok(T_ELSE)) {          /* extra else blocks are ignored */
            while (cur() != '{' && cur() != T_EOF) adv();
            skip_block();
        }
    }
    land(done);
}

/* while c {} / until c {} / loop {} */
static void gen_while(int mode) {
    List b = {0}, c = {0};
    Exits out = { { 0, 0 }, 0 };
    size_t begin;
    adv();
    begin = text_.n;
    info[top_slot].kind = I_NONE;
    if (mode != 2) {
        int x = gen_expr();
        if (mode == 1) gen_negate(x, '!');
        out = jump_if_false(x);
    }
    gen_loop_body(&b, &c);
    jump_to(JMP, begin);
    land_all(out);
    patch_to(&c, begin);
    patch_to(&b, text_.n);
    free(b.p); free(c.p);
}

static void gen_do(void) {               /* do {} while c  |  do {} until c */
    List b = {0}, c = {0};
    size_t begin, check;
    int x, until;
    Exits out;
    adv();
    begin = text_.n;
    gen_loop_body(&b, &c);
    check = text_.n;
    until = is_word_tok("until");
    if (!until && cur() != T_WHILE) die("'during' or 'until' expected", 0);
    adv();
    x = gen_expr();
    if (until) gen_negate(x, '!');
    out = jump_if_false(x);
    jump_to(JMP, begin);
    land_all(out);
    patch_to(&c, check);
    patch_to(&b, text_.n);
    free(b.p); free(c.p);
}

static void gen_repeat(void) {           /* repeat n {} */
    List b = {0}, c = {0};
    size_t begin, out, step;
    int left;
    adv();
    left = gen_expr();
    check_int(left);
    begin = text_.n;
    on_slot(0x83, 7, left); sbyte(0);        /* cmp qword [left], 0 */
    out = jump(0x8E);                        /* jle */
    gen_loop_body(&b, &c);
    step = text_.n;
    on_slot(0xFF, 1, left);                  /* dec */
    jump_to(JMP, begin);
    land(out);
    patch_to(&c, step);
    patch_to(&b, text_.n);
    free(b.p); free(c.p);
}

/* for i in a..b [step s], for i in a..=b, for x in value, for i, x in value */
static void gen_for(void) {
    List b = {0}, c = {0};
    const char *name, *second = 0;
    int x, y, step = -1, inclusive, top;
    size_t begin, out, next;
    adv();
    name = expect_name();
    if (accept_tok(',')) second = expect_name();
    expect(':', "':' expected after the loop variable");
    x = gen_expr();
    if (cur() == T_DOTDOT || cur() == T_DOTDOTEQ) {
        size_t out2 = 0;
        if (second) die("a range has one loop variable", 0);
        inclusive = cur() == T_DOTDOTEQ;
        adv();
        check_int(x);
        y = gen_expr();
        check_int(y);
        if (is_word_tok("by")) {
            size_t ok;
            adv();
            step = gen_expr();
            check_int(step);
            on_slot(0x83, 7, step); sbyte(0);
            ok = jump(JNE);
            emit_die("step must not be zero", 0);
            land(ok);
        }
        top = n_locals;
        add_local(name, x, 1);                /* the first value's slot is the counter */
        begin = text_.n;
        if (step < 0) {
            load(RAX, x, 0);
            mem(0x3B, RAX, y, 0);
            out = jump(inclusive ? 0x8F : JGE);
        } else {
            size_t down, body;
            on_slot(0x83, 7, step); sbyte(0);
            down = jump(0x8C);                /* jl */
            load(RAX, x, 0); mem(0x3B, RAX, y, 0);
            out = jump(inclusive ? 0x8F : JGE);
            body = jump(JMP);
            land(down);
            load(RAX, x, 0); mem(0x3B, RAX, y, 0);
            out2 = jump(inclusive ? 0x8C : 0x8E);
            land(body);
        }
        gen_loop_body(&b, &c);
        next = text_.n;
        {
            size_t wrap;
            load(RAX, x, 0);
            if (step < 0) OP("\x48\x83\xC0\x01");           /* add rax, 1 */
            else mem(0x03, RAX, step, 0);
            wrap = jump(0x80);                              /* jo: past the end of numbers */
            store(x, 0, RAX);
            jump_to(JMP, begin);
            land(wrap);
        }
        land(out);
        if (out2) land(out2);
    } else {
        int index, item;
        addr(RCX, x); mov_imm(RDX, at()); emit_call("rt_iter");
        index = new_slot(); set_num(index, 0);
        item = new_slot(); set_num(item, 0);
        top = n_locals;
        if (second) {
            int shown = new_slot();
            set_num(shown, 0);
            add_local(name, shown, 1);
            add_local(second, item, 1);
            y = shown;
        } else { add_local(name, item, 1); y = -1; }
        begin = text_.n;
        load(RAX, index, 0);
        load(RDX, x, 0);
        OP("\x48\x3B\x02");                       /* cmp rax, [rdx] */
        out = jump(JGE);
        OP("\x48\xC1\xE0\x04\x48\x03\x42\x10");   /* rax = items + rax*16 */
        OP("\x48\x8B\x10"); store(item, 0, RDX);
        OP("\x48\x8B\x50\x08"); store(item, 8, RDX);
        if (y >= 0) copy(y, index);
        gen_loop_body(&b, &c);
        next = text_.n;
        mem(0xFF, RAX, index, 0);
        jump_to(JMP, begin);
        land(out);
    }
    patch_to(&c, next);
    patch_to(&b, text_.n);
    n_locals = top;
    free(b.p); free(c.p);
}

/* match v { 1, 2 => {..} 3..9 => {..} else => {..} } */
static void gen_match(void) {
    List ends = {0};
    int subject;
    adv();
    subject = gen_expr();
    expect('{', "'{' expected");
    while (!accept_tok('}')) {
        List hits = {0};
        size_t next = 0;
        int slots = top_slot;
        if (accept_tok(T_ELSE)) {
            expect(T_ARROW, "'->' expected");
            gen_block();
            expect('}', "otherwise must be the last case");
            break;
        }
        if (!is_word_tok("is")) die("'is' or 'otherwise' expected", 0);
        adv();
        for (;;) {
            int t = new_slot(), v;
            Exits no;
            copy(t, subject);
            v = gen_expr();
            if (accept_tok(T_DOTDOT) || (cur() == T_DOTDOTEQ && (adv(), 1))) {
                Exits low, high;
                int inclusive = tok_kind[tok_idx - 1] == T_DOTDOTEQ, t2;
                emit_compare(T_GE, t, v);
                low = jump_if_false(t);
                t2 = new_slot();
                copy(t2, subject);
                v = gen_expr();
                emit_compare(inclusive ? T_LE : '<', t2, v);
                high = jump_if_false(t2);
                list_add(&hits, jump(JMP));
                land_all(low);
                land_all(high);
            } else {
                emit_compare(T_EQ, t, v);
                no = jump_if_false(t);
                list_add(&hits, jump(JMP));
                land_all(no);
            }
            top_slot = slots;
            if (!accept_tok(',')) break;
        }
        next = jump(JMP);
        expect(T_ARROW, "'->' expected");
        patch_to(&hits, text_.n);
        gen_block();
        list_add(&ends, jump(JMP));
        land(next);
        free(hits.p);
    }
    patch_to(&ends, text_.n);
    free(ends.p);
}

/* loop, do, repeat, unless, until, match and const are words only where a
 * statement starts and the next token cannot continue a name */
static int statement_word(void) {
    static const char *words[] = { "forever", "do", "repeat", "unless", "until", "pick", 0 };
    const char *name;
    int i, next, k;
    if (cur() != T_ID) return -1;
    name = (const char *)tok_val[tok_idx];
    for (i = 0; words[i] && strcmp(words[i], name); i++) {}
    if (!words[i]) return -1;
    next = tok_idx + 1 < tok_count ? tok_kind[tok_idx + 1] : T_EOF;
    if (i < 2) return next == '{' ? i : -1;
    if (is_assign(next) || next == '.' || next == ';' || next == '}' || next == T_EOF) return -1;
    if (next == '(' || next == '[') {
        if (find_func(name) >= 0 || cld_ext_find(name)) return -1;
        for (k = 0; builtins[k].name; k++) if (!strcmp(builtins[k].name, name)) return -1;
        if (next == '[' && find_local(name) >= 0) return -1;
        if (next == '[' && find_global(name) >= 0) return -1;
    }
    return i;
}

/* name, name[..] and name.field statements */
static void gen_simple(void) {
    int k = cur(), next = k == T_ID && tok_idx + 1 < tok_count ? tok_kind[tok_idx + 1] : 0;
    const char *name;
    int l, g, o, x, old, box, key, start = tok_idx;

    if (next == '[' || next == '.') {         /* is it an assignment? look ahead */
        adv();
        while (cur() == '[' || cur() == '.') {
            if (cur() == '[') skip_group(); else { adv(); adv(); }
        }
        o = cur();
        tok_idx = start;
        if (!is_assign(o)) { gen_expr(); return; }
        name = (const char *)tok_val[tok_idx];
        box = gen_load(name);
        adv();
        for (;;) {
            if (accept_tok('.')) key = gen_field();
            else {
                adv();
                key = gen_expr();
                expect(']', "']' expected");
            }
            if (cur() != '[' && cur() != '.') break;
            addr(RCX, box); addr(RDX, key); mov_imm(R8, at()); emit_call("rt_step");
        }
        o = cur();
        adv();
        x = gen_expr();
        {
            size_t slow[3], done = 0;
            if (optimize && o == '=') {
                item_address(box, key, slow);
                load(RDX, x, 0); OP("\x48\x89\x10");          /* [rax] = rdx */
                load(RDX, x, 8); OP("\x48\x89\x50\x08");
                done = jump(JMP);
                land(slow[0]); land(slow[1]); land(slow[2]);
                addr(RCX, box);
                stats.inlined++;
            }
            addr(RCX, box); addr(RDX, key); addr(R8, x);
            mov_imm(R9, (uint64_t)(o == '=' ? 0 : plain_op(o)) << 32 | (uint32_t)at());
            emit_call("rt_store");
            if (done) land(done);
        }
        return;
    }
    if (k == T_ID && (next == T_ID || next == T_NUM)) {
        static const char *old_words[] = { "fn", "let", "var", "const", "if", "for", "while", "return", "import", 0 };
        int i;
        for (i = 0; old_words[i]; i++)
            if (!strcmp((const char *)tok_val[tok_idx], old_words[i]))
                die("old syntax (use act, box, seal, when, each, during, give, use):", old_words[i]);
    }
    if (!is_assign(next)) { gen_expr(); return; }

    name = (const char *)tok_val[tok_idx];
    l = find_local(name);
    g = l < 0 ? find_global(name) : -1;
    if (l < 0 && g < 0) { warn("undefined variable", name); emit_die("undefined variable:", name); }
    else if (l >= 0 && !locals[l].mutable) emit_die("cannot assign to seal variable:", name);
    else if (g >= 0) { mov_imm(RCX, g); mov_imm(RDX, at()); lea_str(R8, name); emit_call("rt_check_global"); }
    adv();
    o = cur();
    adv();
    x = gen_expr();
    if (l < 0 && g < 0) return;
    if (o != '=' && optimize && l >= 0) { emit_arith(plain_op(o), locals[l].slot, x); return; }
    if (o != '=') {
        old = new_slot();
        if (l >= 0) copy(old, locals[l].slot);
        else { addr(RCX, old); mov_imm(RDX, g); mov_imm(R8, at()); lea_str(R9, name); emit_call("rt_load_global"); }
        emit_arith(plain_op(o), old, x);
        x = old;
    }
    if (l >= 0) copy(locals[l].slot, x);
    else { mov_imm(RCX, g); addr(RDX, x); emit_call("rt_store_global"); }
}

static void gen_statement(void) {
    int k = cur(), x, slot, slots = top_slot, word = statement_word();
    const char *name;
    if (word == 0) gen_while(2);
    else if (word == 1) gen_do();
    else if (word == 2) gen_repeat();
    else if (word == 3) gen_if(1);
    else if (word == 4) gen_while(1);
    else if (word == 5) gen_match();
    else if (k == T_LET || k == T_VAR) {
        int global;
        adv();
        name = expect_name();
        if (is_word_tok("as")) { adv(); adv(); }
        expect('=', "'=' expected");
        global = !in_function && !scope_depth;
        slot = global ? -1 : new_slot();      /* stays until the block ends */
        slots = top_slot;
        x = gen_expr();
        if (global) {
            mov_imm(RCX, find_global(name)); addr(RDX, x); mov_imm(R8, k == T_VAR);
            emit_call("rt_def_global");
        } else {
            copy(slot, x);
            add_local(name, slot, k == T_VAR);
        }
    } else if (k == T_IF) gen_if(0);
    else if (k == T_WHILE) gen_while(0);
    else if (k == T_FOR) gen_for();
    else if (k == T_BREAK) { adv(); gen_jump(breaks); return; }
    else if (k == T_CONTINUE) { adv(); gen_jump(continues); return; }
    else if (k == T_RETURN) {
        adv();
        if (cur() != ';' && cur() != '}') { x = gen_expr(); addr(RCX, x); emit_call("rt_set_ret"); }
        list_add(&leaves, jump(JMP));
        top_slot = slots;
        return;                     /* a following ';' is read as empty */
    } else if (k == '{') gen_block();
    else if (k == ';') {}
    else if (k == T_FN) die("act is allowed only at top level", 0);
    else gen_simple();
    top_slot = slots;
    accept_tok(';');
}

/* ---------------------------------------------------------- functions */

/* returns the position of the frame size; slot 0 keeps the result pointer */
static size_t prologue(void) {
    size_t at_size;
    OP("\x55\x48\x89\xE5");                   /* push rbp; mov rbp, rsp */
    OP("\xB8"); at_size = text_.n; imm32(0);  /* mov eax, frame size */
    /* Windows grows the stack one page at a time: touch every page */
    OP("\x49\x89\xE0");                       /* mov r8, rsp */
    OP("\x49\x89\xE1");                       /* mov r9, rsp */
    OP("\x49\x29\xC1");                       /* sub r9, rax */
    OP("\x49\x81\xE8\x00\x10\x00\x00");       /* loop: sub r8, 4096 */
    OP("\x4D\x39\xC8");                       /* cmp r8, r9 */
    OP("\x72\x06");                           /* jb done */
    OP("\x41\xF6\x00\x00");                   /* test byte [r8], 0 */
    OP("\xEB\xEE");                           /* jmp loop (check below) */
    OP("\x48\x29\xC4");                       /* done: sub rsp, rax */
    top_slot = max_slot = 0;
    new_slot();
    n_locals = scope_depth = 0;
    breaks = continues = 0;
    leaves.n = 0;
    return at_size;
}
static void epilogue(size_t at_size) {
    OP("\xC9\xC3");                           /* leave; ret */
    set32(&text_, at_size, (uint32_t)(max_slot * 16 + 48));   /* + shadow space, keeps 16 byte alignment */
}

/* entry: main() as started by the runtime, with no parameters bound */
static void gen_function(int f, int entry) {
    int n = 0, i;
    const char *names[1024];
    size_t size;
    f_entry[entry ? func_count : f] = text_.n;
    size = prologue();
    in_function = 1;
    store(0, 0, RCX);
    tok_idx = f_params[f];
    while (!entry && cur() == T_ID) {
        if (n >= 1024) die("too many parameters", 0);
        names[n++] = expect_name();
        if (is_word_tok("as")) { adv(); adv(); }
        accept_tok(',');
    }
    for (i = 0; i < n; i++) {
        int slot = new_slot();
        add_local(names[i], slot, 1);
        addr(RCX, slot); mov_imm(RDX, i); mov_imm(R8, n); emit_call("rt_param");
    }
    if (n) { mov_imm(RCX, n); emit_call("rt_drop_args"); }
    if (!entry) emit_call("rt_enter");
    tok_idx = f_body[f];
    if (accept_tok('=')) {
        int x = gen_expr();
        if (cur() != ';') die("';' expected after a one line act", 0);
        addr(RCX, x); emit_call("rt_set_ret");
    } else gen_block();
    for (i = 0; i < (int)leaves.n; i++) land(leaves.p[i]);
    if (!entry) { load(RCX, 0, 0); emit_call("rt_leave"); }
    epilogue(size);
}

/* names declared outside of every block and function are the globals */
static void collect_globals(void) {
    int level = 0;
    for (tok_idx = 0; cur() != T_EOF; adv()) {
        if (cur() == '{') level++;
        else if (cur() == '}') level--;
        else if (!level && (cur() == T_LET || cur() == T_VAR) &&
                 tok_kind[tok_idx + 1] == T_ID) {
            const char *name = (const char *)tok_val[tok_idx + 1];
            if (find_global(name) < 0) {
                if (n_globals >= MAX_NAMES) die("too many variables", 0);
                globals[n_globals++] = name;
            }
        }
    }
}

static size_t program_start;

static void gen_program(void) {
    int m, i;
    size_t size, to_lines, after_lines;

    collect_globals();
    for (i = 0; i < func_count; i++) gen_function(i, 0);
    m = find_func("main");
    if (m >= 0) gen_function(m, 1);

    /* cld_program: line table, top-level statements, main */
    program_start = text_.n;
    size = prologue();
    in_function = 0;
    to_lines = jump(JMP);                     /* the table is emitted last */
    after_lines = text_.n;
    mov_imm(RCX, n_globals); emit_call("rt_setup");
    tok_idx = 0;
    while (cur() != T_EOF) {
        if (cur() == T_FN) {
            adv();
            tok_idx = f_after[find_func((const char *)tok_val[tok_idx])];
        } else if (cur() == '}') die("unexpected token", 0);
        else {
            leaves.n = 0;
            gen_statement();
            for (i = 0; i < (int)leaves.n; i++) land(leaves.p[i]);
        }
    }
    if (m >= 0) {
        emit_call("rt_enter_main");
        addr(RCX, 0);
        OP("\xE8"); calls[n_calls].at = text_.n; calls[n_calls++].func = func_count; imm32(0);
    } else { tok_idx = tok_count - 1; emit_die("act main() not found", 0); }
    epilogue(size);

    land(to_lines);
    for (i = 0; i < tok_count; i++)
        if (used_at[i]) {
            mov_imm(RCX, i); mov_imm(RDX, tok_line[i]);
            if (tok_file[i]) lea_str(R8, tok_file[i]); else mov_imm(R8, 0);
            emit_call("rt_line");
        }
    jump_to(JMP, after_lines);

    for (i = 0; i < n_calls; i++)
        set32(&text_, calls[i].at, (uint32_t)(f_entry[calls[i].func] - calls[i].at - 4));
}

/* ---------------------------------------------------------- object files */
/* symbol order in both formats: (null for ELF), .rodata, cld_program, externs */

static void write_elf(Buf *o) {
    Buf str = {0}, sym = {0}, rela = {0};
    static const char shstr[] = "\0.text\0.rodata\0.rela.text\0.symtab\0.strtab\0.shstrtab\0.note.GNU-stack";
    static const int shname[] = { 0, 1, 7, 15, 26, 34, 42, 52 };
    size_t off[8] = {0}, len[8] = {0}, shoff, i;
    Buf *data[8] = {0};
    Buf names = {0};

    put(&str, "", 1);
    put_le(&sym, 0, 24);                                        /* null */
    put_le(&sym, 0, 4); put_le(&sym, 3, 1); put_le(&sym, 0, 1); /* .rodata section */
    put_le(&sym, 2, 2); put_le(&sym, 0, 16);
    put_le(&sym, str.n, 4); put_le(&sym, 0x12, 1); put_le(&sym, 0, 1);
    put_le(&sym, 1, 2); put_le(&sym, program_start, 8); put_le(&sym, 0, 8);
    put(&str, "cld_program", 12);
    for (i = 0; i < (size_t)n_externs; i++) {
        put_le(&sym, str.n, 4); put_le(&sym, 0x10, 1); put_le(&sym, 0, 1);
        put_le(&sym, 0, 2); put_le(&sym, 0, 16);
        put(&str, externs[i], strlen(externs[i]) + 1);
    }
    for (i = 0; i < n_relocs; i++) {
        int s = relocs[i].sym;
        int is_call = s && text_.p[relocs[i].at - 1] == 0xE8;
        put_le(&rela, relocs[i].at, 8);
        put_le(&rela, (uint64_t)(s ? s + 2 : 1) << 32 | (is_call ? 4 : 2), 8);  /* PLT32 : PC32 */
        put_le(&rela, (uint64_t)((int64_t)relocs[i].addend - 4), 8);
    }
    put(&names, shstr, sizeof shstr);
    data[1] = &text_; data[2] = &rodata; data[3] = &rela; data[4] = &sym; data[5] = &str; data[6] = &names;

    o->n = 0;
    put_le(o, 0, 64);
    for (i = 1; i < 7; i++) {
        while (o->n & 15) put_le(o, 0, 1);
        off[i] = o->n; len[i] = data[i]->n;
        if (len[i]) put(o, data[i]->p, len[i]);
    }
    off[7] = o->n;
    while (o->n & 7) put_le(o, 0, 1);
    shoff = o->n;
    for (i = 0; i < 8; i++) {
        static const int type[] = { 0, 1, 1, 4, 2, 3, 3, 1 };
        static const int flags[] = { 0, 6, 2, 0x40, 0, 0, 0, 0 };
        put_le(o, shname[i], 4); put_le(o, type[i], 4); put_le(o, flags[i], 8);
        put_le(o, 0, 8); put_le(o, off[i], 8); put_le(o, len[i], 8);
        put_le(o, i == 3 ? 4 : i == 4 ? 5 : 0, 4);              /* link */
        put_le(o, i == 3 ? 1 : i == 4 ? 2 : 0, 4);              /* info: first global symbol */
        put_le(o, i ? 16 : 0, 8);
        put_le(o, i == 3 || i == 4 ? 24 : 0, 8);
    }
    memcpy(o->p, "\177ELF\2\1\1", 7);
    o->p[16] = 1; o->p[18] = 62; o->p[20] = 1;
    set32(o, 40, (uint32_t)shoff);
    o->p[52] = 64; o->p[58] = 64; o->p[60] = 8; o->p[62] = 6;
}

static void coff_name(Buf *sym, Buf *str, const char *name) {
    if (strlen(name) <= 8) {
        char s[8] = {0};
        memcpy(s, name, strlen(name));
        put(sym, s, 8);
    } else {
        put_le(sym, 0, 4); put_le(sym, str->n + 4, 4);
        put(str, name, strlen(name) + 1);
    }
}

static void write_coff(Buf *o) {
    Buf str = {0}, sym = {0};
    size_t text_off = 20 + 2 * 40, ro_off, rel_off, sym_off, i;
    int overflow = n_relocs >= 0xffff;

    coff_name(&sym, &str, ".rdata");
    put_le(&sym, 0, 4); put_le(&sym, 2, 2); put_le(&sym, 0, 2); put_le(&sym, 3, 1); put_le(&sym, 0, 1);
    coff_name(&sym, &str, "cld_program");
    put_le(&sym, program_start, 4); put_le(&sym, 1, 2); put_le(&sym, 0x20, 2); put_le(&sym, 2, 1); put_le(&sym, 0, 1);
    for (i = 0; i < (size_t)n_externs; i++) {
        coff_name(&sym, &str, externs[i]);
        put_le(&sym, 0, 4); put_le(&sym, 0, 2); put_le(&sym, 0, 2); put_le(&sym, 2, 1); put_le(&sym, 0, 1);
    }
    for (i = 0; i < n_relocs; i++) set32(&text_, relocs[i].at, relocs[i].addend);  /* COFF keeps addends in place */

    ro_off = text_off + text_.n;
    rel_off = ro_off + rodata.n;
    sym_off = rel_off + (n_relocs + overflow) * 10;

    o->n = 0;
    put_le(o, 0x8664, 2); put_le(o, 2, 2); put_le(o, 0, 4);
    put_le(o, sym_off, 4); put_le(o, sym.n / 18, 4); put_le(o, 0, 4);
    put(o, ".text\0\0\0", 8);
    put_le(o, 0, 8); put_le(o, text_.n, 4); put_le(o, text_off, 4);
    put_le(o, rel_off, 4); put_le(o, 0, 4);
    put_le(o, overflow ? 0xffff : n_relocs, 2); put_le(o, 0, 2);
    put_le(o, 0x60500020u | (overflow ? 0x01000000u : 0), 4);
    put(o, ".rdata\0\0", 8);
    put_le(o, 0, 8); put_le(o, rodata.n, 4); put_le(o, ro_off, 4);
    put_le(o, 0, 8); put_le(o, 0, 4); put_le(o, 0x40500040u, 4);
    put(o, text_.p, text_.n);
    if (rodata.n) put(o, rodata.p, rodata.n);
    if (overflow) { put_le(o, n_relocs + 1, 4); put_le(o, 0, 6); }
    for (i = 0; i < n_relocs; i++) {
        put_le(o, relocs[i].at, 4);
        put_le(o, relocs[i].sym ? relocs[i].sym + 1 : 0, 4);
        put_le(o, 4, 2);                                       /* IMAGE_REL_AMD64_REL32 */
    }
    put(o, sym.p, sym.n);
    put_le(o, str.n + 4, 4);
    if (str.n) put(o, str.p, str.n);
}

/* ---------------------------------------------------------- driver */

#define CLD_VERSION "beta-1.2.0"

static const char usage[] =
    "Usage: clouderc <file.cld> [options] [-- program arguments]\n"
    "  -o <file>          name of the program\n"
    "  --run              build, then run\n"
    "  --check            report errors and warnings, write nothing\n"
    "  --werror           treat warnings as errors\n"
    "  --stats            show code size and what the optimizer did\n"
    "  -O0 | -O1          optimizer off | on (default)\n"
    "  -c                 write only the object file\n"
    "  --runtime <file>   clouderc of another system, to build a program for it\n"
    "  --target <os>      windows, linux or bsd (object format)\n"
    "  --list-functions   names of all built-in functions\n"
    "  --version, --help\n";

static void list_functions(void) {
    const CldEntry *tables[] = { gc_functions, std_functions };
    int i;
    const CldEntry *e;
    for (i = 0; builtins[i].name; i++) puts(builtins[i].name);
    for (i = 0; i < 2; i++) for (e = tables[i]; e->name; e++) puts(e->name);
    puts("(plus the network, HTTP, JSON, UI, graphics, crypto and file modules)");
}

#ifdef _WIN32
static const char *base_name(const char *p) {
    const char *b = p;
    for (; *p; p++) if (*p == '/' || *p == '\\') b = p + 1;
    return b;
}
#endif

/* runs a program without a shell; returns its exit code */
static int run_program(char **args) {
#ifdef _WIN32
    static char quoted[64][4200];
    const char *q[64];
    int i;
    for (i = 0; args[i] && i < 63; i++) {
        snprintf(quoted[i], sizeof quoted[i], strchr(args[i], ' ') ? "\"%s\"" : "%s", args[i]);
        q[i] = quoted[i];
    }
    q[i] = 0;
    return (int)_spawnvp(_P_WAIT, args[0], q);
#else
    int status = 0;
    pid_t pid;
    fflush(stdout);
    pid = fork();
    if (pid == 0) { execvp(args[0], args); _exit(127); }
    if (pid < 0 || waitpid(pid, &status, 0) < 0) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
#endif
}

/* ---------------------------------------------------------- programs */
/* file = clouderc | header | code | rodata | relocations | names | trailer */

#define MAGIC 0x31304E4942444C43ULL               /* "CLDBIN01" */
typedef struct { uint64_t magic, text, rodata, relocs, externs, start; } Header;
typedef struct { uint32_t at, sym, addend; } Stored;
typedef struct { uint64_t size, magic; } Trailer;

#define H(f) { #f, (void (*)(void))f }
static const struct { const char *name; void (*fn)(void); } helpers[] = {
    H(rt_line), H(rt_at), H(rt_die), H(rt_setup), H(rt_need_int), H(rt_bin), H(rt_neg), H(rt_not),
    H(rt_cmp), H(rt_index), H(rt_bnot), H(rt_in), H(rt_iter), H(rt_new_array), H(rt_push_item),
    H(rt_step), H(rt_store), H(rt_load_global), H(rt_check_global), H(rt_store_global),
    H(rt_def_global), H(rt_push_arg), H(rt_param), H(rt_drop_args), H(rt_builtin), H(rt_ext),
    H(rt_enter), H(rt_enter_main), H(rt_set_ret), H(rt_leave), { 0, 0 }
};

#ifndef _WIN32
/* finds argv0 the way the shell did: a name without '/' is searched in PATH */
static FILE *open_from_argv0(const char *argv0) {
    char path[4096];
    const char *dir, *end;
    struct stat st;
    if (!argv0 || !*argv0) return 0;
    if (strchr(argv0, '/')) return fopen(argv0, "rb");
    for (dir = getenv("PATH"); dir; dir = *end ? end + 1 : 0) {
        int n;
        end = strchr(dir, ':');
        if (!end) end = dir + strlen(dir);
        n = snprintf(path, sizeof path, "%.*s/%s", end > dir ? (int)(end - dir) : 1,
                     end > dir ? dir : ".", argv0);
        if (n > 0 && (size_t)n < sizeof path && !access(path, X_OK) &&
            !stat(path, &st) && S_ISREG(st.st_mode)) return fopen(path, "rb");
    }
    return 0;
}
#endif

static FILE *open_self(const char *argv0) {
#ifdef _WIN32
    char path[4096];
    DWORD n = GetModuleFileNameA(0, path, sizeof path);
    if (!n || n >= sizeof path) return 0;
    (void)argv0;
    return fopen(path, "rb");
#else
    FILE *f = 0;
#if defined(__FreeBSD__) || defined(__DragonFly__) || defined(__NetBSD__)
    /* /proc is usually not mounted on BSD: ask the kernel */
    char path[4096];
    size_t size = sizeof path;
#ifdef __NetBSD__
    int name[4] = { CTL_KERN, KERN_PROC_ARGS, -1, KERN_PROC_PATHNAME };
#else
    int name[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PATHNAME, -1 };
#endif
    if (!sysctl(name, 4, path, &size, 0, 0)) f = fopen(path, "rb");
#elif defined(__linux__) && !defined(CLD_NO_PROC)
    f = fopen("/proc/self/exe", "rb");
#endif
    /* OpenBSD has no way to ask; also the fallback for the others */
    return f ? f : open_from_argv0(argv0);
#endif
}

static void broken(void) { fputs("clouder: the program file is damaged\n", stderr); exit(1); }

/* if this file carries a program, run it and do not return */
static void run_embedded(const char *argv0) {
    FILE *f = open_self(argv0);
    Trailer t;
    Header h;
    unsigned char *payload, *code, *thunks, *data;
    const Stored *reloc;
    const char *name;
    size_t text_room, total, i;
    if (!f) return;
    if (fseek(f, -(long)sizeof t, SEEK_END) || fread(&t, sizeof t, 1, f) != 1 || t.magic != MAGIC) { fclose(f); return; }
    if (t.size < sizeof h || t.size > (1u << 28) || fseek(f, -(long)(sizeof t + t.size), SEEK_END)) broken();
    payload = malloc((size_t)t.size + 1);
    if (!payload || fread(payload, 1, (size_t)t.size, f) != t.size) broken();
    payload[t.size] = 0;
    fclose(f);
    memcpy(&h, payload, sizeof h);
    if (h.magic != MAGIC || h.text + h.rodata + h.relocs * sizeof *reloc + sizeof h > t.size || h.externs > 128) broken();

    text_room = ((size_t)h.text + 15) & ~(size_t)15;
    total = text_room + (size_t)h.externs * 16 + (size_t)h.rodata + 1;
#ifdef _WIN32
    code = VirtualAlloc(0, total, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!code) broken();
#else
    code = mmap(0, total, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (code == MAP_FAILED) broken();
#endif
    thunks = code + text_room;
    data = thunks + h.externs * 16;
    memcpy(code, payload + sizeof h, (size_t)h.text);
    memcpy(data, payload + sizeof h + h.text, (size_t)h.rodata);
    reloc = (const Stored *)(payload + sizeof h + h.text + h.rodata);
    name = (const char *)(reloc + h.relocs);

    for (i = 0; i < h.externs; i++) {                 /* jmp [rip+0]; address */
        unsigned char *p = thunks + i * 16;
        uint64_t to;
        int k;
        if (name >= (const char *)payload + t.size) broken();
        for (k = 0; helpers[k].name && strcmp(helpers[k].name, name); k++) {}
        if (!helpers[k].name) broken();
        to = (uint64_t)(uintptr_t)helpers[k].fn;
        memcpy(p, "\xFF\x25\0\0\0\0", 6);
        memcpy(p + 6, &to, 8);
        name += strlen(name) + 1;
    }
    for (i = 0; i < h.relocs; i++) {
        Stored r;
        unsigned char *target;
        int32_t rel;
        memcpy(&r, reloc + i, sizeof r);
        if (r.at + 4ULL > h.text || r.sym > h.externs) broken();
        target = r.sym ? thunks + (r.sym - 1) * 16 : data + r.addend;
        rel = (int32_t)(target - (code + r.at + 4));
        memcpy(code + r.at, &rel, 4);
    }
#ifdef _WIN32
    {
        DWORD old;
        if (!VirtualProtect(code, text_room + h.externs * 16, PAGE_EXECUTE_READ, &old)) broken();
        FlushInstructionCache(GetCurrentProcess(), code, total);
    }
#else
    {   /* code pages become read-only and executable */
        size_t page = (size_t)sysconf(_SC_PAGESIZE);
        size_t exec = (text_room + (size_t)h.externs * 16 + page - 1) & ~(page - 1);
        if (mprotect(code, exec < total ? exec : total, PROT_READ | PROT_EXEC)) broken();
    }
#endif
    i = (size_t)h.start;
    free(payload);
    exit(cld_start((Program)(uintptr_t)(code + i)));
}

/* writes runtime + program; returns 0 on success */
static int write_program(const char *argv0, const char *runtime, const char *output) {
    static char temp[4200];
    char chunk[65536];
    Buf p = {0};
    Header h;
    Trailer t;
    FILE *in, *out;
    size_t n, i, ro_at;
    int ok = 1;
    in = runtime ? fopen(runtime, "rb") : open_self(argv0);
    if (!in) return 1;

    ro_at = rodata.n;
    h.magic = MAGIC; h.text = text_.n; h.rodata = ro_at; h.relocs = n_relocs;
    h.externs = (uint64_t)n_externs; h.start = program_start;
    put(&p, &h, sizeof h);
    put(&p, text_.p, text_.n);
    if (rodata.n) put(&p, rodata.p, rodata.n);
    for (i = 0; i < n_relocs; i++) {
        Stored r = { (uint32_t)relocs[i].at, (uint32_t)relocs[i].sym, relocs[i].addend };
        put(&p, &r, sizeof r);
    }
    for (i = 0; i < (size_t)n_externs; i++) put(&p, externs[i], strlen(externs[i]) + 1);
    t.size = p.n; t.magic = MAGIC;

    snprintf(temp, sizeof temp, "%s.tmp", output);
    out = fopen(temp, "wb");
    if (!out) { fclose(in); return 1; }
    while ((n = fread(chunk, 1, sizeof chunk, in)) > 0) if (fwrite(chunk, 1, n, out) != n) { ok = 0; break; }
    ok = ok && !ferror(in) && fwrite(p.p, 1, p.n, out) == p.n && fwrite(&t, sizeof t, 1, out) == 1;
    fclose(in);
    ok = !fclose(out) && ok;
#ifndef _WIN32
    ok = ok && !chmod(temp, 0755);
#endif
    if (ok) { remove(output); ok = !rename(temp, output); }
    if (!ok) remove(temp);
    return !ok;
}

int main(int argc, char **argv) {
    const char *input = 0, *output = 0;
    static char out_default[4096], program[4200];
    const char *runtime = 0;
    const void *table[9];
    volatile char stack_top[64];
    int i, emit_only = 0, windows = 0, host, run = 0, check = 0, werror = 0, show = 0, first_arg = 0;
#ifdef _WIN32
    windows = 1;
#endif
    host = windows;
    char *source;
    FILE *out;

#ifndef _WIN32
    cld_argc = argc;                    /* for args() */
    cld_argv = argv;
#endif
    run_embedded(argv[0]);              /* a compiled program stops here */
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-o") && i + 1 < argc) output = argv[++i];
        else if (!strcmp(argv[i], "-c")) emit_only = 1;
        else if (!strcmp(argv[i], "--target") && i + 1 < argc) { windows = !strcmp(argv[++i], "windows"); }
        else if (!strcmp(argv[i], "--runtime") && i + 1 < argc) runtime = argv[++i];
        else if (!strcmp(argv[i], "--help")) { fputs(usage, stdout); return 0; }
        else if (!strcmp(argv[i], "--version")) { puts("clouderc " CLD_VERSION); return 0; }
        else if (!strcmp(argv[i], "--list-functions")) { list_functions(); return 0; }
        else if (!strcmp(argv[i], "--run")) run = 1;
        else if (!strcmp(argv[i], "--check")) check = 1;
        else if (!strcmp(argv[i], "--werror")) werror = 1;
        else if (!strcmp(argv[i], "--stats")) show = 1;
        else if (!strcmp(argv[i], "-O0")) optimize = 0;
        else if (!strcmp(argv[i], "-O1")) optimize = 1;
        else if (!strcmp(argv[i], "--")) { first_arg = i + 1; break; }
        else if (argv[i][0] == '-' && argv[i][1]) { fprintf(stderr, "clouderc: unknown option %s\n", argv[i]); return 1; }
        else if (!input) input = argv[i];
        else input = "";
    }
    if (!input || !*input) { fputs(usage, stderr); return 1; }
    if (windows != host && !runtime) emit_only = 1;     /* no runtime for that system: object only */
    if (run && emit_only) { fprintf(stderr, "clouderc: --run needs a program, not only an object file\n"); return 1; }
    if (!output) {
        const char *base = strrchr(input, '/');
#ifdef _WIN32
        if (strrchr(input, '\\') > base) base = strrchr(input, '\\');
#endif
        char *dot;
        snprintf(out_default, sizeof out_default - 8, "%s", base ? base + 1 : input);
        dot = strrchr(out_default, '.');
        if (dot && dot != out_default) *dot = 0; else strcat(out_default, ".out");
        if (emit_only) strcat(out_default, windows ? ".obj" : ".o");
#ifdef _WIN32
        else strcat(out_default, ".exe");
#endif
        output = out_default;
    }
    if (!strcmp(output, input)) { fprintf(stderr, "clouderc: output would overwrite the source\n"); return 1; }

    table[0] = v_val;    table[1] = &var_top;
    table[2] = arg_val;  table[3] = &arg_sp;
    table[4] = &ret;     table[5] = &ext_result;
    table[6] = tok_val;  table[7] = &tok_count;
    table[8] = imports;
    stack_top[0] = 0;
    cld_gc_init(table, (char *)stack_top + sizeof stack_top);

    cld_exe_path = argv[0];
    cld_cur_file = input;
    source = load_source(input);
    lexing = 1;
    tokenize(source);
    add_token(T_EOF, 0);
    lexing = 0;
    scan_funcs();

    gen_program();
    if (werror && n_warnings) { fprintf(stderr, "clouderc: %d warning(s) treated as errors\n", n_warnings); return 1; }
    if (show)
        fprintf(stderr, "code %zu bytes, data %zu bytes; folded %d, immediate %d, direct %d, "
                "fused branches %d, inlined %d, constant tests %d\n", text_.n, rodata.n, stats.folded,
                stats.immediate, stats.direct, stats.fused, stats.inlined, stats.branches);
    if (check) return 0;
    if (emit_only) {
        Buf object = {0};
        if (windows) write_coff(&object); else write_elf(&object);
        out = fopen(output, "wb");
        if (!out || fwrite(object.p, 1, object.n, out) != object.n || fclose(out)) {
            fprintf(stderr, "clouderc: cannot write %s\n", output);
            return 1;
        }
        return 0;
    }
    snprintf(program, sizeof program, "%s", output);
#ifdef _WIN32
    if (!strchr(base_name(program), '.')) strcat(program, ".exe");
#endif
    if (write_program(argv[0], runtime, program)) {
        fprintf(stderr, "clouderc: cannot write %s\n", program);
        return 1;
    }
    if (run) {
        static char path[4200];
        char **args = calloc((size_t)argc + 2, sizeof *args);
        int n = 0;
        snprintf(path, sizeof path, "%s%s", strchr(program, '/') || strchr(program, '\\') ? "" : "./", program);
        args[n++] = path;
        if (first_arg) for (i = first_arg; i < argc; i++) args[n++] = argv[i];
        return run_program(args);
    }
    return 0;
}
