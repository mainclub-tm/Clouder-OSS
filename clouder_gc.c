/* clouder_gc.c - memory manager of Clouder: a fast slab allocator
 * with a conservative mark and sweep garbage collector.
 *
 * Roots: the machine stack and registers, the variable and argument arrays of
 * clouder.asm, token literals, and static tables registered by C modules.
 * A word that points anywhere inside a block keeps the block alive.
 */
#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include "clouder_ext.h"

#define CHUNK 65536
#define CLASSES 16
#ifndef CLD_GC_MIN                  /* collect after this many new bytes at least */
#define CLD_GC_MIN ((size_t)16 << 20)
#endif
#ifndef CLD_GC_GROW                 /* next collection after live * GROW new bytes */
#define CLD_GC_GROW 2
#endif
static const unsigned class_size[CLASSES] =
    { 16, 32, 48, 64, 96, 128, 192, 256, 384, 512, 768, 1024, 1536, 2048, 3072, 4096 };

enum { USED = 1, ATOMIC = 2, MARK = 4 };   /* slot flags; ATOMIC: no pointers inside */

typedef struct Chunk {
    char *base;
    size_t slot, count;             /* large blocks: count == 1 */
    int cls;                        /* -1 for a large block */
    size_t used;
    unsigned char *flags;
} Chunk;

static Chunk **chunks;              /* sorted by base address */
static size_t n_chunks, cap_chunks;
static void *free_list[CLASSES];
static char **mark_stack;
static size_t mark_n, mark_cap;

static size_t live_bytes, since_gc, threshold = CLD_GC_MIN, runs, heap_bytes;

/* roots given by the interpreter */
static const i64 *r_vars, *r_var_top, *r_args, *r_arg_sp, *r_ret, *r_ext, *r_toks, *r_imports;
static const int *r_tok_count;
static char *stack_base;

#define MAX_ROOTS 8
static struct { const void *p; size_t n; } roots[MAX_ROOTS];
static int n_roots;

void cld_gc_root(const void *p, size_t bytes) {
    int i;
    for (i = 0; i < n_roots; i++) if (roots[i].p == p) return;
    if (n_roots < MAX_ROOTS) { roots[n_roots].p = p; roots[n_roots].n = bytes; n_roots++; }
}

/* called once by clouder.asm; table[] holds addresses of its data */
void CLD_ABI cld_gc_init(const void *const *table, void *stack) {
    r_vars = table[0];  r_var_top = table[1];
    r_args = table[2];  r_arg_sp = table[3];
    r_ret = table[4];   r_ext = table[5];
    r_toks = table[6];  r_tok_count = table[7];
    r_imports = table[8];
    stack_base = stack;
}

/* ---------------------------------------------------------- chunks */

static void *sys_zero(size_t n) {
    void *p = calloc(1, n);
    if (!p) die("out of memory", 0);
    return p;
}

/* index of the last chunk whose base is <= p, or -1 */
static ptrdiff_t chunk_below(const char *p) {
    ptrdiff_t lo = 0, hi = (ptrdiff_t)n_chunks - 1;
    while (lo <= hi) {
        ptrdiff_t mid = (lo + hi) / 2;
        if (chunks[mid]->base <= p) lo = mid + 1; else hi = mid - 1;
    }
    return hi;
}

static Chunk *find_chunk(const char *p) {
    ptrdiff_t i;
    Chunk *c;
    if (!n_chunks || p < chunks[0]->base) return 0;
    i = chunk_below(p);
    c = chunks[i];
    return p < c->base + c->slot * c->count ? c : 0;
}

static Chunk *new_chunk(size_t slot, size_t count, int cls) {
    Chunk *c = sys_zero(sizeof *c);
    ptrdiff_t at;
    c->base = sys_zero(slot * count);
    c->slot = slot; c->count = count; c->cls = cls;
    c->flags = sys_zero(count);
    if (n_chunks == cap_chunks) {
        Chunk **bigger;
        cap_chunks = cap_chunks ? cap_chunks * 2 : 256;
        bigger = realloc(chunks, cap_chunks * sizeof *chunks);
        if (!bigger) die("out of memory", 0);
        chunks = bigger;
    }
    at = n_chunks ? chunk_below(c->base) + 1 : 0;
    memmove(chunks + at + 1, chunks + at, (n_chunks - at) * sizeof *chunks);
    chunks[at] = c;
    n_chunks++;
    heap_bytes += slot * count;
    return c;
}

static void release_chunk(Chunk *c) {
    heap_bytes -= c->slot * c->count;
    free(c->base);
    free(c->flags);
    free(c);
}

/* ---------------------------------------------------------- marking */

static void mark_word(uintptr_t word) {
    const char *p = (const char *)word;
    Chunk *c = find_chunk(p);
    size_t i;
    if (!c) return;
    i = (size_t)(p - c->base) / c->slot;
    if ((c->flags[i] & (USED | MARK)) != USED) return;
    c->flags[i] |= MARK;
    if (c->flags[i] & ATOMIC) return;
    if (mark_n == mark_cap) {
        char **bigger;
        mark_cap = mark_cap ? mark_cap * 2 : 1024;
        bigger = realloc(mark_stack, mark_cap * sizeof *mark_stack);
        if (!bigger) die("out of memory", 0);
        mark_stack = bigger;
    }
    mark_stack[mark_n++] = c->base + i * c->slot;
}

static void scan(const void *from, const void *to) {
    const uintptr_t *p = (const uintptr_t *)(((uintptr_t)from + 7) & ~(uintptr_t)7);
    for (; (const char *)(p + 1) <= (const char *)to; p++) mark_word(*p);
}

static void drain(void) {
    while (mark_n) {
        char *p = mark_stack[--mark_n];
        Chunk *c = find_chunk(p);
        scan(p, p + c->slot);
    }
}

static void sweep(void) {
    size_t i, j, kept = 0;
    int k;
    for (k = 0; k < CLASSES; k++) free_list[k] = 0;
    live_bytes = 0;
    for (i = 0; i < n_chunks; i++) {
        Chunk *c = chunks[i];
        c->used = 0;
        for (j = 0; j < c->count; j++) {
            if (c->flags[j] & MARK) { c->flags[j] &= ~MARK; c->used++; }
            else c->flags[j] = 0;
        }
        live_bytes += c->used * c->slot;
        if (!c->used) { release_chunk(c); continue; }
        if (c->cls >= 0)
            for (j = c->count; j-- > 0; )
                if (!c->flags[j]) {
                    void *slot = c->base + j * c->slot;
                    *(void **)slot = free_list[c->cls];
                    free_list[c->cls] = slot;
                }
        chunks[kept++] = c;
    }
    n_chunks = kept;
}

#if defined(_MSC_VER)
__declspec(noinline)
#else
__attribute__((noinline))
#endif
static void mark_stack_and_roots(void) {
    jmp_buf regs;                   /* callee saved registers land here */
    volatile char here = 0;
    int i;
    setjmp(regs);
    scan(&regs, (char *)&regs + sizeof regs);
    scan((const void *)&here, stack_base);
    scan(r_vars, r_vars + *r_var_top);
    scan(r_args, r_args + *r_arg_sp);
    scan(r_ret, r_ret + 1);
    scan(r_ext, r_ext + 2);
    scan(r_toks, r_toks + *r_tok_count + 1);
    scan(r_imports, r_imports + 64);
    for (i = 0; i < n_roots; i++) scan(roots[i].p, (const char *)roots[i].p + roots[i].n);
}

void cld_gc(void) {
    if (!stack_base) return;
#if !defined(_MSC_VER)
    __builtin_unwind_init();        /* spill every callee saved register */
#endif
    mark_stack_and_roots();
    drain();
    sweep();
    runs++;
    since_gc = 0;
    threshold = live_bytes * CLD_GC_GROW > CLD_GC_MIN ? live_bytes * CLD_GC_GROW : CLD_GC_MIN;
}

/* ---------------------------------------------------------- allocation */

static void *take(size_t n, int atomic) {
    int k = 0;
    char *p;
    Chunk *c;
    size_t i;
    if (!n) n = 1;
    if (n > (size_t)1 << 40) die("out of memory", 0);
    if (since_gc >= threshold) cld_gc();
    if (n > class_size[CLASSES - 1]) {
        size_t size = (n + 15) & ~(size_t)15;
        c = new_chunk(size, 1, -1);
        c->flags[0] = (unsigned char)(USED | (atomic ? ATOMIC : 0));
        since_gc += size;
        return c->base;
    }
    while (class_size[k] < n) k++;
    if (!free_list[k]) {
        c = new_chunk(class_size[k], CHUNK / class_size[k], k);
        for (i = c->count; i-- > 0; ) {
            void *slot = c->base + i * c->slot;
            *(void **)slot = free_list[k];
            free_list[k] = slot;
        }
    }
    p = free_list[k];
    free_list[k] = *(void **)p;
    memset(p, 0, class_size[k]);
    c = find_chunk(p);
    c->flags[(p - c->base) / c->slot] = (unsigned char)(USED | (atomic ? ATOMIC : 0));
    since_gc += class_size[k];
    return p;
}

void *CLD_ABI cld_alloc(size_t n) { return take(n, 0); }
void *CLD_ABI cld_alloc_atomic(size_t n) { return take(n, 1); }

/* give a temporary block back right away */
void cld_free(void *p) {
    Chunk *c = find_chunk(p);
    size_t i;
    if (!c) return;
    i = (size_t)((char *)p - c->base) / c->slot;
    if (c->base + i * c->slot != p || !(c->flags[i] & USED)) return;
    c->flags[i] = 0;
    if (c->cls >= 0) {
        *(void **)p = free_list[c->cls];
        free_list[c->cls] = p;
    } else {
        ptrdiff_t at = chunk_below(c->base);
        memmove(chunks + at, chunks + at + 1, (n_chunks - at - 1) * sizeof *chunks);
        n_chunks--;
        release_chunk(c);
    }
}

/* ---------------------------------------------------------- interned names */
/* equal identifiers share one pointer, so the interpreter compares addresses */

static char **names;
static size_t names_n, names_cap;

static size_t hash(const char *s) {
    size_t h = 1469598103934665603ULL;
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 1099511628211ULL;
    return h;
}

char *CLD_ABI cld_intern(char *s) {
    size_t i;
    if (names_n * 2 >= names_cap) {
        size_t cap = names_cap ? names_cap * 2 : 1024, j;
        char **bigger = sys_zero(cap * sizeof *bigger);
        for (j = 0; j < names_cap; j++)
            if (names[j]) {
                i = hash(names[j]) & (cap - 1);
                while (bigger[i]) i = (i + 1) & (cap - 1);
                bigger[i] = names[j];
            }
        free(names);
        names = bigger;
        names_cap = cap;
    }
    i = hash(s) & (names_cap - 1);
    while (names[i]) {
        if (strcmp(names[i], s) == 0) return names[i];
        i = (i + 1) & (names_cap - 1);
    }
    /* a permanent copy outside of the collected heap */
    names[i] = sys_zero(strlen(s) + 1);
    strcpy(names[i], s);
    names_n++;
    return names[i];
}

/* ---------------------------------------------------------- script functions */

FN(f_gc) {
    (void)argc; (void)v; (void)t;
    cld_gc();
    ret_int(out, (i64)live_bytes);
}
FN(f_mem_used) { (void)argc; (void)v; (void)t; ret_int(out, (i64)heap_bytes); }
FN(f_gc_runs) { (void)argc; (void)v; (void)t; ret_int(out, (i64)runs); }

const CldEntry gc_functions[] = {
    { "gc", f_gc, 0, 0 },               /* collect now -> live bytes */
    { "mem_used", f_mem_used, 0, 0 },   /* bytes the heap holds */
    { "gc_runs", f_gc_runs, 0, 0 },
    { 0, 0, 0, 0 }
};
