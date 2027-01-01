/* flowerzzz runtime — plain C, no templates, no destructors, no surprises.
   Every allocation is registered so the leak report is honest. */
#ifndef FZ_RUNTIME_H
#define FZ_RUNTIME_H

#define _POSIX_C_SOURCE 200809L
#include <stdio.h>

/* TinyCC has no __atomic builtins and no <stdatomic.h> memory-order constants.
   Every use below is __ATOMIC_RELAXED on a counter that is already serialised
   by the allocator's mutex, so plain read-modify-write is correct here. Only
   compiled when __TINYC__ is defined, so gcc/clang paths are untouched. */
#if defined(__TINYC__)
#ifndef __ATOMIC_RELAXED
#define __ATOMIC_RELAXED 0
#endif
#ifndef __ATOMIC_ACQUIRE
#define __ATOMIC_ACQUIRE 2
#endif
#ifndef __ATOMIC_RELEASE
#define __ATOMIC_RELEASE 3
#endif
#define __atomic_add_fetch(p, v, m) (*(p) += (v))
#define __atomic_sub_fetch(p, v, m) (*(p) -= (v))
#define __atomic_fetch_add(p, v, m) (*(p) += (v))
#define __atomic_fetch_sub(p, v, m) (*(p) -= (v))
#define __atomic_load_n(p, m)       (*(p))
#define __atomic_store_n(p, v, m)   (*(p) = (v))
#endif
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <sys/wait.h>
#include <ctype.h>
#include <unistd.h>
#include <pthread.h>
#include <stdint.h>
#include <errno.h>
#include <sched.h>
#include <time.h>

/* ---------------- locks ----------------
   stdout is global and touched from more than one thread, so a println from a
   horseback job cannot land in the middle of another one's line.

   The allocation registry used to be one global list under one global lock,
   and untrack() walked the whole list on every free: O(n) per free, O(n^2) to
   build and tear down a program, and every thread queueing behind the same
   mutex. Allocation-heavy code therefore got *slower* with more threads. It
   is now 256 independently-locked buckets chosen by pointer hash, so a free
   walks ~1/256th of the list and threads stop colliding. */
static pthread_mutex_t fz_io_lock  = PTHREAD_MUTEX_INITIALIZER;

/* ---------------- allocation registry ---------------- */

typedef struct FzAlloc { void *ptr; const char *label; struct FzAlloc *next; } FzAlloc;

#define FZ_ALLOC_BUCKETS 256

typedef struct {
    FzAlloc *head;
    pthread_mutex_t lock;
} FzAllocBucket;

static FzAllocBucket fz_buckets[FZ_ALLOC_BUCKETS];
static pthread_once_t fz_buckets_once = PTHREAD_ONCE_INIT;

/* counts are read by the leak report at exit and bumped by every thread in
   between; plain atomics are cheaper than dragging a mutex through the hot
   path just to keep a number honest. */
static long fz_live  = 0;
static long fz_total = 0;

static void fz_buckets_init(void) {
    for (int i = 0; i < FZ_ALLOC_BUCKETS; i++)
        pthread_mutex_init(&fz_buckets[i].lock, NULL);
}

/* Pointers from one arena cluster in the same 256 bytes, so the low bits are
   nearly constant; shift them off and avalanche what is left. */
static FzAllocBucket *fz_bucket_for(void *p) {
    pthread_once(&fz_buckets_once, fz_buckets_init);
    uintptr_t h = (uintptr_t)p >> 4;
    h ^= h >> 17;
    h *= (uintptr_t)0x9E3779B97F4A7C15ull;
    h ^= h >> 29;
    return &fz_buckets[h & (FZ_ALLOC_BUCKETS - 1)];
}

static void fz_oom(void) {
    fprintf(stderr, "flowerzzz: out of memory\n");
    exit(70);
}

static void *fz_alloc(size_t n, const char *label) {
    void *p = calloc(1, n ? n : 1);
    if (!p) fz_oom();
    FzAlloc *a = (FzAlloc *)malloc(sizeof(FzAlloc));
    if (!a) fz_oom();
    a->ptr = p;
    a->label = label;
    FzAllocBucket *b = fz_bucket_for(p);
    pthread_mutex_lock(&b->lock);
    a->next = b->head;
    b->head = a;
    pthread_mutex_unlock(&b->lock);
    __atomic_add_fetch(&fz_live,  1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&fz_total, 1, __ATOMIC_RELAXED);
    return p;
}

/* Detach the node for p from its bucket and return it, or NULL. The node is
   freed by the caller, outside the lock. */
static FzAlloc *fz_untrack_node(void *p) {
    FzAllocBucket *b = fz_bucket_for(p);
    FzAlloc *dead = NULL;
    pthread_mutex_lock(&b->lock);
    for (FzAlloc **pp = &b->head; *pp; pp = &(*pp)->next) {
        if ((*pp)->ptr == p) {
            dead = *pp;
            *pp = dead->next;
            break;
        }
    }
    pthread_mutex_unlock(&b->lock);
    return dead;
}

static void fz_untrack(void *p) {
    if (!p) return;
    FzAlloc *dead = fz_untrack_node(p);
    if (!dead) return;
    free(dead);
    __atomic_sub_fetch(&fz_live, 1, __ATOMIC_RELAXED);
}

/* Is p a block we allocated, and is it still alive? Check only - the block
   stays tracked. Used by the container frees, which have to walk their
   children before letting go of themselves. */
static int fz_is_live(void *p) {
    if (!p) return 0;
    FzAllocBucket *b = fz_bucket_for(p);
    int found = 0;
    pthread_mutex_lock(&b->lock);
    for (FzAlloc *a = b->head; a; a = a->next) {
        if (a->ptr == p) { found = 1; break; }
    }
    pthread_mutex_unlock(&b->lock);
    return found;
}

/* Free p, but only if we still own it. Returns 1 if the block really was
   released, 0 if the pointer was never ours or has already gone.

   This guard is what makes freeing the rows of a nested array safe. `g.push(row)`
   stores a copy, so the container owns its own rows - which means
   `forall r in g { free(r); }` followed by `free(g)` asks for the same blocks
   twice. Before this guard the second request went straight to glibc and
   aborted the process with "free(): invalid pointer". Now the second free is
   a quiet no-op, and fz_live still balances because the first one decremented
   it. */
static int fz_release(void *p) {
    if (!p) return 0;
    FzAlloc *dead = fz_untrack_node(p);
    if (!dead) return 0;
    free(dead);
    __atomic_sub_fetch(&fz_live, 1, __ATOMIC_RELAXED);
    free(p);
    return 1;
}

/* realloc may move the block, and the new address hashes to a different
   bucket, so the node has to be unlinked from one and linked into the other.
   The two locks are never held at the same time - that is the whole point of
   hashing: no thread can be made to wait on a second bucket. */
static void *fz_realloc(void *p, size_t n) {
    void *q = realloc(p, n ? n : 1);
    if (!q) fz_oom();
    if (q != p) {
        FzAlloc *node = fz_untrack_node(p);
        if (node) {
            node->ptr = q;
            FzAllocBucket *b = fz_bucket_for(q);
            pthread_mutex_lock(&b->lock);
            node->next = b->head;
            b->head = node;
            pthread_mutex_unlock(&b->lock);
        }
    }
    return q;
}

static void fz_leak_report(void) {
    fflush(stdout);
    long live = __atomic_load_n(&fz_live, __ATOMIC_RELAXED);
    if (live == 0) return;
    fprintf(stderr, "flowerzzz: %ld leaked allocation(s) - you forgot free():\n", live);
    for (int i = 0; i < FZ_ALLOC_BUCKETS; i++) {
        pthread_mutex_lock(&fz_buckets[i].lock);
        for (FzAlloc *a = fz_buckets[i].head; a; a = a->next)
            fprintf(stderr, "  %s at %p\n", a->label, a->ptr);
        pthread_mutex_unlock(&fz_buckets[i].lock);
    }
}

/* ---------------- runtime aborts ---------------- */

/* ---------------- try / catch ----------------
   A try block pushes a frame; fail(...) or any runtime panic copies the
   message into it and longjmps back. With no frame live the message goes to
   stderr and the process exits 70, exactly as it did before this existed. */
#include <setjmp.h>

typedef struct FzCatch {
    jmp_buf jb;
    struct FzCatch *prev;
    char msg[512];
} FzCatch;

#if defined(__TINYC__)
#define FZ_THREADLOCAL          /* tcc has no __thread storage class */
#else
#define FZ_THREADLOCAL __thread
#endif
static FZ_THREADLOCAL FzCatch *fz_catch_top = NULL;

static void fz_throw(const char *msg, const char *file, int line) {
    if (fz_catch_top) {
        snprintf(fz_catch_top->msg, sizeof fz_catch_top->msg, "%s", msg ? msg : "");
        longjmp(fz_catch_top->jb, 1);
    }
    fflush(stdout);
    fprintf(stderr, "flowerzzz: %s\n  at %s:%d\n", msg ? msg : "", file, line);
    exit(70);
}

static void fz_panic(const char *msg, const char *file, int line) {
    fz_throw(msg, file, line);
}


static int fz_check_index(int i, int len, const char *file, int line) {
    if (i < 0 || i >= len) {
        char b[192];
        snprintf(b, sizeof b, "index %d out of bounds for length %d", i, len);
        fz_panic(b, file, line);
    }
    return i;
}

static int fz_div(int a, int b, const char *file, int line) {
    if (b == 0) fz_panic("division by zero", file, line);
    return a / b;
}

static int fz_mod(int a, int b, const char *file, int line) {
    if (b == 0) fz_panic("modulo by zero", file, line);
    return a % b;
}

/* ---------------- strings ---------------- */

typedef struct FzString {
    char *data;
    int len;
    int owned;
    int cap;    /* bytes allocated at data, not counting the NUL. 0 = exact.
                   Only an owned string is ever grown in place. */
} FzString;

static FzString *fz_str_new(const char *s, int len) {
    FzString *r = (FzString *)fz_alloc(sizeof(FzString), "string");
    char *buf = (char *)fz_alloc((size_t)len + 1, "string.body");
    if (len) memcpy(buf, s, (size_t)len);
    buf[len] = 0;
    r->data = buf;
    r->len = len;
    r->owned = 1;
    r->cap = len;
    return r;
}

static void fz_str_free(FzString *s) {
    if (!s || !s->owned) return;
    char *body = s->data;          /* read it while s is still alive */
    if (!fz_release(s)) return;    /* already freed: a no-op */
    fz_release(body);
}

static FzString *fz_concat_ss(FzString *a, FzString *b) {
    FzString *r = (FzString *)fz_alloc(sizeof(FzString), "string");
    char *buf = (char *)fz_alloc((size_t)a->len + (size_t)b->len + 1, "string.body");
    memcpy(buf, a->data, (size_t)a->len);
    memcpy(buf + a->len, b->data, (size_t)b->len);
    buf[a->len + b->len] = 0;
    r->data = buf;
    r->len = a->len + b->len;
    r->owned = 1;
    r->cap = r->len;
    return r;
}

/* Append b to a, growing a's buffer in place when it owns one with room.
   This is what `s += x` compiles to: the old fz_concat_ss allocated a fresh
   buffer and copied both sides every time, so a loop of N appends was O(N^2).
   With geometric growth it is amortised O(1) per append, which is what makes
   building a string in a loop reasonable. The returned pointer may differ from
   a (a literal or a borrowed string is never written to); callers must rebind. */
static FzString *fz_str_append(FzString *a, FzString *b) {
    int need = a->len + b->len;
    if (a->owned && a->cap >= need) {
        if (b->len) memcpy(a->data + a->len, b->data, (size_t)b->len);
        a->len = need;
        a->data[need] = 0;
        return a;
    }
    int cap = need * 2;
    if (cap < 32) cap = 32;
    char *buf = (char *)fz_alloc((size_t)cap + 1, "string.body");
    if (a->len) memcpy(buf, a->data, (size_t)a->len);
    if (b->len) memcpy(buf + a->len, b->data, (size_t)b->len);
    buf[need] = 0;
    if (a->owned) {
        fz_untrack(a->data);
        free(a->data);
        a->data = buf; a->len = need; a->cap = cap;
        return a;
    }
    FzString *r = (FzString *)fz_alloc(sizeof(FzString), "string");
    r->data = buf; r->len = need; r->owned = 1; r->cap = cap;
    return r;
}

static FzString *fz_str_of_int(int v) {
    char t[32];
    int n = snprintf(t, sizeof t, "%d", v);
    return fz_str_new(t, n);
}

static FzString *fz_str_append_ss(FzString *a, FzString *b) { return fz_str_append(a, b); }
static FzString *fz_str_append_si(FzString *a, int b) { FzString *x = fz_str_of_int(b); FzString *r = fz_str_append(a, x); fz_str_free(x); return r; }
static FzString *fz_str_append_sb(FzString *a, int b) { FzString *x = fz_str_new(b ? "true" : "false", b ? 4 : 5); FzString *r = fz_str_append(a, x); fz_str_free(x); return r; }
static FzString *fz_concat_si(FzString *a, int b) { FzString *x = fz_str_of_int(b); FzString *r = fz_concat_ss(a, x); fz_str_free(x); return r; }
static FzString *fz_concat_is(int a, FzString *b) { FzString *x = fz_str_of_int(a); FzString *r = fz_concat_ss(x, b); fz_str_free(x); return r; }
static FzString *fz_concat_sb(FzString *a, int b) { FzString *x = fz_str_new(b ? "true" : "false", b ? 4 : 5); FzString *r = fz_concat_ss(a, x); fz_str_free(x); return r; }
static FzString *fz_concat_bs(int a, FzString *b) { FzString *x = fz_str_new(a ? "true" : "false", a ? 4 : 5); FzString *r = fz_concat_ss(x, b); fz_str_free(x); return r; }

static int fz_str_eq(FzString *a, FzString *b) {
    return a->len == b->len && (a->len == 0 || memcmp(a->data, b->data, (size_t)a->len) == 0);
}

/* print and println each take the io lock for the whole write, so a line
   produced by a horseback job never lands inside another thread's line. */
static void fz_print_int(int v) {
    pthread_mutex_lock(&fz_io_lock); printf("%d", v); pthread_mutex_unlock(&fz_io_lock);
}
static void fz_print_bool(int v) {
    pthread_mutex_lock(&fz_io_lock); fputs(v ? "true" : "false", stdout);
    pthread_mutex_unlock(&fz_io_lock);
}
static void fz_print_str(FzString *s) {
    if (!s) fz_panic("print() was given a null string", "?", 0);
    pthread_mutex_lock(&fz_io_lock);
    fwrite(s->data, 1, (size_t)s->len, stdout);
    pthread_mutex_unlock(&fz_io_lock);
}

/* ---------------- arrays ---------------- */

typedef struct FzIntArr { int rc; int *d; int len; int cap; } FzIntArr;
typedef struct FzBoolArr { int rc; int *d; int len; int cap; } FzBoolArr;
typedef struct FzStrArr { int rc; FzString **d; int len; int cap; } FzStrArr;

static FzIntArr *fz_intarr_new(void) {
    FzIntArr *a = (FzIntArr *)fz_alloc(sizeof(FzIntArr), "int[]");
    a->cap = 4; a->len = 0;
    a->d = (int *)fz_alloc(sizeof(int) * 4, "int[].body");
        a->rc = 1;
    return a;
}
static void fz_intarr_push(FzIntArr *a, int v) {
    if (a->len == a->cap) { a->cap *= 2; a->d = (int *)fz_realloc(a->d, sizeof(int) * (size_t)a->cap); }
    a->d[a->len++] = v;
}
static int fz_intarr_pop(FzIntArr *a) {
    if (a->len == 0) fz_panic("pop() from an empty int[]", "?", 0);
    return a->d[--a->len];
}
static void fz_intarr_free(FzIntArr *a) {
    if (!a) return;   /* refcounted: only the last owner frees */
    if (__atomic_sub_fetch(&a->rc, 1, __ATOMIC_ACQ_REL) > 0) return;
    int *d = a->d;
    if (!fz_release(a)) return;   /* already freed: a no-op */
    fz_release(d);
}

static FzBoolArr *fz_boolarr_new(void) {
    FzBoolArr *a = (FzBoolArr *)fz_alloc(sizeof(FzBoolArr), "bool[]");
    a->cap = 4; a->len = 0;
    a->d = (int *)fz_alloc(sizeof(int) * 4, "bool[].body");
        a->rc = 1;
    return a;
}
static void fz_boolarr_push(FzBoolArr *a, int v) {
    if (a->len == a->cap) { a->cap *= 2; a->d = (int *)fz_realloc(a->d, sizeof(int) * (size_t)a->cap); }
    a->d[a->len++] = v;
}
static int fz_boolarr_pop(FzBoolArr *a) {
    if (a->len == 0) fz_panic("pop() from an empty bool[]", "?", 0);
    return a->d[--a->len];
}
static void fz_boolarr_free(FzBoolArr *a) {
    if (!a) return;   /* refcounted: only the last owner frees */
    if (__atomic_sub_fetch(&a->rc, 1, __ATOMIC_ACQ_REL) > 0) return;
    int *d = a->d;
    if (!fz_release(a)) return;   /* already freed: a no-op */
    fz_release(d);
}

static FzStrArr *fz_strarr_new(void) {
    FzStrArr *a = (FzStrArr *)fz_alloc(sizeof(FzStrArr), "string[]");
    a->cap = 4; a->len = 0;
    a->d = (FzString **)fz_alloc(sizeof(FzString *) * 4, "string[].body");
        a->rc = 1;
    return a;
}
static void fz_strarr_push(FzStrArr *a, FzString *v) {
    if (a->len == a->cap) { a->cap *= 2; a->d = (FzString **)fz_realloc(a->d, sizeof(FzString *) * (size_t)a->cap); }
    a->d[a->len++] = v;
}
static FzString *fz_strarr_pop(FzStrArr *a) {
    if (a->len == 0) fz_panic("pop() from an empty string[]", "?", 0);
    return a->d[--a->len];
}
static void fz_strarr_free(FzStrArr *a) {
    if (!a || !fz_is_live(a)) return;   /* refcounted: only the last owner frees */
    if (__atomic_sub_fetch(&a->rc, 1, __ATOMIC_ACQ_REL) > 0) return;   /* already freed: a no-op */
    for (int i = 0; i < a->len; i++) fz_str_free(a->d[i]);
    FzString **d = a->d;
    fz_release(a);
    fz_release(d);
}

/* --- process arguments ------------------------------------------------ */
static int fz_argc = 0;
static char **fz_argv = NULL;
static void fz_set_args(int c, char **v) { fz_argc = c; fz_argv = v; }
static FzStrArr *fz_args(void) {
    FzStrArr *a = fz_strarr_new();
    for (int i = 1; i < fz_argc; i++)          /* skip argv[0] = program name */
        fz_strarr_push(a, fz_str_new(fz_argv[i], (int)strlen(fz_argv[i])));
    return a;
}

static FzIntArr *fz_range(int lo, int hi) {
    FzIntArr *r = fz_intarr_new();
    for (int i = lo; i < hi; i++) fz_intarr_push(r, i);
    return r;
}

/* range(lo, hi, step): step may be negative to count down; 0 is an error */
static FzIntArr *fz_range3(int lo, int hi, int step, const char *f, int ln) {
    if (step == 0) fz_panic("range step cannot be 0", f, ln);
    FzIntArr *r = fz_intarr_new();
    if (step > 0) { for (int i = lo; i < hi; i += step) fz_intarr_push(r, i); }
    else          { for (int i = lo; i > hi; i += step) fz_intarr_push(r, i); }
    return r;
}


/* ---------------- string procedures ---------------- */

static FzString *fz_str_of_bool(int v) { return fz_str_new(v ? "true" : "false", v ? 4 : 5); }
static FzString *fz_str_copy(FzString *s) { return fz_str_new(s->data, s->len); }

/* raw byte view: base64, hashing and binary formats work on bytes, not
   characters, so these return the underlying unsigned char as an int. */
static int fz_str_byte_at(FzString *s, int i, const char *file, int line) {
    if (i < 0 || i >= s->len) {
        char b[160];
        snprintf(b, sizeof b, "byte index %d out of bounds for length %d", i, s->len);
        fz_panic(b, file, line);
    }
    return (unsigned char)s->data[i];
}
static FzIntArr *fz_str_bytes(FzString *s) {
    FzIntArr *a = fz_intarr_new();
    for (int i = 0; i < s->len; i++) fz_intarr_push(a, (unsigned char)s->data[i]);
    return a;
}
static FzString *fz_str_of_byte(int v) {
    char c = (char)(v & 0xff);
    return fz_str_new(&c, 1);
}

static FzString *fz_str_char(FzString *s, int i, const char *file, int line) {
    if (i < 0 || i >= s->len) {
        char b[160];
        snprintf(b, sizeof b, "string index %d out of bounds for length %d", i, s->len);
        fz_panic(b, file, line);
    }
    return fz_str_new(s->data + i, 1);
}

static FzString *fz_str_sub(FzString *s, int a, int b, const char *file, int line) {
    if (a < 0 || b < a || b > s->len) {
        char buf[192];
        snprintf(buf, sizeof buf, "substr(%d, %d) out of bounds for length %d", a, b, s->len);
        fz_panic(buf, file, line);
    }
    return fz_str_new(s->data + a, b - a);
}

static int fz_str_find(FzString *s, FzString *n) {
    if (n->len == 0) return 0;
    for (int i = 0; i + n->len <= s->len; i++)
        if (memcmp(s->data + i, n->data, (size_t)n->len) == 0) return i;
    return -1;
}

static int fz_str_has(FzString *s, FzString *n) { return fz_str_find(s, n) >= 0; }

static int fz_str_starts(FzString *s, FzString *n) {
    return n->len <= s->len && (n->len == 0 || memcmp(s->data, n->data, (size_t)n->len) == 0);
}

static int fz_str_ends(FzString *s, FzString *n) {
    return n->len <= s->len &&
           (n->len == 0 || memcmp(s->data + s->len - n->len, n->data, (size_t)n->len) == 0);
}

static FzString *fz_str_case(FzString *s, int up) {
    FzString *r = fz_str_new(s->data, s->len);
    for (int i = 0; i < r->len; i++) {
        unsigned char c = (unsigned char)r->data[i];
        r->data[i] = (char)(up ? toupper(c) : tolower(c));
    }
    return r;
}

static FzString *fz_str_trim(FzString *s) {
    int a = 0, b = s->len;
    while (a < b && isspace((unsigned char)s->data[a])) a++;
    while (b > a && isspace((unsigned char)s->data[b - 1])) b--;
    return fz_str_new(s->data + a, b - a);
}

static FzString *fz_str_repeat(FzString *s, int n, const char *file, int line) {
    if (n < 0) fz_panic("repeat() needs a count of zero or more", file, line);
    int len = s->len * n;
    FzString *r = (FzString *)fz_alloc(sizeof(FzString), "string");
    char *buf = (char *)fz_alloc((size_t)len + 1, "string.body");
    for (int i = 0; i < n; i++) memcpy(buf + (size_t)i * (size_t)s->len, s->data, (size_t)s->len);
    buf[len] = 0;
    r->data = buf; r->len = len; r->owned = 1;
    return r;
}

static int fz_str_to_int(FzString *s, const char *file, int line) {
    char b[64];
    if (s->len >= (int)sizeof b) fz_panic("this string is too long to be an int", file, line);
    memcpy(b, s->data, (size_t)s->len);
    b[s->len] = 0;
    char *end = b;
    long v = strtol(b, &end, 10);
    /* strtol already skips leading blanks; trailing blanks are ours to skip,
       so "  -12  " parses instead of being called a non-number */
    while (*end && isspace((unsigned char)*end)) end++;
    if (end == b || *end != 0) {
        char m[192];
        snprintf(m, sizeof m, "'%s' is not an int", b);
        fz_panic(m, file, line);
    }
    return (int)v;
}

/* ---------------- more array procedures ---------------- */

static void fz_intarr_insert(FzIntArr *a, int i, int v, const char *f, int ln) {
    if (i < 0 || i > a->len) {
        char b[128]; snprintf(b, sizeof b, "insert index %d out of bounds for length %d", i, a->len);
        fz_panic(b, f, ln);
    }
    if (a->len == a->cap) { a->cap *= 2; a->d = (int *)fz_realloc(a->d, sizeof(int) * (size_t)a->cap); }
    for (int j = a->len; j > i; j--) a->d[j] = a->d[j - 1];
    a->d[i] = v; a->len++;
}
static int fz_intarr_remove(FzIntArr *a, int i, const char *f, int ln) {
    if (i < 0 || i >= a->len) {
        char b[128]; snprintf(b, sizeof b, "remove index %d out of bounds for length %d", i, a->len);
        fz_panic(b, f, ln);
    }
    int v = a->d[i];
    for (int j = i; j + 1 < a->len; j++) a->d[j] = a->d[j + 1];
    a->len--; return v;
}
static void fz_intarr_clear(FzIntArr *a) { a->len = 0; }
static void fz_intarr_reverse(FzIntArr *a) {
    for (int i = 0, j = a->len - 1; i < j; i++, j--) { int t = a->d[i]; a->d[i] = a->d[j]; a->d[j] = t; }
}
static int fz_intarr_has(FzIntArr *a, int v) {
    for (int i = 0; i < a->len; i++) if (a->d[i] == v) return 1;
    return 0;
}
static int fz_intarr_find(FzIntArr *a, int v) {
    for (int i = 0; i < a->len; i++) if (a->d[i] == v) return i;
    return -1;
}
static void fz_intarr_sort(FzIntArr *a) {
    for (int i = 1; i < a->len; i++) {
        int v = a->d[i], j = i - 1;
        while (j >= 0 && a->d[j] > v) { a->d[j + 1] = a->d[j]; j--; }
        a->d[j + 1] = v;
    }
}

static void fz_boolarr_insert(FzBoolArr *a, int i, int v, const char *f, int ln) {
    if (i < 0 || i > a->len) {
        char b[128]; snprintf(b, sizeof b, "insert index %d out of bounds for length %d", i, a->len);
        fz_panic(b, f, ln);
    }
    if (a->len == a->cap) { a->cap *= 2; a->d = (int *)fz_realloc(a->d, sizeof(int) * (size_t)a->cap); }
    for (int j = a->len; j > i; j--) a->d[j] = a->d[j - 1];
    a->d[i] = v; a->len++;
}
static int fz_boolarr_remove(FzBoolArr *a, int i, const char *f, int ln) {
    if (i < 0 || i >= a->len) {
        char b[128]; snprintf(b, sizeof b, "remove index %d out of bounds for length %d", i, a->len);
        fz_panic(b, f, ln);
    }
    int v = a->d[i];
    for (int j = i; j + 1 < a->len; j++) a->d[j] = a->d[j + 1];
    a->len--; return v;
}
static void fz_boolarr_clear(FzBoolArr *a) { a->len = 0; }
static void fz_boolarr_reverse(FzBoolArr *a) {
    for (int i = 0, j = a->len - 1; i < j; i++, j--) { int t = a->d[i]; a->d[i] = a->d[j]; a->d[j] = t; }
}
static int fz_boolarr_has(FzBoolArr *a, int v) {
    for (int i = 0; i < a->len; i++) if (a->d[i] == v) return 1;
    return 0;
}
static int fz_boolarr_find(FzBoolArr *a, int v) {
    for (int i = 0; i < a->len; i++) if (a->d[i] == v) return i;
    return -1;
}

static void fz_strarr_insert(FzStrArr *a, int i, FzString *v, const char *f, int ln) {
    if (i < 0 || i > a->len) {
        char b[128]; snprintf(b, sizeof b, "insert index %d out of bounds for length %d", i, a->len);
        fz_panic(b, f, ln);
    }
    if (a->len == a->cap) { a->cap *= 2; a->d = (FzString **)fz_realloc(a->d, sizeof(FzString *) * (size_t)a->cap); }
    for (int j = a->len; j > i; j--) a->d[j] = a->d[j - 1];
    a->d[i] = v; a->len++;
}
static FzString *fz_strarr_remove(FzStrArr *a, int i, const char *f, int ln) {
    if (i < 0 || i >= a->len) {
        char b[128]; snprintf(b, sizeof b, "remove index %d out of bounds for length %d", i, a->len);
        fz_panic(b, f, ln);
    }
    FzString *v = a->d[i];
    for (int j = i; j + 1 < a->len; j++) a->d[j] = a->d[j + 1];
    a->len--; return v;
}
static void fz_strarr_clear(FzStrArr *a) { a->len = 0; }
static void fz_strarr_reverse(FzStrArr *a) {
    for (int i = 0, j = a->len - 1; i < j; i++, j--) { FzString *t = a->d[i]; a->d[i] = a->d[j]; a->d[j] = t; }
}
static int fz_strarr_has(FzStrArr *a, FzString *v) {
    for (int i = 0; i < a->len; i++) if (fz_str_eq(a->d[i], v)) return 1;
    return 0;
}
static int fz_strarr_find(FzStrArr *a, FzString *v) {
    for (int i = 0; i < a->len; i++) if (fz_str_eq(a->d[i], v)) return i;
    return -1;
}

/* ---------------- arrays of skeletons ---------------- */

typedef struct FzPtrArr { int rc; void **d; int len; int cap; } FzPtrArr;

static FzPtrArr *fz_ptrarr_new(void) {
    FzPtrArr *a = (FzPtrArr *)fz_alloc(sizeof(FzPtrArr), "skeleton[]");
    a->cap = 4; a->len = 0;
    a->d = (void **)fz_alloc(sizeof(void *) * 4, "skeleton[].body");
        a->rc = 1;
    return a;
}
static void fz_ptrarr_push(FzPtrArr *a, void *v) {
    if (a->len == a->cap) { a->cap *= 2; a->d = (void **)fz_realloc(a->d, sizeof(void *) * (size_t)a->cap); }
    a->d[a->len++] = v;
}
static void *fz_ptrarr_pop(FzPtrArr *a) {
    if (a->len == 0) fz_panic("pop() from an empty skeleton[]", "?", 0);
    return a->d[--a->len];
}
static void fz_ptrarr_insert(FzPtrArr *a, int i, void *v, const char *f, int ln) {
    if (i < 0 || i > a->len) {
        char b[128]; snprintf(b, sizeof b, "insert index %d out of bounds for length %d", i, a->len);
        fz_panic(b, f, ln);
    }
    if (a->len == a->cap) { a->cap *= 2; a->d = (void **)fz_realloc(a->d, sizeof(void *) * (size_t)a->cap); }
    for (int j = a->len; j > i; j--) a->d[j] = a->d[j - 1];
    a->d[i] = v; a->len++;
}
static void *fz_ptrarr_remove(FzPtrArr *a, int i, const char *f, int ln) {
    if (i < 0 || i >= a->len) {
        char b[128]; snprintf(b, sizeof b, "remove index %d out of bounds for length %d", i, a->len);
        fz_panic(b, f, ln);
    }
    void *v = a->d[i];
    for (int j = i; j + 1 < a->len; j++) a->d[j] = a->d[j + 1];
    a->len--; return v;
}
static void fz_ptrarr_clear(FzPtrArr *a) { a->len = 0; }
static void fz_ptrarr_reverse(FzPtrArr *a) {
    for (int i = 0, j = a->len - 1; i < j; i++, j--) { void *t = a->d[i]; a->d[i] = a->d[j]; a->d[j] = t; }
}
static int fz_ptrarr_has(FzPtrArr *a, void *v) {
    for (int i = 0; i < a->len; i++) if (a->d[i] == v) return 1;
    return 0;
}
static int fz_ptrarr_find(FzPtrArr *a, void *v) {
    for (int i = 0; i < a->len; i++) if (a->d[i] == v) return i;
    return -1;
}
/* freeing a skeleton[] frees every skeleton in it */
static void fz_ptrarr_free(FzPtrArr *a, void (*elem_free)(void *)) {
    if (!a || !fz_is_live(a)) return;   /* refcounted: only the last owner frees */
    if (__atomic_sub_fetch(&a->rc, 1, __ATOMIC_ACQ_REL) > 0) return;   /* already freed: a no-op */
    if (elem_free) for (int i = 0; i < a->len; i++) elem_free(a->d[i]);
    void **d = a->d;
    fz_release(a);
    fz_release(d);
}

/* ================= standard library ================= */
/* Every one of these is prefixed fz_ so nothing collides with libc.
   Anything that returns a string or an array returns an OWNED value:
   you free it, or the compiler frees it at end of statement. */

/* ---- math ---- */

static int fz_abs(int v) { return v < 0 ? -v : v; }
static int fz_min(int a, int b) { return a < b ? a : b; }
static int fz_max(int a, int b) { return a > b ? a : b; }
static int fz_clamp(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }
static int fz_clamp_idx(int i, int n) {
    if (n <= 0) return 0;
    if (i < 0) return 0;
    if (i >= n) return n - 1;
    return i;
}
static int fz_wrap_idx(int i, int n) {
    if (n <= 0) return 0;
    int r = i % n;
    return r < 0 ? r + n : r;
}
static int fz_sign(int v) { return (v > 0) - (v < 0); }

static int fz_isqrt(int v) {
    if (v <= 0) return 0;
    int r = 0;
    while ((long long)(r + 1) * (r + 1) <= (long long)v) r++;
    return r;
}

static int fz_ipow(int b, int e) {
    if (e < 0) return 0;
    int r = 1;
    while (e-- > 0) r *= b;
    return r;
}
/* the `^` operator: whole-number exponents only, a negative one is an error
   rather than a silent 0, and 0^0 is 1 as it is everywhere else. */
static int fz_ipowop(int b, int e, const char *f, int ln) {
    if (e < 0) fz_panic("a negative exponent on int is not whole - cast to float", f, ln);
    return fz_ipow(b, e);
}
static long long fz_i64pow(long long b, long long e, const char *f, int ln) {
    if (e < 0) fz_panic("a negative exponent on int64 is not whole - cast to float", f, ln);
    long long r = 1;
    while (e-- > 0) r *= b;
    return r;
}

static unsigned long fz_rand_state = 2463534242UL;

static void fz_seed(int s) { fz_rand_state = (unsigned long)(s == 0 ? 1 : s); }

/* xorshift32, then fold into [lo, hi). hi <= lo returns lo. */
static int fz_random(int lo, int hi) {
    fz_rand_state ^= fz_rand_state << 13;
    fz_rand_state ^= fz_rand_state >> 17;
    fz_rand_state ^= fz_rand_state << 5;
    if (hi <= lo) return lo;
    return lo + (int)(fz_rand_state % (unsigned long)(hi - lo));
}

/* ---- string ---- */

/* split(s, sep) -> string[] of owned pieces. An empty sep splits into characters. */
static FzStrArr *fz_str_split(FzString *s, FzString *sep) {
    FzStrArr *out = fz_strarr_new();
    if (sep->len == 0) {
        for (int i = 0; i < s->len; i++) fz_strarr_push(out, fz_str_new(s->data + i, 1));
        return out;
    }
    int start = 0;
    for (int i = 0; i + sep->len <= s->len; ) {
        if (memcmp(s->data + i, sep->data, (size_t)sep->len) == 0) {
            fz_strarr_push(out, fz_str_new(s->data + start, i - start));
            i += sep->len;
            start = i;
        } else {
            i++;
        }
    }
    fz_strarr_push(out, fz_str_new(s->data + start, s->len - start));
    return out;
}

/* join(parts, sep) -> owned string. */
static FzString *fz_str_join(FzStrArr *parts, FzString *sep) {
    int total = 0;
    for (int i = 0; i < parts->len; i++) {
        total += parts->d[i]->len;
        if (i) total += sep->len;
    }
    FzString *r = (FzString *)fz_alloc(sizeof(FzString), "string");
    char *buf = (char *)fz_alloc((size_t)total + 1, "string.body");
    int at = 0;
    for (int i = 0; i < parts->len; i++) {
        if (i && sep->len) { memcpy(buf + at, sep->data, (size_t)sep->len); at += sep->len; }
        memcpy(buf + at, parts->d[i]->data, (size_t)parts->d[i]->len);
        at += parts->d[i]->len;
    }
    buf[total] = 0;
    r->data = buf; r->len = total; r->owned = 1;
    return r;
}

/* replace(s, from, to) -> owned string. Empty 'from' returns a copy. */
static FzString *fz_str_replace(FzString *s, FzString *from, FzString *to) {
    if (from->len == 0) return fz_str_copy(s);
    int count = 0;
    for (int i = 0; i + from->len <= s->len; ) {
        if (memcmp(s->data + i, from->data, (size_t)from->len) == 0) { count++; i += from->len; }
        else i++;
    }
    if (count == 0) return fz_str_copy(s);
    int total = s->len + count * (to->len - from->len);
    FzString *r = (FzString *)fz_alloc(sizeof(FzString), "string");
    char *buf = (char *)fz_alloc((size_t)total + 1, "string.body");
    int at = 0;
    for (int i = 0; i < s->len; ) {
        if (i + from->len <= s->len && memcmp(s->data + i, from->data, (size_t)from->len) == 0) {
            if (to->len) { memcpy(buf + at, to->data, (size_t)to->len); at += to->len; }
            i += from->len;
        } else {
            buf[at++] = s->data[i++];
        }
    }
    buf[total] = 0;
    r->data = buf; r->len = total; r->owned = 1;
    return r;
}

/* pad_left(s, width, with) -> owned string. No-op if already wide enough. */
static FzString *fz_str_pad_left(FzString *s, int width, FzString *with) {
    if (s->len >= width || with->len == 0) return fz_str_copy(s);
    int pad = width - s->len;
    FzString *r = (FzString *)fz_alloc(sizeof(FzString), "string");
    char *buf = (char *)fz_alloc((size_t)width + 1, "string.body");
    for (int i = 0; i < pad; i++) buf[i] = with->data[i % with->len];
    memcpy(buf + pad, s->data, (size_t)s->len);
    buf[width] = 0;
    r->data = buf; r->len = width; r->owned = 1;
    return r;
}

static FzString *fz_str_pad_right(FzString *s, int width, FzString *with) {
    if (s->len >= width || with->len == 0) return fz_str_copy(s);
    int pad = width - s->len;
    FzString *r = (FzString *)fz_alloc(sizeof(FzString), "string");
    char *buf = (char *)fz_alloc((size_t)width + 1, "string.body");
    memcpy(buf, s->data, (size_t)s->len);
    for (int i = 0; i < pad; i++) buf[s->len + i] = with->data[i % with->len];
    buf[width] = 0;
    r->data = buf; r->len = width; r->owned = 1;
    return r;
}

/* compare(a, b) -> negative, zero, positive, like strcmp. */
static int fz_str_compare(FzString *a, FzString *b) {
    int n = a->len < b->len ? a->len : b->len;
    int c = n ? memcmp(a->data, b->data, (size_t)n) : 0;
    if (c) return c;
    return a->len - b->len;
}

static void fz_strarr_sort(FzStrArr *a) {
    for (int i = 1; i < a->len; i++) {
        FzString *v = a->d[i]; int j = i - 1;
        while (j >= 0 && fz_str_compare(a->d[j], v) > 0) { a->d[j + 1] = a->d[j]; j--; }
        a->d[j + 1] = v;
    }
}
static int fz_strarr_bsearch(FzStrArr *a, FzString *key) {
    int lo = 0, hi = a->len - 1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        int c = fz_str_compare(a->d[mid], key);
        if (c == 0) return mid;
        if (c < 0) lo = mid + 1; else hi = mid - 1;
    }
    return -(lo + 1);
}

/* ---- array ---- */

static int fz_intarr_sum(FzIntArr *a) {
    int s = 0;
    for (int i = 0; i < a->len; i++) s += a->d[i];
    return s;
}

static int fz_intarr_avg(FzIntArr *a) {
    if (a->len == 0) return 0;
    return fz_intarr_sum(a) / a->len;
}

static int fz_intarr_min(FzIntArr *a, const char *file, int line) {
    if (a->len == 0) { fprintf(stderr, "fz: %s:%d: error: min of an empty array\n", file, line); exit(1); }
    int m = a->d[0];
    for (int i = 1; i < a->len; i++) if (a->d[i] < m) m = a->d[i];
    return m;
}

static int fz_intarr_max(FzIntArr *a, const char *file, int line) {
    if (a->len == 0) { fprintf(stderr, "fz: %s:%d: error: max of an empty array\n", file, line); exit(1); }
    int m = a->d[0];
    for (int i = 1; i < a->len; i++) if (a->d[i] > m) m = a->d[i];
    return m;
}

/* ---- io ---- */

/* read_line() -> owned string without the trailing newline; empty string at EOF. */
static FzString *fz_read_line(void) {
    size_t cap = 128, len = 0;
    char *buf = (char *)fz_alloc(cap, "string.body");
    int ch;
    while ((ch = fgetc(stdin)) != EOF && ch != '\n') {
        if (len + 1 >= cap) {
            char *nb = (char *)fz_alloc(cap * 2, "string.body");
            memcpy(nb, buf, len);
            fz_untrack(buf); free(buf);
            buf = nb; cap *= 2;
        }
        buf[len++] = (char)ch;
    }
    buf[len] = 0;
    FzString *r = (FzString *)fz_alloc(sizeof(FzString), "string");
    r->data = buf; r->len = (int)len; r->owned = 1;
    return r;
}

static int fz_read_int(void) {
    int v = 0;
    if (scanf("%d", &v) != 1) return 0;
    return v;
}

/* eof() -> true once stdin has run out. read_line() returns "" both at end of
 * file and for a blank line, so a filter that must survive blank lines checks
 * this after each read instead of testing the string. */
static int fz_eof(void) {
    return feof(stdin) != 0;
}

/* read_all() -> owned string of everything left on stdin, "" at once. */
static FzString *fz_read_all(void) {
    size_t cap = 4096, len = 0;
    char *buf = (char *)fz_alloc(cap, "string.body");
    size_t n;
    while ((n = fread(buf + len, 1, cap - len, stdin)) > 0) {
        len += n;
        if (len == cap) {
            char *nb = (char *)fz_alloc(cap * 2, "string.body");
            memcpy(nb, buf, len);
            fz_untrack(buf); free(buf);
            buf = nb; cap *= 2;
        }
    }
    buf[len] = 0;
    FzString *r = (FzString *)fz_alloc(sizeof(FzString), "string");
    r->data = buf; r->len = (int)len; r->owned = 1;
    return r;
}


/* ---------------- float ---------------- */

static void fz_print_float(double v) {
    pthread_mutex_lock(&fz_io_lock); printf("%.15g", v); pthread_mutex_unlock(&fz_io_lock);
}

/* flush() - push anything buffered on stdout out to the terminal now.
   print() does not flush, so a prompt written with no newline can sit in the
   buffer behind a blocking read. Call this before read_line() if you want the
   prompt on screen first. */
static void fz_flush(void) {
    pthread_mutex_lock(&fz_io_lock);
    fflush(stdout);
    pthread_mutex_unlock(&fz_io_lock);
}

/* println() - print() followed by a newline */
static void fz_println_str(FzString *s) {
    if (!s) fz_panic("println() was given a null string", "?", 0);
    pthread_mutex_lock(&fz_io_lock);
    fwrite(s->data, 1, (size_t)s->len, stdout); fputc('\n', stdout);
    fflush(stdout);
    pthread_mutex_unlock(&fz_io_lock);
}
static void fz_println_int(int v) {
    pthread_mutex_lock(&fz_io_lock); printf("%d\n", v); fflush(stdout);
    pthread_mutex_unlock(&fz_io_lock);
}
static void fz_println_bool(int v) {
    pthread_mutex_lock(&fz_io_lock); fputs(v ? "true\n" : "false\n", stdout); fflush(stdout);
    pthread_mutex_unlock(&fz_io_lock);
}
static void fz_println_float(double v) {
    pthread_mutex_lock(&fz_io_lock); printf("%.15g\n", v); fflush(stdout);
    pthread_mutex_unlock(&fz_io_lock);
}

static FzString *fz_str_of_float(double v) {
    char buf[64];
    int n = snprintf(buf, sizeof(buf), "%.15g", v);
    if (n < 0) n = 0;
    if (n >= (int)sizeof(buf)) n = (int)sizeof(buf) - 1;
    return fz_str_new(buf, n);
}

static FzString *fz_concat_sf(FzString *a, double b) {
    FzString *x = fz_str_of_float(b); FzString *r = fz_concat_ss(a, x); fz_str_free(x); return r;
}
static FzString *fz_str_append_sf(FzString *a, double b) {
    FzString *x = fz_str_of_float(b); FzString *r = fz_str_append(a, x); fz_str_free(x); return r;
}
static FzString *fz_concat_fs(double a, FzString *b) {
    FzString *x = fz_str_of_float(a); FzString *r = fz_concat_ss(x, b); fz_str_free(x); return r;
}

static int fz_float_to_int(double v, const char *f, int ln) {
    if (v != v) { fprintf(stderr, "fz: %s:%d: error: cannot convert NaN to int\n", f, ln); exit(1); }
    if (v > 2147483647.0 || v < -2147483648.0) {
        fprintf(stderr, "fz: %s:%d: error: %g is out of int range\n", f, ln, v);
        exit(1);
    }
    return (int)v;
}

static long long fz_float_to_int64(double v, const char *f, int ln) {
    if (v != v) { fprintf(stderr, "fz: %s:%d: error: cannot convert NaN to int64\n", f, ln); exit(1); }
    if (v >= 9223372036854775807.0 || v < -9223372036854775808.0) {
        fprintf(stderr, "fz: %s:%d: error: %g is out of int64 range\n", f, ln, v);
        exit(1);
    }
    return (long long)v;
}

static long long fz_str_to_int64(FzString *s, const char *file, int line) {
    char b[64];
    if (s->len >= (int)sizeof b) fz_panic("this string is too long to be an int64", file, line);
    memcpy(b, s->data, (size_t)s->len);
    b[s->len] = 0;
    char *end = b;
    long long v = strtoll(b, &end, 10);
    while (*end && isspace((unsigned char)*end)) end++;
    if (end == b || *end != 0) {
        char m[192];
        snprintf(m, sizeof m, "'%s' is not an int64", b);
        fz_panic(m, file, line);
    }
    return v;
}

static double fz_fdiv(double a, double b, const char *f, int ln) {
    if (b == 0.0) { fprintf(stderr, "fz: %s:%d: error: float division by zero\n", f, ln); exit(1); }
    return a / b;
}

static double fz_fsqrt(double v, const char *f, int ln) {
    if (v < 0.0) { fprintf(stderr, "fz: %s:%d: error: sqrt of a negative number\n", f, ln); exit(1); }
    return sqrt(v);
}
static double fz_fpow(double a, double b) { return pow(a, b); }
static double fz_fabs(double v) { return v < 0.0 ? -v : v; }
static double fz_fmin(double a, double b) { return a < b ? a : b; }
static double fz_fmax(double a, double b) { return a > b ? a : b; }
static double fz_fclamp(double v, double lo, double hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}
/* ---- trigonometry, logarithms and the rest of <math.h> ---- */
/* Angles are in radians throughout; deg()/rad() convert.  sin/cos/tan/exp/
   hypot/atan/atan2 are total.  The inverses and the logs have domains, and
   like sqrt they abort on a value outside one instead of returning a silent
   NaN that only shows up three operations later. */
static double fz_sin(double v) { return sin(v); }
static double fz_cos(double v) { return cos(v); }
static double fz_tan(double v) { return tan(v); }
static double fz_asin(double v, const char *f, int ln) {
    if (v < -1.0 || v > 1.0) {
        fprintf(stderr, "fz: %s:%d: error: asin needs -1 <= x <= 1, got %g\n", f, ln, v);
        exit(1);
    }
    return asin(v);
}
static double fz_acos(double v, const char *f, int ln) {
    if (v < -1.0 || v > 1.0) {
        fprintf(stderr, "fz: %s:%d: error: acos needs -1 <= x <= 1, got %g\n", f, ln, v);
        exit(1);
    }
    return acos(v);
}
static double fz_atan(double v) { return atan(v); }
static double fz_atan2(double y, double x) { return atan2(y, x); }
static double fz_sinh(double v) { return sinh(v); }
static double fz_cosh(double v) { return cosh(v); }
static double fz_tanh(double v) { return tanh(v); }
static double fz_hypot(double a, double b) { return hypot(a, b); }
static double fz_exp(double v) { return exp(v); }
static double fz_log(double v, const char *f, int ln) {
    if (v <= 0.0) {
        fprintf(stderr, "fz: %s:%d: error: log needs a positive number, got %g\n", f, ln, v);
        exit(1);
    }
    return log(v);
}
static double fz_log2(double v, const char *f, int ln) {
    if (v <= 0.0) {
        fprintf(stderr, "fz: %s:%d: error: log2 needs a positive number, got %g\n", f, ln, v);
        exit(1);
    }
    return log2(v);
}
static double fz_log10(double v, const char *f, int ln) {
    if (v <= 0.0) {
        fprintf(stderr, "fz: %s:%d: error: log10 needs a positive number, got %g\n", f, ln, v);
        exit(1);
    }
    return log10(v);
}
/* pi is a procedure, not a constant: the language has no float literals in
   expressions that are not written out, and pi() reads better than a magic
   number anyway. */
static double fz_pi(void) { return 3.14159265358979323846; }
static double fz_deg(double r) { return r * (180.0 / 3.14159265358979323846); }
static double fz_rad(double d) { return d * (3.14159265358979323846 / 180.0); }


/* ---- rounding ---- */
/* to_int truncates toward zero; these pick the integer the other ways. */
static int fz_round(double v, const char *f, int ln) {
    if (v != v) { fprintf(stderr, "fz: %s:%d: error: cannot round NaN\n", f, ln); exit(1); }
    return fz_float_to_int(v < 0.0 ? -floor(-v + 0.5) : floor(v + 0.5), f, ln);
}
static int fz_floor(double v, const char *f, int ln) {
    if (v != v) { fprintf(stderr, "fz: %s:%d: error: cannot floor NaN\n", f, ln); exit(1); }
    return fz_float_to_int(floor(v), f, ln);
}
static int fz_ceil(double v, const char *f, int ln) {
    if (v != v) { fprintf(stderr, "fz: %s:%d: error: cannot ceil NaN\n", f, ln); exit(1); }
    return fz_float_to_int(ceil(v), f, ln);
}
static int fz_trunc(double v, const char *f, int ln) {
    if (v != v) { fprintf(stderr, "fz: %s:%d: error: cannot truncate NaN\n", f, ln); exit(1); }
    return fz_float_to_int(trunc(v), f, ln);
}
/* nearest multiple of step; halves away from zero */
static int fz_round_to(double x, int step, const char *f, int ln) {
    if (step == 0) { fprintf(stderr, "fz: %s:%d: error: round_to needs a non-zero step\n", f, ln); exit(1); }
    double s = (double)step;
    double q = x / s;
    double r = q < 0.0 ? -floor(-q + 0.5) : floor(q + 0.5);
    return fz_float_to_int(r * s, f, ln);
}
/* round to n decimal places, still a float */
static double fz_round_at(double x, int digits, const char *f, int ln) {
    if (digits < 0 || digits > 15) {
        fprintf(stderr, "fz: %s:%d: error: round_at takes 0 to 15 digits, not %d\n", f, ln, digits);
        exit(1);
    }
    if (x != x) return x;
    double p = pow(10.0, (double)digits);
    double y = x * p;
    double r = y < 0.0 ? -floor(-y + 0.5) : floor(y + 0.5);
    return r / p;
}

typedef struct FzFloatArr { int rc; double *d; int len; int cap; } FzFloatArr;

static FzFloatArr *fz_floatarr_new(void) {
    FzFloatArr *a = (FzFloatArr *)fz_alloc(sizeof(FzFloatArr), "float[]");
    a->len = 0; a->cap = 4;
    a->d = (double *)fz_alloc(sizeof(double) * (size_t)a->cap, "float[].body");
        a->rc = 1;
    return a;
}
static void fz_floatarr_push(FzFloatArr *a, double v) {
    if (a->len == a->cap) {
        a->cap *= 2;
        a->d = (double *)fz_realloc(a->d, sizeof(double) * (size_t)a->cap);
    }
    a->d[a->len++] = v;
}
static double fz_floatarr_pop(FzFloatArr *a) {
    if (a->len <= 0) fz_panic("pop() from an empty float[]", "?", 0);
    return a->d[--a->len];
}
static void fz_floatarr_free(FzFloatArr *a) {
    if (!a) return;   /* refcounted: only the last owner frees */
    if (__atomic_sub_fetch(&a->rc, 1, __ATOMIC_ACQ_REL) > 0) return;
    double *d = a->d;
    if (!fz_release(a)) return;   /* already freed: a no-op */
    fz_release(d);
}

static double fz_floatarr_get(FzFloatArr *a, int i, const char *f, int ln) {
    if (i < 0 || i >= a->len) {
        fprintf(stderr, "fz: %s:%d: error: index %d is out of bounds (len %d)\n", f, ln, i, a->len);
        exit(1);
    }
    return a->d[i];
}
static void fz_floatarr_set(FzFloatArr *a, int i, double v, const char *f, int ln) {
    if (i < 0 || i >= a->len) {
        fprintf(stderr, "fz: %s:%d: error: index %d is out of bounds (len %d)\n", f, ln, i, a->len);
        exit(1);
    }
    a->d[i] = v;
}
static double fz_floatarr_sum(FzFloatArr *a) {
    double s = 0.0; int i;
    for (i = 0; i < a->len; i++) s += a->d[i];
    return s;
}
static double fz_floatarr_avg(FzFloatArr *a) {
    if (a->len == 0) return 0.0;
    return fz_floatarr_sum(a) / (double)a->len;
}

static void fz_floatarr_insert(FzFloatArr *a, int i, double v, const char *f, int ln) {
    if (i < 0 || i > a->len) {
        fprintf(stderr, "fz: %s:%d: error: insert index %d out of range (len %d)\n", f, ln, i, a->len);
        exit(1);
    }
    fz_floatarr_push(a, 0.0);
    int k;
    for (k = a->len - 1; k > i; k--) a->d[k] = a->d[k - 1];
    a->d[i] = v;
}
static double fz_floatarr_remove(FzFloatArr *a, int i, const char *f, int ln) {
    if (i < 0 || i >= a->len) {
        fprintf(stderr, "fz: %s:%d: error: remove index %d out of range (len %d)\n", f, ln, i, a->len);
        exit(1);
    }
    double v = a->d[i];
    int k;
    for (k = i; k < a->len - 1; k++) a->d[k] = a->d[k + 1];
    a->len--;
    return v;
}
static void fz_floatarr_clear(FzFloatArr *a) { a->len = 0; }
static void fz_floatarr_reverse(FzFloatArr *a) {
    int i, j;
    for (i = 0, j = a->len - 1; i < j; i++, j--) {
        double t = a->d[i]; a->d[i] = a->d[j]; a->d[j] = t;
    }
}
static void fz_floatarr_sort(FzFloatArr *a) {
    int i, j;
    for (i = 1; i < a->len; i++) {
        double v = a->d[i];
        for (j = i - 1; j >= 0 && a->d[j] > v; j--) a->d[j + 1] = a->d[j];
        a->d[j + 1] = v;
    }
}

/* ---------------- process + file ---------------- */

static int fz_last_status = 0;

/* Run a shell command, return stdout+stderr as one owned string.
   The exit status is stashed for status(). */
static FzString *fz_exec(FzString *cmd) {
    size_t n = (size_t)cmd->len;
    const char *cs = cmd->data;
    char *full = (char *)fz_alloc(n + 8, "exec.cmd");
    memcpy(full, cs, n);
    memcpy(full + n, " 2>&1", 6);

    FILE *p = popen(full, "r");
    if (!p) {
        fz_last_status = -1;
        return fz_str_new("", 0);
    }
    size_t cap = 256, len = 0;
    char *buf = (char *)fz_alloc(cap, "string.body");
    size_t got;
    while ((got = fread(buf + len, 1, cap - len - 1, p)) > 0) {
        len += got;
        if (len + 1 >= cap) {
            size_t nc = cap * 2;
            char *nb = (char *)fz_alloc(nc, "string.body");
            memcpy(nb, buf, len);
            fz_untrack(buf); free(buf);
            buf = nb; cap = nc;
        }
    }
    buf[len] = 0;
    int rc = pclose(p);
    if (rc == -1) fz_last_status = -1;
    else if (WIFEXITED(rc)) fz_last_status = WEXITSTATUS(rc);
    else fz_last_status = 128 + (WIFSIGNALED(rc) ? WTERMSIG(rc) : 0);
    FzString *out = fz_str_new(buf, (int)len);
    fz_untrack(full); free(full);
    fz_untrack(buf);  free(buf);
    return out;
}

static int fz_status(void) { return fz_last_status; }

static FzString *fz_env(FzString *name) {
    const char *v = getenv(name->data);
    return fz_str_new(v ? v : "", v ? (int)strlen(v) : 0);
}

/* exit(code): end the program now, flushing anything buffered.
   fz_leak_report() is deliberately not run - an error path is allowed to
   leave allocations behind, and printing a leak report on the way out of a
   usage error would only be noise. */
static void fz_exit(int code) {
    fflush(stdout);
    fflush(stderr);
    exit(code);
}

static FzString *fz_read_file(FzString *path, const char *f, int ln) {
    FILE *fp = fopen(path->data, "rb");
    if (!fp) {
        fprintf(stderr, "fz: %s:%d: error: cannot open '%s' for reading\n", f, ln, path->data);
        exit(1);
    }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz < 0) sz = 0;
    if (sz == 0) {
        /* procfs and other pseudo-files report size 0 and still have content,
           so ftell is no guide there: grow a buffer until fread hits EOF. */
        size_t cap = 256, rd = 0, got;
        char *gbuf = (char *)malloc(cap + 1);
        FzString *gout;
        if (!gbuf) { fclose(fp); return fz_str_new("", 0); }
        while ((got = fread(gbuf + rd, 1, cap - rd, fp)) > 0) {
            rd += got;
            if (rd == cap) {
                char *nb;
                cap *= 2;
                nb = (char *)realloc(gbuf, cap + 1);
                if (!nb) break;
                gbuf = nb;
            }
        }
        gbuf[rd] = 0;
        fclose(fp);
        gout = fz_str_new(gbuf, (int)rd);
        free(gbuf);
        return gout;
    }
    char *buf = (char *)fz_alloc((size_t)sz + 1, "string.body");
    size_t rd = fread(buf, 1, (size_t)sz, fp);
    buf[rd] = 0;
    fclose(fp);
    FzString *out = fz_str_new(buf, (int)rd);
    fz_untrack(buf); free(buf);
    return out;
}

static int fz_write_file(FzString *path, FzString *text) {
    FILE *fp = fopen(path->data, "wb");
    if (!fp) return -1;
    size_t n = (size_t)text->len;
    size_t wr = fwrite(text->data, 1, n, fp);
    fclose(fp);
    return (int)wr;
}

/* ---------------- multidimensional arrays ---------------- */
/* One generic container holds arrays of arrays. Each child is a void* that
   points at an array of the element kind, and elem_free knows how to free it,
   so int[][], string[][], Dog[][] and int[][][] all work with the same struct. */

typedef struct FzArrArr { int rc; void **d; int len; int cap; int kind; void (*elem_free)(void *); } FzArrArr;

static void fz_arrarr_free(FzArrArr *a);   /* forward: the recursive case */

static void fz_intarr_freeelem(void *p)   { fz_intarr_free((FzIntArr *)p); }
static void fz_boolarr_freeelem(void *p)  { fz_boolarr_free((FzBoolArr *)p); }
static void fz_strarr_freeelem(void *p)   { fz_strarr_free((FzStrArr *)p); }
static void fz_floatarr_freeelem(void *p) { fz_floatarr_free((FzFloatArr *)p); }
static void fz_arrarr_freeelem(void *p)   { fz_arrarr_free((FzArrArr *)p); }

static FzArrArr *fz_arrarr_new(int kind, void (*elem_free)(void *), const char *label) {
    FzArrArr *a = (FzArrArr *)fz_alloc(sizeof(FzArrArr), label);
    a->cap = 4; a->len = 0; a->kind = kind; a->elem_free = elem_free;
    a->d = (void **)fz_alloc(sizeof(void *) * 4, label);
        a->rc = 1;
    return a;
}
static void fz_arrarr_push(FzArrArr *a, void *v) {
    if (a->len == a->cap) { a->cap *= 2; a->d = (void **)fz_realloc(a->d, sizeof(void *) * (size_t)a->cap); }
    a->d[a->len++] = v;
}
static void *fz_arrarr_pop(FzArrArr *a) {
    if (a->len == 0) fz_panic("pop() from an empty array", "?", 0);
    return a->d[--a->len];
}
static void fz_arrarr_insert(FzArrArr *a, int i, void *v, const char *f, int ln) {
    if (i < 0 || i > a->len) {
        char b[128]; snprintf(b, sizeof b, "insert index %d out of bounds for length %d", i, a->len);
        fz_panic(b, f, ln);
    }
    if (a->len == a->cap) { a->cap *= 2; a->d = (void **)fz_realloc(a->d, sizeof(void *) * (size_t)a->cap); }
    for (int j = a->len; j > i; j--) a->d[j] = a->d[j - 1];
    a->d[i] = v; a->len++;
}
static void *fz_arrarr_remove(FzArrArr *a, int i, const char *f, int ln) {
    if (i < 0 || i >= a->len) {
        char b[128]; snprintf(b, sizeof b, "remove index %d out of bounds for length %d", i, a->len);
        fz_panic(b, f, ln);
    }
    void *v = a->d[i];
    for (int j = i; j + 1 < a->len; j++) a->d[j] = a->d[j + 1];
    a->len--; return v;
}
static void fz_arrarr_clear(FzArrArr *a) { a->len = 0; }
static void fz_arrarr_reverse(FzArrArr *a) {
    for (int i = 0, j = a->len - 1; i < j; i++, j--) { void *t = a->d[i]; a->d[i] = a->d[j]; a->d[j] = t; }
}
static int fz_arrarr_has(FzArrArr *a, void *v) {
    for (int i = 0; i < a->len; i++) if (a->d[i] == v) return 1;
    return 0;
}
static int fz_arrarr_find(FzArrArr *a, void *v) {
    for (int i = 0; i < a->len; i++) if (a->d[i] == v) return i;
    return -1;
}
/* freeing a nested array frees every child array, recursively */
static void fz_arrarr_free(FzArrArr *a) {
    if (!a || !fz_is_live(a)) return;   /* refcounted: only the last owner frees */
    if (__atomic_sub_fetch(&a->rc, 1, __ATOMIC_ACQ_REL) > 0) return;   /* already freed: a no-op */
    if (a->elem_free) for (int i = 0; i < a->len; i++) a->elem_free(a->d[i]);
    void **d = a->d;
    fz_release(a);
    fz_release(d);
}

/* ---------------- hashmap ---------------- */
/* Open addressing with linear probing, power-of-two capacity, load factor 0.7.
   There are no templates, so the key and value kinds are tagged integers and
   the numeric payload rides in a `long` (floats are bit-copied). Strings are
   stored as pointers and owned by the map, exactly like an array element. */

#define FZ_MK_INT 0
#define FZ_MK_STR 1
#define FZ_MV_INT 0
#define FZ_MV_BOOL 1
#define FZ_MV_FLOAT 2
#define FZ_MV_STR 3

typedef struct FzMapSlot {
    unsigned long long hash; /* 0 means the slot has never been occupied */
    long ikey;
    FzString *skey;
    long long ival;
    void *pval;
} FzMapSlot;

typedef struct FzMap {
    FzMapSlot *slots;
    int cap;
    int len;
    int kkind;
    int vkind;
} FzMap;

_Static_assert(sizeof(double) == sizeof(long long), "map stores floats in a long long");

static long long fz_f2l(double d) { long long l; memcpy(&l, &d, sizeof l); return l; }
static double fz_l2f(long long l) { double d; memcpy(&d, &l, sizeof d); return d; }

/* splitmix64 finaliser - cheap and spreads well */
static unsigned long long fz_map_h_int(long v) {
    unsigned long long x = (unsigned long long)v + 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    x ^= x >> 31;
    return x | 1ULL;
}

/* FNV-1a */
static unsigned long long fz_map_h_str(FzString *s) {
    unsigned long long h = 1469598103934665603ULL;
    for (int i = 0; i < s->len; i++) {
        h ^= (unsigned char)s->data[i];
        h *= 1099511628211ULL;
    }
    return h | 1ULL;
}

static FzMap *fz_map_new(int kkind, int vkind) {
    FzMap *m = (FzMap *)fz_alloc(sizeof(FzMap), "map");
    m->cap = 8;
    m->len = 0;
    m->kkind = kkind;
    m->vkind = vkind;
    m->slots = (FzMapSlot *)fz_alloc((size_t)m->cap * sizeof(FzMapSlot), "map.slots");
    return m;
}

/* first slot that is either empty or already holds this key */
static int fz_map_probe(FzMap *m, unsigned long long h, long ik, FzString *sk) {
    int mask = m->cap - 1;
    int i = (int)(h & (unsigned long long)mask);
    for (;;) {
        FzMapSlot *s = &m->slots[i];
        if (s->hash == 0) return i;
        if (s->hash == h) {
            if (m->kkind == FZ_MK_INT) {
                if (s->ikey == ik) return i;
            } else if (fz_str_eq(s->skey, sk)) {
                return i;
            }
        }
        i = (i + 1) & mask;
    }
}

static void fz_map_slot_drop(FzMap *m, FzMapSlot *s) {
    if (m->kkind == FZ_MK_STR && s->skey) fz_str_free(s->skey);
    if (m->vkind == FZ_MV_STR && s->pval) fz_str_free((FzString *)s->pval);
    s->hash = 0; s->ikey = 0; s->skey = NULL; s->ival = 0; s->pval = NULL;
}

static void fz_map_grow(FzMap *m) {
    int oldcap = m->cap;
    FzMapSlot *old = m->slots;
    m->cap = oldcap * 2;
    m->slots = (FzMapSlot *)fz_alloc((size_t)m->cap * sizeof(FzMapSlot), "map.slots");
    for (int j = 0; j < oldcap; j++) {
        if (old[j].hash == 0) continue;
        int i = fz_map_probe(m, old[j].hash, old[j].ikey, old[j].skey);
        m->slots[i] = old[j];
    }
    fz_untrack(old);
    free(old);
}

/* The one place a key meets a value; every set_* wrapper lands here.
   The map keeps its OWN copy of any string it is handed, so the string you
   passed in is still yours and still has to be freed by you. */
static void fz_map_put(FzMap *m, unsigned long long h, long ik, FzString *sk, long long iv, void *pv) {
    if ((m->len + 1) * 10 >= m->cap * 7) fz_map_grow(m);
    int i = fz_map_probe(m, h, ik, sk);
    FzMapSlot *s = &m->slots[i];
    if (s->hash == 0) {
        m->len++;
        s->hash = h;
        s->ikey = ik;
        s->skey = (m->kkind == FZ_MK_STR) ? fz_str_copy(sk) : NULL;
    } else {
        /* replacing: drop the copies the map already owns */
        if (m->kkind == FZ_MK_STR && s->skey) fz_str_free(s->skey);
        if (m->vkind == FZ_MV_STR && s->pval) fz_str_free((FzString *)s->pval);
        s->skey = (m->kkind == FZ_MK_STR) ? fz_str_copy(sk) : NULL;
    }
    s->ival = iv;
    s->pval = (m->vkind == FZ_MV_STR) ? fz_str_copy((FzString *)pv) : pv;
}

static FzMapSlot *fz_map_slot_of(FzMap *m, long ik, FzString *sk, int *found) {
    unsigned long long h = m->kkind == FZ_MK_INT ? fz_map_h_int(ik) : fz_map_h_str(sk);
    int i = fz_map_probe(m, h, ik, sk);
    *found = m->slots[i].hash != 0;
    return &m->slots[i];
}

/* ---- set: 2 key kinds x 4 value kinds ---- */
static void fz_map_set_i_i(FzMap *m, long k, long long v) { fz_map_put(m, fz_map_h_int(k), k, NULL, v, NULL); }
static void fz_map_set_i_b(FzMap *m, long k, int v)  { fz_map_put(m, fz_map_h_int(k), k, NULL, v ? 1 : 0, NULL); }
static void fz_map_set_i_f(FzMap *m, long k, double v){ fz_map_put(m, fz_map_h_int(k), k, NULL, fz_f2l(v), NULL); }
static void fz_map_set_i_s(FzMap *m, long k, FzString *v) { fz_map_put(m, fz_map_h_int(k), k, NULL, 0, v); }
static void fz_map_set_s_i(FzMap *m, FzString *k, long long v) { fz_map_put(m, fz_map_h_str(k), 0, k, v, NULL); }
static void fz_map_set_s_b(FzMap *m, FzString *k, int v)  { fz_map_put(m, fz_map_h_str(k), 0, k, v ? 1 : 0, NULL); }
static void fz_map_set_s_f(FzMap *m, FzString *k, double v){ fz_map_put(m, fz_map_h_str(k), 0, k, fz_f2l(v), NULL); }
static void fz_map_set_s_s(FzMap *m, FzString *k, FzString *v) { fz_map_put(m, fz_map_h_str(k), 0, k, 0, v); }

/* ---- has / get ---- */
static int fz_map_has_i(FzMap *m, long k) { int f; fz_map_slot_of(m, k, NULL, &f); return f; }
static int fz_map_has_s(FzMap *m, FzString *k) { int f; fz_map_slot_of(m, 0, k, &f); return f; }

static long long fz_map_get_i_i(FzMap *m, long k) {
    int f; FzMapSlot *s = fz_map_slot_of(m, k, NULL, &f);
    return f ? s->ival : 0;
}
static long long fz_map_get_s_i(FzMap *m, FzString *k) {
    int f; FzMapSlot *s = fz_map_slot_of(m, 0, k, &f);
    return f ? s->ival : 0;
}
static int fz_map_get_i_b(FzMap *m, long k) { return (int)fz_map_get_i_i(m, k); }
static int fz_map_get_s_b(FzMap *m, FzString *k) { return (int)fz_map_get_s_i(m, k); }
static double fz_map_get_i_f(FzMap *m, long k) { return fz_l2f(fz_map_get_i_i(m, k)); }
static double fz_map_get_s_f(FzMap *m, FzString *k) { return fz_l2f(fz_map_get_s_i(m, k)); }

/* a string value comes back as a copy you own; a missing key gives "" */
static FzString *fz_map_get_i_s(FzMap *m, long k) {
    int f; FzMapSlot *s = fz_map_slot_of(m, k, NULL, &f);
    if (!f || !s->pval) return fz_str_new("", 0);
    return fz_str_copy((FzString *)s->pval);
}
static FzString *fz_map_get_s_s(FzMap *m, FzString *k) {
    int f; FzMapSlot *s = fz_map_slot_of(m, 0, k, &f);
    if (!f || !s->pval) return fz_str_new("", 0);
    return fz_str_copy((FzString *)s->pval);
}

/* ---- remove ---- */
static int fz_map_remove_i(FzMap *m, long k) {
    int f; FzMapSlot *s = fz_map_slot_of(m, k, NULL, &f);
    if (!f) return 0;
    int mask = m->cap - 1;
    int i = (int)(s - m->slots);
    fz_map_slot_drop(m, &m->slots[i]);
    m->len--;
    int j = (i + 1) & mask;
    while (m->slots[j].hash != 0) {
        FzMapSlot tmp = m->slots[j];
        m->slots[j].hash = 0;
        int home = fz_map_probe(m, tmp.hash, tmp.ikey, tmp.skey);
        m->slots[home] = tmp;
        j = (j + 1) & mask;
    }
    return 1;
}
static int fz_map_remove_s(FzMap *m, FzString *k) {
    int f; FzMapSlot *s = fz_map_slot_of(m, 0, k, &f);
    if (!f) return 0;
    int mask = m->cap - 1;
    int i = (int)(s - m->slots);
    fz_map_slot_drop(m, &m->slots[i]);
    m->len--;
    int j = (i + 1) & mask;
    while (m->slots[j].hash != 0) {
        FzMapSlot tmp = m->slots[j];
        m->slots[j].hash = 0;
        int home = fz_map_probe(m, tmp.hash, tmp.ikey, tmp.skey);
        m->slots[home] = tmp;
        j = (j + 1) & mask;
    }
    return 1;
}

static void fz_map_clear(FzMap *m) {
    for (int i = 0; i < m->cap; i++) if (m->slots[i].hash) fz_map_slot_drop(m, &m->slots[i]);
    m->len = 0;
}

static void fz_map_free(FzMap *m) {
    if (!m || !fz_is_live(m)) return;   /* already freed: a no-op */
    fz_map_clear(m);
    FzMapSlot *slots = m->slots;
    fz_release(m);
    fz_release(slots);
}

/* ---- keys() and values() ---- */
static FzIntArr *fz_map_keys_i(FzMap *m) {
    FzIntArr *a = fz_intarr_new();
    for (int i = 0; i < m->cap; i++) if (m->slots[i].hash) fz_intarr_push(a, (int)m->slots[i].ikey);
    return a;
}
static FzStrArr *fz_map_keys_s(FzMap *m) {
    FzStrArr *a = fz_strarr_new();
    for (int i = 0; i < m->cap; i++)
        if (m->slots[i].hash) fz_strarr_push(a, fz_str_copy(m->slots[i].skey));
    return a;
}
static FzIntArr *fz_map_vals_i(FzMap *m) {
    FzIntArr *a = fz_intarr_new();
    for (int i = 0; i < m->cap; i++) if (m->slots[i].hash) fz_intarr_push(a, (int)m->slots[i].ival);
    return a;
}
static FzBoolArr *fz_map_vals_b(FzMap *m) {
    FzBoolArr *a = fz_boolarr_new();
    for (int i = 0; i < m->cap; i++) if (m->slots[i].hash) fz_boolarr_push(a, (int)m->slots[i].ival);
    return a;
}
static FzFloatArr *fz_map_vals_f(FzMap *m) {
    FzFloatArr *a = fz_floatarr_new();
    for (int i = 0; i < m->cap; i++) if (m->slots[i].hash) fz_floatarr_push(a, fz_l2f(m->slots[i].ival));
    return a;
}
static FzStrArr *fz_map_vals_s(FzMap *m) {
    FzStrArr *a = fz_strarr_new();
    for (int i = 0; i < m->cap; i++)
        if (m->slots[i].hash) fz_strarr_push(a, fz_str_copy((FzString *)m->slots[i].pval));
    return a;
}

/* ---------------- extra string procedures ---------------- */

/* every character as its own owned one-character string */
static FzStrArr *fz_str_chars(FzString *s) {
    FzStrArr *a = fz_strarr_new();
    for (int i = 0; i < s->len; i++) fz_strarr_push(a, fz_str_new(s->data + i, 1));
    return a;
}

static FzStrArr *fz_str_lines(FzString *s) {
    FzStrArr *a = fz_strarr_new();
    int start = 0;
    for (int i = 0; i < s->len; i++) {
        if (s->data[i] == '\n') {
            int end = (i > start && s->data[i - 1] == '\r') ? i - 1 : i;
            fz_strarr_push(a, fz_str_new(s->data + start, end - start));
            start = i + 1;
        }
    }
    fz_strarr_push(a, fz_str_new(s->data + start, s->len - start));
    return a;
}

/* split on runs of whitespace, dropping empty fields */
static FzStrArr *fz_str_words(FzString *s) {
    FzStrArr *a = fz_strarr_new();
    int i = 0;
    while (i < s->len) {
        while (i < s->len && isspace((unsigned char)s->data[i])) i++;
        int start = i;
        while (i < s->len && !isspace((unsigned char)s->data[i])) i++;
        if (i > start) fz_strarr_push(a, fz_str_new(s->data + start, i - start));
    }
    return a;
}

/* non-overlapping occurrences */
static int fz_str_count(FzString *s, FzString *n) {
    if (n->len == 0) return 0;
    int c = 0;
    for (int i = 0; i + n->len <= s->len; ) {
        if (memcmp(s->data + i, n->data, (size_t)n->len) == 0) { c++; i += n->len; }
        else i++;
    }
    return c;
}

static int fz_str_last_find(FzString *s, FzString *n) {
    if (n->len == 0) return s->len;
    for (int i = s->len - n->len; i >= 0; i--)
        if (memcmp(s->data + i, n->data, (size_t)n->len) == 0) return i;
    return -1;
}

/* replace only the first occurrence */
static FzString *fz_str_replace_first(FzString *s, FzString *from, FzString *to) {
    if (from->len == 0) return fz_str_copy(s);
    int at = fz_str_find(s, from);
    if (at < 0) return fz_str_copy(s);
    int total = s->len - from->len + to->len;
    FzString *r = (FzString *)fz_alloc(sizeof(FzString), "string");
    char *buf = (char *)fz_alloc((size_t)total + 1, "string.body");
    memcpy(buf, s->data, (size_t)at);
    memcpy(buf + at, to->data, (size_t)to->len);
    memcpy(buf + at + to->len, s->data + at + from->len, (size_t)(s->len - at - from->len));
    buf[total] = 0;
    r->data = buf; r->len = total; r->owned = 1;
    return r;
}

static FzString *fz_str_strip_prefix(FzString *s, FzString *p) {
    if (p->len && p->len <= s->len && memcmp(s->data, p->data, (size_t)p->len) == 0)
        return fz_str_new(s->data + p->len, s->len - p->len);
    return fz_str_copy(s);
}

static FzString *fz_str_strip_suffix(FzString *s, FzString *p) {
    if (p->len && p->len <= s->len && memcmp(s->data + s->len - p->len, p->data, (size_t)p->len) == 0)
        return fz_str_new(s->data, s->len - p->len);
    return fz_str_copy(s);
}

static FzString *fz_str_reverse(FzString *s) {
    FzString *r = (FzString *)fz_alloc(sizeof(FzString), "string");
    char *buf = (char *)fz_alloc((size_t)s->len + 1, "string.body");
    for (int i = 0; i < s->len; i++) buf[i] = s->data[s->len - 1 - i];
    buf[s->len] = 0;
    r->data = buf; r->len = s->len; r->owned = 1;
    return r;
}

static FzString *fz_str_capitalize(FzString *s) {
    FzString *r = fz_str_case(s, 0);
    if (r->len > 0) r->data[0] = (char)toupper((unsigned char)r->data[0]);
    return r;
}

static int fz_str_all(FzString *s, int (*pred)(int)) {
    if (s->len == 0) return 0;
    for (int i = 0; i < s->len; i++) if (!pred((unsigned char)s->data[i])) return 0;
    return 1;
}

static int fz_pred_digit(int c) { return isdigit(c) != 0; }
static int fz_pred_alpha(int c) { return isalpha(c) != 0; }
static int fz_pred_space(int c) { return isspace(c) != 0; }

/* ---------------- extra array procedures ---------------- */

/* slice [from, to) as a fresh array. Copying is only sound for value elements,
   so the compiler refuses it on arrays of skeletons. */
static FzIntArr *fz_intarr_slice(FzIntArr *a, int lo, int hi, const char *f, int ln) {
    fz_check_index(lo, a->len + 1, f, ln);
    fz_check_index(hi, a->len + 1, f, ln);
    if (hi < lo) fz_panic("slice end is before its start", f, ln);
    FzIntArr *r = fz_intarr_new();
    for (int i = lo; i < hi; i++) fz_intarr_push(r, a->d[i]);
    return r;
}
static FzFloatArr *fz_floatarr_slice(FzFloatArr *a, int lo, int hi, const char *f, int ln) {
    fz_check_index(lo, a->len + 1, f, ln);
    fz_check_index(hi, a->len + 1, f, ln);
    if (hi < lo) fz_panic("slice end is before its start", f, ln);
    FzFloatArr *r = fz_floatarr_new();
    for (int i = lo; i < hi; i++) fz_floatarr_push(r, a->d[i]);
    return r;
}
static FzBoolArr *fz_boolarr_slice(FzBoolArr *a, int lo, int hi, const char *f, int ln) {
    fz_check_index(lo, a->len + 1, f, ln);
    fz_check_index(hi, a->len + 1, f, ln);
    if (hi < lo) fz_panic("slice end is before its start", f, ln);
    FzBoolArr *r = fz_boolarr_new();
    for (int i = lo; i < hi; i++) fz_boolarr_push(r, a->d[i]);
    return r;
}
static FzStrArr *fz_strarr_slice(FzStrArr *a, int lo, int hi, const char *f, int ln) {
    fz_check_index(lo, a->len + 1, f, ln);
    fz_check_index(hi, a->len + 1, f, ln);
    if (hi < lo) fz_panic("slice end is before its start", f, ln);
    FzStrArr *r = fz_strarr_new();
    for (int i = lo; i < hi; i++) fz_strarr_push(r, fz_str_copy(a->d[i]));
    return r;
}

/* first / last panic on empty, which is the honest thing to do */
static int fz_intarr_first(FzIntArr *a, const char *f, int ln) { return a->d[fz_check_index(0, a->len, f, ln)]; }
static int fz_intarr_last(FzIntArr *a, const char *f, int ln) { return a->d[fz_check_index(a->len - 1, a->len, f, ln)]; }
static int fz_boolarr_first(FzBoolArr *a, const char *f, int ln) { return a->d[fz_check_index(0, a->len, f, ln)]; }
static int fz_boolarr_last(FzBoolArr *a, const char *f, int ln) { return a->d[fz_check_index(a->len - 1, a->len, f, ln)]; }
static double fz_floatarr_first(FzFloatArr *a, const char *f, int ln) { return a->d[fz_check_index(0, a->len, f, ln)]; }
static double fz_floatarr_last(FzFloatArr *a, const char *f, int ln) { return a->d[fz_check_index(a->len - 1, a->len, f, ln)]; }
static FzString *fz_strarr_first(FzStrArr *a, const char *f, int ln) { return fz_str_copy(a->d[fz_check_index(0, a->len, f, ln)]); }
static FzString *fz_strarr_last(FzStrArr *a, const char *f, int ln) { return fz_str_copy(a->d[fz_check_index(a->len - 1, a->len, f, ln)]); }

/* count of a value */
static int fz_intarr_count(FzIntArr *a, int v) { int c = 0; for (int i = 0; i < a->len; i++) if (a->d[i] == v) c++; return c; }
static int fz_boolarr_count(FzBoolArr *a, int v) { int c = 0; for (int i = 0; i < a->len; i++) if (a->d[i] == v) c++; return c; }
static int fz_floatarr_count(FzFloatArr *a, double v) { int c = 0; for (int i = 0; i < a->len; i++) if (a->d[i] == v) c++; return c; }
static int fz_strarr_count(FzStrArr *a, FzString *v) { int c = 0; for (int i = 0; i < a->len; i++) if (fz_str_eq(a->d[i], v)) c++; return c; }

/* concat: a fresh array holding a's elements then b's */
static FzIntArr *fz_intarr_concat(FzIntArr *a, FzIntArr *b) {
    FzIntArr *r = fz_intarr_new();
    for (int i = 0; i < a->len; i++) fz_intarr_push(r, a->d[i]);
    for (int i = 0; i < b->len; i++) fz_intarr_push(r, b->d[i]);
    return r;
}
static FzFloatArr *fz_floatarr_concat(FzFloatArr *a, FzFloatArr *b) {
    FzFloatArr *r = fz_floatarr_new();
    for (int i = 0; i < a->len; i++) fz_floatarr_push(r, a->d[i]);
    for (int i = 0; i < b->len; i++) fz_floatarr_push(r, b->d[i]);
    return r;
}
static FzBoolArr *fz_boolarr_concat(FzBoolArr *a, FzBoolArr *b) {
    FzBoolArr *r = fz_boolarr_new();
    for (int i = 0; i < a->len; i++) fz_boolarr_push(r, a->d[i]);
    for (int i = 0; i < b->len; i++) fz_boolarr_push(r, b->d[i]);
    return r;
}
static FzStrArr *fz_strarr_concat(FzStrArr *a, FzStrArr *b) {
    FzStrArr *r = fz_strarr_new();
    for (int i = 0; i < a->len; i++) fz_strarr_push(r, fz_str_copy(a->d[i]));
    for (int i = 0; i < b->len; i++) fz_strarr_push(r, fz_str_copy(b->d[i]));
    return r;
}

/* copy: a fresh array with the same elements in the same order. A string[]
   gets fresh copies of the strings, so freeing one array never dents the other. */
static FzIntArr *fz_intarr_copy(FzIntArr *a) {
    FzIntArr *r = fz_intarr_new();
    for (int i = 0; i < a->len; i++) fz_intarr_push(r, a->d[i]);
    return r;
}
static FzFloatArr *fz_floatarr_copy(FzFloatArr *a) {
    FzFloatArr *r = fz_floatarr_new();
    for (int i = 0; i < a->len; i++) fz_floatarr_push(r, a->d[i]);
    return r;
}
static FzBoolArr *fz_boolarr_copy(FzBoolArr *a) {
    FzBoolArr *r = fz_boolarr_new();
    for (int i = 0; i < a->len; i++) fz_boolarr_push(r, a->d[i]);
    return r;
}
static FzStrArr *fz_strarr_copy(FzStrArr *a) {
    FzStrArr *r = fz_strarr_new();
    for (int i = 0; i < a->len; i++) fz_strarr_push(r, fz_str_copy(a->d[i]));
    return r;
}

/* fill: every element becomes v */
static void fz_intarr_fill(FzIntArr *a, int v) { for (int i = 0; i < a->len; i++) a->d[i] = v; }
static void fz_boolarr_fill(FzBoolArr *a, int v) { for (int i = 0; i < a->len; i++) a->d[i] = v; }
static void fz_floatarr_fill(FzFloatArr *a, double v) { for (int i = 0; i < a->len; i++) a->d[i] = v; }
static void fz_strarr_fill(FzStrArr *a, FzString *v) {
    for (int i = 0; i < a->len; i++) { fz_str_free(a->d[i]); a->d[i] = fz_str_copy(v); }
}

/* unique: first occurrence wins, order kept */
static FzIntArr *fz_intarr_unique(FzIntArr *a) {
    FzIntArr *r = fz_intarr_new();
    for (int i = 0; i < a->len; i++) if (!fz_intarr_has(r, a->d[i])) fz_intarr_push(r, a->d[i]);
    return r;
}
static FzStrArr *fz_strarr_unique(FzStrArr *a) {
    FzStrArr *r = fz_strarr_new();
    for (int i = 0; i < a->len; i++)
        if (!fz_strarr_has(r, a->d[i])) fz_strarr_push(r, fz_str_copy(a->d[i]));
    return r;
}

/* shuffle in place with the same xorshift the rest of the runtime uses */
static void fz_intarr_shuffle(FzIntArr *a) {
    for (int i = a->len - 1; i > 0; i--) {
        int j = fz_random(0, i + 1);
        int t = a->d[i]; a->d[i] = a->d[j]; a->d[j] = t;
    }
}
static void fz_strarr_shuffle(FzStrArr *a) {
    for (int i = a->len - 1; i > 0; i--) {
        int j = fz_random(0, i + 1);
        FzString *t = a->d[i]; a->d[i] = a->d[j]; a->d[j] = t;
    }
}

static double fz_floatarr_min(FzFloatArr *a, const char *f, int ln) {
    if (a->len == 0) fz_panic("min of an empty array", f, ln);
    double m = a->d[0];
    for (int i = 1; i < a->len; i++) if (a->d[i] < m) m = a->d[i];
    return m;
}
static double fz_floatarr_max(FzFloatArr *a, const char *f, int ln) {
    if (a->len == 0) fz_panic("max of an empty array", f, ln);
    double m = a->d[0];
    for (int i = 1; i < a->len; i++) if (a->d[i] > m) m = a->d[i];
    return m;
}

/* binary_search on a sorted int[]: index if present, -(insertion point)-1 if not */
static int fz_intarr_bsearch(FzIntArr *a, int v) {
    int lo = 0, hi = a->len - 1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (a->d[mid] == v) return mid;
        if (a->d[mid] < v) lo = mid + 1; else hi = mid - 1;
    }
    return -(lo + 1);
}


/* ---------------- task registry ----------------
   A task handle that is never waited on still owns a struct and possibly a
   result. Rather than leak them, every task registers here with a function
   that can free it, and fz_pool_shutdown reaps whatever is left once the queue
   is drained. A waited task unlinks itself first, so nothing is freed twice. */

typedef void (*fz_task_drop_fn)(void *);
/* Task structs come from size-class free lists and carry their own registry
   header, so a task costs one bump, not a calloc + a malloc + a hash insert.
   The header sits in front of the task, so `fz_task_free(t)` recovers the class
   and the drop function without a lookup table. */
typedef struct FzTaskHdr {
    size_t cls;
    fz_task_drop_fn drop;
    struct FzTaskHdr *prev, *next;
} FzTaskHdr;

#define FZ_SLAB_CLASSES 32
static struct { size_t sz; void *free; } fz_slab[FZ_SLAB_CLASSES];
static int fz_slab_n = 0;
static FzTaskHdr *fz_task_live = NULL;
static pthread_mutex_t fz_task_lock = PTHREAD_MUTEX_INITIALIZER;

static int fz_slab_class(size_t n) {
    for (int i = 0; i < fz_slab_n; i++)
        if (fz_slab[i].sz == n) return i;
    if (fz_slab_n >= FZ_SLAB_CLASSES) return -1;
    fz_slab[fz_slab_n].sz = n;
    fz_slab[fz_slab_n].free = NULL;
    return fz_slab_n++;
}

static void *fz_task_new(size_t n, fz_task_drop_fn drop) {
    FzTaskHdr *h;
    int cls;
    pthread_mutex_lock(&fz_task_lock);
    cls = fz_slab_class(n);
    if (cls >= 0 && fz_slab[cls].free) {
        h = (FzTaskHdr *)fz_slab[cls].free;
        fz_slab[cls].free = *(void **)(void *)h;
    } else {
        h = NULL;
    }
    if (h) {
        h->cls = (size_t)cls;
        h->drop = drop;
        h->prev = NULL;
        h->next = fz_task_live;
        if (fz_task_live) fz_task_live->prev = h;
        fz_task_live = h;
        pthread_mutex_unlock(&fz_task_lock);
        memset((void *)(h + 1), 0, n);
        return (void *)(h + 1);
    }
    pthread_mutex_unlock(&fz_task_lock);
    h = (FzTaskHdr *)malloc(sizeof(FzTaskHdr) + n);
    if (!h) fz_oom();
    memset(h, 0, sizeof(FzTaskHdr) + n);
    h->cls = (size_t)cls;
    h->drop = drop;
    pthread_mutex_lock(&fz_task_lock);
    h->next = fz_task_live;
    if (fz_task_live) fz_task_live->prev = h;
    fz_task_live = h;
    pthread_mutex_unlock(&fz_task_lock);
    return (void *)(h + 1);
}

static void fz_task_unlink(void *p) {
    FzTaskHdr *h = ((FzTaskHdr *)p) - 1;
    pthread_mutex_lock(&fz_task_lock);
    if (h->prev) h->prev->next = h->next;
    else if (fz_task_live == h) fz_task_live = h->next;
    if (h->next) h->next->prev = h->prev;
    h->prev = h->next = NULL;
    pthread_mutex_unlock(&fz_task_lock);
}

/* unlink from the live list and give the struct back to its size class, in one
   critical section - a task is freed once, so one lock is enough */
static void fz_task_free(void *p) {
    FzTaskHdr *h = ((FzTaskHdr *)p) - 1;
    size_t cls = h->cls;
    pthread_mutex_lock(&fz_task_lock);
    if (h->prev) h->prev->next = h->next;
    else if (fz_task_live == h) fz_task_live = h->next;
    if (h->next) h->next->prev = h->prev;
    h->prev = h->next = NULL;
    if (cls < (size_t)fz_slab_n) {
        *(void **)(void *)h = fz_slab[cls].free;
        fz_slab[cls].free = h;
    } else {
        pthread_mutex_unlock(&fz_task_lock);
        free(h);
        return;
    }
    pthread_mutex_unlock(&fz_task_lock);
}

/* call only after the queue is drained: nothing is running any more */
static void fz_task_reap(void) {
    for (;;) {
        pthread_mutex_lock(&fz_task_lock);
        FzTaskHdr *h = fz_task_live;
        if (!h) { pthread_mutex_unlock(&fz_task_lock); break; }
        fz_task_live = h->next;
        if (h->next) h->next->prev = NULL;
        pthread_mutex_unlock(&fz_task_lock);
        void *p = (void *)(h + 1);
        h->drop(p);
    }
}

/* ---------------- task handles for arrays ----------------
   A horseback call compiles to a per-call-site struct with its own typed wait
   function, so its C type differs at every site. To let tasks share one array,
   each handle is wrapped in this small uniform record carrying the operations
   the array needs: gwait blocks, frees the underlying task and returns a
   malloc'd box holding the result (NULL for a void task); gdrop frees the task,
   discarding its result, and never starts a job that was never sent off; gsend
   starts a task that was built but not launched; gdone reports 1 finished,
   0 still running, -1 never sent off. A task[] is then just a FzPtrArr of
   these. `consumed` marks a handle whose task was already waited on, so freeing
   the array afterwards only frees the wrapper, never the task twice. */
typedef struct FzTaskH {
    void *obj;
    void *(*gwait)(void *obj);
    void (*gdrop)(void *obj);
    void (*gsend)(void *obj, const char *f, int ln);
    int (*gdone)(void *obj);
    int consumed;
} FzTaskH;

/* Handle wrappers are 48 bytes and a burst makes one per task: in k4 that was
   200,000 malloc/free pairs, 11 ms of the 28 ms the run takes. Keep a small
   per-thread free list; anything above the cap goes back to libc so a program
   that made a million handles does not hold them forever. */
#define FZ_TASKH_CACHE 1024
static __thread FzTaskH *fz_taskh_free = NULL;
static __thread int fz_taskh_n = 0;

static FzTaskH *fz_taskh_alloc(void) {
    FzTaskH *h = fz_taskh_free;
    if (h) { fz_taskh_free = (FzTaskH *)h->obj; fz_taskh_n--; return h; }
    h = (FzTaskH *)malloc(sizeof(FzTaskH));
    if (!h) fz_oom();
    return h;
}

static void fz_taskh_release(FzTaskH *h) {
    if (fz_taskh_n < FZ_TASKH_CACHE) {
        h->obj = fz_taskh_free;
        fz_taskh_free = h;
        fz_taskh_n++;
    } else {
        free(h);
    }
}

static FzTaskH *fz_task_handle(void *obj, void *(*gw)(void *), void (*gd)(void *),
                               void (*gs)(void *, const char *, int),
                               int (*gdn)(void *)) {
    FzTaskH *h = fz_taskh_alloc();
    h->obj = obj; h->gwait = gw; h->gdrop = gd; h->gsend = gs; h->gdone = gdn;
    h->consumed = 0;
    return h;
}

static void *fz_task_handle_wait_box(FzTaskH *h) {
    if (!h) { fprintf(stderr, "flowerzzz: wait on a null task\n"); exit(1); }
    if (h->consumed) { fprintf(stderr, "flowerzzz: task was already waited on\n"); exit(1); }
    void *box = h->gwait(h->obj);
    h->obj = NULL;
    h->consumed = 1;
    return box;
}

static void fz_task_handle_drop(FzTaskH *h) {
    if (!h) return;
    if (!h->consumed) h->gdrop(h->obj);
    fz_taskh_release(h);
}

/* send_off on a handle: start a task that was built but never launched. A
   second send, or a send after a wait, is a scheduling bug - say so. */
static void fz_task_handle_send(FzTaskH *h, const char *f, int ln) {
    if (!h) fz_panic("send_off on a task that is not there", f, ln);
    if (h->consumed) fz_panic("task was already waited on", f, ln);
    h->gsend(h->obj, f, ln);
}

static int fz_task_handle_done(FzTaskH *h) {
    if (!h) return 0;
    if (h->consumed) return 1;
    return h->gdone(h->obj) == 1;
}

/* the element freer for a FzPtrArr used as task[] */
static void fz_freeelem_task(void *p) { fz_task_handle_drop((FzTaskH *)p); }
/* the element freer for a FzArrArr whose elements are task[] (task[][]) */
static void fz_ptrarr_freeelem_task(void *p) { fz_ptrarr_free((FzPtrArr *)p, fz_freeelem_task); }

/* ---------------- horseback: a shared work queue ----------------
   `horseback f(x);` submits f(x) to this queue and carries on. The queue is
   one FIFO guarded by a mutex; whichever worker reaches it first takes the
   job, so a job always runs on a thread that is free rather than on a thread
   picked in advance. The pool is created on the first submit, so a program
   that never says horseback never starts a second thread and never pays for
   one. fz_pool_drain() is called at the end of main so no job is silently
   dropped; after that the workers are joined and the leak report is honest.
   Arguments are copied into the job before it is queued, so a job never
   reads a local that main has already left. */

typedef void (*fz_job_fn)(void *);

/* ---------------- the job queue ----------------
   Tasks are tiny and frequent, so a job is NOT a malloc'd node any more: the
   queue is a ring of (fn, arg) pairs with an overflow list for the rare case
   that the ring is full. */
#define FZ_QCAP 131072
typedef struct { fz_job_fn fn; void *arg; } FzQSlot;
static FzQSlot fz_q_ring[FZ_QCAP];
static unsigned fz_q_ri = 0, fz_q_wi = 0;
typedef struct FzQNode { fz_job_fn fn; void *arg; struct FzQNode *next; } FzQNode;
static FzQNode *fz_q_ov_head = NULL, *fz_q_ov_tail = NULL;

static pthread_mutex_t fz_q_lock  = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  fz_q_ready = PTHREAD_COND_INITIALIZER;
static pthread_cond_t  fz_q_idle  = PTHREAD_COND_INITIALIZER;
static long fz_q_pending = 0;
static long fz_q_n = 0;      /* jobs actually sitting in the queue (hint) */
static int  fz_q_quit = 0;
static int  fz_pool_started = 0;
static int  fz_pool_n = 0;
static int  fz_q_sleepers = 0;
/* A thread inside wait() is about to help, so a submit need not pay for a
   futex wake to hand the same job to a sleeping worker. */
static int  fz_waiting = 0;
/* set once any thread has parked in wait(); cleared when the queue backs up.
   While it is set, a submit does not wake a worker: the waiter is about to run
   the job itself, and a futex wake per task is what the old code spent 93% of
   its time on. A periodic wake (see FZ_SAFETY_WAKE) keeps a detached task from
   ever sitting behind a flag nobody clears. */
static int  fz_sticky = 0;
static int  fz_since_wait = 0;
#define FZ_SAFETY_WAKE 1024
#define FZ_MAX_THREADS 256
static pthread_t fz_pool[FZ_MAX_THREADS];

static int fz_thread_want(void) {
    /* precedence: FZ_THREADS env (runtime override) >
       FZ_DEFAULT_THREADS (baked in by `fz --threads N` at build time) >
       one worker per online core. */
    const char *e = getenv("FZ_THREADS");
    if (e && *e) {
        int v = atoi(e);
        if (v < 1) v = 1;
        if (v > FZ_MAX_THREADS) v = FZ_MAX_THREADS;
        return v;
    }
#ifdef FZ_DEFAULT_THREADS
    {
        int v = FZ_DEFAULT_THREADS;
        if (v < 1) v = 1;
        if (v > FZ_MAX_THREADS) v = FZ_MAX_THREADS;
        return v;
    }
#endif
    {
        long n = sysconf(_SC_NPROCESSORS_ONLN);
        if (n < 1) n = 1;
        if (n > FZ_MAX_THREADS) n = FZ_MAX_THREADS;
        return (int)n;
    }
}

/* take one job, caller holds fz_q_lock */
static int fz_q_pop_locked(fz_job_fn *fn, void **arg) {
    if (fz_q_ri != fz_q_wi) {
        __atomic_store_n(&fz_q_n, fz_q_n - 1, __ATOMIC_RELAXED);
        *fn = fz_q_ring[fz_q_ri].fn;
        *arg = fz_q_ring[fz_q_ri].arg;
        fz_q_ri = (fz_q_ri + 1) & (FZ_QCAP - 1);
        return 1;
    }
    if (fz_q_ov_head) {
        FzQNode *nd = fz_q_ov_head;
        fz_q_ov_head = nd->next;
        if (!fz_q_ov_head) fz_q_ov_tail = NULL;
        *fn = nd->fn; *arg = nd->arg;
        __atomic_store_n(&fz_q_n, fz_q_n - 1, __ATOMIC_RELAXED);
        free(nd);
        return 1;
    }
    return 0;
}

static int fz_q_has_locked(void) {
    return fz_q_ri != fz_q_wi || fz_q_ov_head != NULL;
}

/* take one job off the queue, or return 0 if there is none. The caller runs it
   and then calls fz_job_done(). Split out of the worker loop so that a thread
   blocked inside wait() can borrow work instead of sleeping on it. */
static int fz_pool_take(fz_job_fn *fn, void **arg) {
    int got;
    pthread_mutex_lock(&fz_q_lock);
    got = fz_q_pop_locked(fn, arg);
    pthread_mutex_unlock(&fz_q_lock);
    return got;
}

/* Take up to `max` jobs with ONE lock acquisition.
   A 200,000-task burst otherwise spends its time queueing on fz_q_lock: main
   pushes one job per lock and eight workers each pop one job per lock, so nine
   threads convoy on a single mutex and the whole thing gets slower with more
   workers (measured 73 ms on one thread vs 250 ms on eight). Popping a batch
   turns 200,000 lock round-trips per worker into ~3,000. */
#define FZ_BATCH 64
static int fz_pool_take_batch(fz_job_fn *fns, void **args, int max) {
    int k = 0;
    pthread_mutex_lock(&fz_q_lock);
    /* only hoard when there is a backlog: with eight jobs for eight workers a
       batch would let one worker swallow the whole queue and run it serially
       (k5 went from 0.117 s to 0.744 s that way). */
    if (fz_q_n <= 4 * fz_pool_n) max = 1;
    while (k < max && fz_q_pop_locked(&fns[k], &args[k])) k++;
    pthread_mutex_unlock(&fz_q_lock);
    return k;
}

static void fz_job_done(void) {
    /* the common case is "still other jobs pending": one atomic add, no lock */
    if (__atomic_sub_fetch(&fz_q_pending, 1, __ATOMIC_ACQ_REL) != 0) return;
    pthread_mutex_lock(&fz_q_lock);
    pthread_cond_broadcast(&fz_q_idle);
    pthread_mutex_unlock(&fz_q_lock);
}

static void fz_job_run2(fz_job_fn fn, void *arg) {
    fn(arg);
    fz_job_done();
}

/* Run somebody else's queued job if there is one. Returns 1 if it did work.
   A thread waiting on a task calls this in its idle time, which is what stops
   a nested `horseback` + `wait` from deadlocking on a small pool: the job it is
   waiting for is usually sitting in the queue behind it. */
static void fz_pool_submit_flush(void);

static int fz_pool_help(void) {
    fz_job_fn fn; void *arg;
    fz_pool_submit_flush();
    if (!fz_pool_started) return 0;
    if (!fz_pool_take(&fn, &arg)) return 0;
    fz_job_run2(fn, arg);
    return 1;
}

static int fz_task_any(FzTaskH **hs, int n, const char *f, int ln) {
    struct timespec rel;
    int idle = 0;
    fz_pool_submit_flush();
    for (;;) {
        int live = 0;
        for (int i = 0; i < n; i++) {
            FzTaskH *h = hs[i];
            if (!h || h->consumed) continue;
            int d = h->gdone(h->obj);
            if (d < 0)
                fz_panic("wait_any was given a task that was never sent off - "
                         "call send_off first", f, ln);
            if (d) return i;
            live = 1;
        }
        if (!live) return -1;
        /* Unlike wait(t), stealing a queued job here would run one task to
           completion before looking at the others, which defeats the point:
           report whichever really finished first. The workers do the work;
           only step in if the queue has sat untouched for a while, which is
           how a one-thread pool waiting on itself still makes progress. */
        rel.tv_sec = 0; rel.tv_nsec = 250000;
        nanosleep(&rel, NULL);
        if (++idle >= 16) { idle = 0; fz_pool_help(); }
    }
}

/* spin for a while before sleeping: a burst of tiny tasks then costs no futex
   wake at all, which is what makes the k4-style loop fast. */
#define FZ_SPIN_ITERS 3000
#if defined(__x86_64__) || defined(__i386__)
#define FZ_PAUSE() __builtin_ia32_pause()
#else
#define FZ_PAUSE() ((void)0)
#endif
static void *fz_worker(void *ignored) {
    (void)ignored;
    fz_job_fn bf[FZ_BATCH];
    void *ba[FZ_BATCH];
    for (;;) {
        fz_job_fn fn; void *arg;
        int spun = 0;
        for (;;) {
            /* while a waiter is helping with a short queue, stay out of the
               way: a worker that wakes for every one of 200k one-task bursts
               just fights the thread that is going to run the job anyway. */
            /* Only grab work directly when there is a real backlog. A short
               queue belongs to whoever is parked in wait() (it will run the
               job itself) or to the thread a cond_signal just woke, so a
               worker that piles in here just fights twenty copies of itself
               over the queue lock. */
            if (__atomic_load_n(&fz_q_n, __ATOMIC_RELAXED) > 0) {
                int nb = fz_pool_take_batch(bf, ba, FZ_BATCH);
                if (nb > 0) {
                    for (int bi = 0; bi < nb; bi++) fz_job_run2(bf[bi], ba[bi]);
                    spun = 0;
                    continue;
                }
            }
            /* a waiter is here and the queue is short: it will run the job.
               Spinning would only steal cores from it. */
            if (__atomic_load_n(&fz_waiting, __ATOMIC_RELAXED) > 0) break;
            if (++spun >= FZ_SPIN_ITERS) break;
            FZ_PAUSE();
        }
        pthread_mutex_lock(&fz_q_lock);
        fz_q_sleepers++;
        while (!fz_q_quit && !fz_q_has_locked())
            pthread_cond_wait(&fz_q_ready, &fz_q_lock);
        fz_q_sleepers--;
        int quit = (!fz_q_has_locked() && fz_q_quit);
        pthread_mutex_unlock(&fz_q_lock);
        if (quit) return NULL;         /* quit, and nothing left to do */
    }
}

/* the old condvar wait, kept for programs compiled against the previous
   codegen: block until *done, helping with queued work while we are here. */
static void fz_pool_wait_done(pthread_mutex_t *m, pthread_cond_t *c, int *done) {
    struct timespec ts;
    for (;;) {
        pthread_mutex_lock(m);
        if (*done) { pthread_mutex_unlock(m); return; }
        pthread_mutex_unlock(m);
        if (fz_pool_help()) continue;
        pthread_mutex_lock(m);
        if (*done) { pthread_mutex_unlock(m); return; }
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 1000000;         /* 1 ms */
        if (ts.tv_nsec >= 1000000000) { ts.tv_sec += 1; ts.tv_nsec -= 1000000000; }
        pthread_cond_timedwait(c, m, &ts);
        pthread_mutex_unlock(m);
    }
}

/* ---- the per-task done flag ----
   No mutex, no condvar, no futex: the worker publishes the result with a
   release store and the waiter spins on an acquire load.  Only after it has
   spun long enough to be sure nobody is going to run the job for it does the
   waiter start stealing work off the queue (which is also what keeps a
   nested horseback+wait alive on a one-thread pool). */
static void fz_task_finish(int *done) {
    __atomic_store_n(done, 1, __ATOMIC_RELEASE);
}
static int fz_task_flag(int *done) {
    fz_pool_submit_flush();
    return __atomic_load_n(done, __ATOMIC_ACQUIRE);
}
static void fz_task_wait_flag(int *done) {
    unsigned spins = 0;
    fz_pool_submit_flush();
    if (__atomic_load_n(done, __ATOMIC_ACQUIRE)) return;
    fz_waiting++;
    __atomic_store_n(&fz_sticky, 1, __ATOMIC_RELAXED);
    fz_since_wait = 0;
    for (;;) {
        if (__atomic_load_n(done, __ATOMIC_ACQUIRE)) break;
        /* our job is sitting in the queue: run it here rather than paying for
           a wake-up. This is the k4 case and it is the common one. */
        if (__atomic_load_n(&fz_q_n, __ATOMIC_RELAXED) > 0 && fz_pool_help()) {
            spins = 0;
            continue;
        }
        /* empty queue: a worker has it. Spin briefly (a pause is ~140 cycles
           on Skylake+, so keep this small) and then yield the core. */
        if (++spins < 64) { FZ_PAUSE(); continue; }
        sched_yield();
    }
    fz_waiting--;
}

/* the same for a handful of separate task variables, each with its own
   "is it done?" test compiled at the call site */
static int fz_pool_wait_any(int n, void **objs, int (**isdone)(void *),
                            const char *f, int ln) {
    struct timespec rel;
    int idle = 0;
    (void)f; (void)ln;
    for (;;) {
        for (int i = 0; i < n; i++) if (isdone[i](objs[i])) return i;
        rel.tv_sec = 0; rel.tv_nsec = 250000;
        nanosleep(&rel, NULL);
        if (++idle >= 16) { idle = 0; fz_pool_help(); }
    }
}

static void fz_pool_start(void) {
    if (fz_pool_started) return;
    fz_pool_started = 1;
    fz_pool_n = fz_thread_want();
    for (int i = 0; i < fz_pool_n; i++) {
        if (pthread_create(&fz_pool[i], NULL, fz_worker, NULL) != 0) {
            fz_pool_n = i;
            break;
        }
    }
    if (fz_pool_n == 0) {
        fprintf(stderr, "flowerzzz: could not start a worker thread\n");
        exit(70);
    }
}

/* ---- submit batching ----
   A burst of N horseback calls used to take fz_q_lock and signal the condvar
   once per task. In k4 that was 200,000 lock/unlock pairs and, because the
   workers had gone back to sleep between one-task arrivals, ~200,000 futex
   wakes at ~1 us each: 204 of the 245 ms the burst spent submitting. Jobs are
   now queued into a thread-local buffer and handed over 64 at a time, so the
   queue sees 3,125 lock acquisitions and 3,125 wakes instead of 200,000.
   The buffer is flushed by anything that can observe the queue: wait, done,
   wait_any, help, drain, shutdown. */
#define FZ_SUBMIT_BATCH 256
static __thread fz_job_fn fz_sb_fn[FZ_SUBMIT_BATCH];
static __thread void *fz_sb_arg[FZ_SUBMIT_BATCH];
static __thread int fz_sb_n = 0;

static void fz_pool_push_locked(fz_job_fn fn, void *arg) {
    __atomic_fetch_add(&fz_q_pending, 1, __ATOMIC_ACQ_REL);
    __atomic_store_n(&fz_q_n, fz_q_n + 1, __ATOMIC_RELAXED);
    if (((fz_q_wi + 1) & (FZ_QCAP - 1)) != fz_q_ri) {
        fz_q_ring[fz_q_wi].fn = fn;
        fz_q_ring[fz_q_wi].arg = arg;
        fz_q_wi = (fz_q_wi + 1) & (FZ_QCAP - 1);
    } else {
        FzQNode *nd = (FzQNode *)malloc(sizeof(FzQNode));
        if (!nd) fz_oom();
        nd->fn = fn; nd->arg = arg; nd->next = NULL;
        if (fz_q_ov_tail) fz_q_ov_tail->next = nd; else fz_q_ov_head = nd;
        fz_q_ov_tail = nd;
    }
}

static void fz_pool_submit_flush(void) {
    int n = fz_sb_n;
    if (n == 0) return;
    fz_sb_n = 0;
    fz_pool_start();
    pthread_mutex_lock(&fz_q_lock);
    for (int i = 0; i < n; i++) fz_pool_push_locked(fz_sb_fn[i], fz_sb_arg[i]);
    /* a waiter about to help will run these itself: waking a sleeper would be a
       syscall per task, which is exactly what the old code spent 93% of its
       time on. Only skip the wake when the queue is short and somebody is
       parked in wait() ready to drain it. One wake per batch now, not per job. */
    if (fz_q_pending > 8) __atomic_store_n(&fz_sticky, 0, __ATOMIC_RELAXED);
    if (n < FZ_SUBMIT_BATCH) {
        /* a short batch is usually one job per worker (k1..k5 send 8): one
           signal wakes one sleeper, so wake everybody instead */
        pthread_cond_broadcast(&fz_q_ready);
    } else if (!(fz_sticky && fz_q_pending <= 8) || (++fz_since_wait % FZ_SAFETY_WAKE) == 0) {
        pthread_cond_signal(&fz_q_ready);
    }
    pthread_mutex_unlock(&fz_q_lock);
}

static void fz_pool_submit(fz_job_fn fn, void *arg) {
    if (fz_sb_n == FZ_SUBMIT_BATCH) fz_pool_submit_flush();
    fz_sb_fn[fz_sb_n] = fn;
    fz_sb_arg[fz_sb_n] = arg;
    fz_sb_n++;
}

/* wait until every submitted job has finished */
static void fz_pool_drain(void) {
    fz_pool_submit_flush();      /* a job still in the submit buffer is a job */
    if (!fz_pool_started) return;
    pthread_mutex_lock(&fz_q_lock);
    __atomic_store_n(&fz_sticky, 0, __ATOMIC_RELAXED);
    pthread_cond_broadcast(&fz_q_ready);
    while (fz_q_pending > 0)
        pthread_cond_wait(&fz_q_idle, &fz_q_lock);
    pthread_mutex_unlock(&fz_q_lock);
}

/* drain, then tell the workers to go home and wait for them */
static void fz_pool_shutdown(void) {
    fz_pool_submit_flush();      /* same reason as drain: flush before the check */
    if (!fz_pool_started) return;
    fz_pool_drain();
    pthread_mutex_lock(&fz_q_lock);
    fz_q_quit = 1;
    pthread_cond_broadcast(&fz_q_ready);
    pthread_mutex_unlock(&fz_q_lock);
    for (int i = 0; i < fz_pool_n; i++) pthread_join(fz_pool[i], NULL);
    fz_task_reap();
    fz_pool_started = 0;
    fz_pool_n = 0;
}

/* the worker count: the live count once the pool has started, otherwise the
   number it *would* start with (env > baked default > cores). So a program can
   size its work before the first horseback. */
static int fz_pool_threads(void) {
    return fz_pool_started ? fz_pool_n : fz_thread_want();
}

/* fz_sleep — suspend the *calling* thread for ms milliseconds.

   This is the main thread, or a horseback worker, or a task: whoever calls it
   goes to sleep and nobody else does. The worker pool keeps running its other
   jobs while one worker naps, which is the whole point — a sleep inside a
   horseback body parks that one thread and leaves the rest of the pool
   spinning. nanosleep is used rather than usleep so sub-millisecond rounding
   and EINTR are handled: a signal that interrupts the nap re-enters with the
   remaining time instead of returning early. A negative or zero ms returns
   immediately (yield once, so a tight sleep(0) loop still lets other threads
   in). */
static void fz_sleep(long ms) {
    if (ms <= 0) {
        sched_yield();
        return;
    }
    struct timespec ts;
    ts.tv_sec  = ms / 1000;
    ts.tv_nsec = (ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {
        /* interrupted by a signal: ts now holds the time left, go again */
    }
}


/* ---------------- graphics (optional, -DFZ_GFX) ----------------
   SDL2 only. Plain flowerzzz programs never see this: the whole block is
   behind FZ_GFX, which the compiler defines only when --gfx is passed, and
   -lSDL2 is only added to the link line in that same case. A program that
   does not ask for graphics still links against libm and nothing else.

   The handle is an int, not a skeleton, on purpose. The fused checker resolves
   types while it emits C, so a new opaque type would mean new ownership rules;
   an int handle costs nothing and cannot be double-freed. lib/gfx.fz wraps it
   in a skeleton for people who want `canvas.rect(...)`.

   SDL picks its backend at runtime, so the same binary runs on X11, on Wayland
   natively (no XWayland), on KMSDRM from a bare console, and on `offscreen`
   for headless tests:  SDL_VIDEODRIVER=offscreen ./prog                       */
/* ---- post FX: anti-aliasing strength -----------------------------------
   fz_gfx_aa(amount): 0 = off (default), 0.5 subtle, 1.0 full.  Read by the
   GPU post chain (fz_aa_pass) and by the CPU post_fb path. */
static float fz_aa_amt = 0.0f;
static void fz_gfx_aa(double amount) {
    fz_aa_amt = (amount > 0.0) ? (float)amount : 0.0f;
    if (fz_aa_amt > 1.0f) fz_aa_amt = 1.0f;
}

#ifdef FZ_GFX
#include <SDL2/SDL.h>

static SDL_Window   *fz_gfx_win  = NULL;
static SDL_Renderer *fz_gfx_ren  = NULL;
static int           fz_gfx_live = 0;
static int           fz_gfx_quit = 0;
static uint64_t      fz_gfx_t0   = 0;
static int           fz_gfx_w    = 0;
static int           fz_gfx_frames = 0;
static int           fz_gfx_lmb_frame = -1;
static int           fz_gfx_h    = 0;

/* returns 1 on success, 0 on failure. calling twice is a no-op success. */
static int fz_gfx_begin(int w, int h, FzString *title) {
    if (fz_gfx_live) return 1;
    if (w <= 0 || h <= 0) return 0;
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) {
        fprintf(stderr, "fz: gfx: SDL_Init failed: %s\n", SDL_GetError());
        return 0;
    }
    fz_gfx_win = SDL_CreateWindow(title ? title->data : "flowerzzz",
                                  SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                  w, h, SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE);
    if (!fz_gfx_win) {
        fprintf(stderr, "fz: gfx: SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        return 0;
    }
    /* try the GPU, fall back to software — KMSDRM and offscreen often only
       offer the software path, and a slow frame beats no frame. */
    {
        /* FZ_VSYNC=0 drops PRESENTVSYNC (uncapped / no vblank stall).
           Default stays vsynced so a frame cannot tear or spin the CPU. */
        const char *vs = getenv("FZ_VSYNC");
        int vflag = SDL_RENDERER_ACCELERATED;
        if (!vs || atoi(vs) != 0) vflag |= SDL_RENDERER_PRESENTVSYNC;
        fz_gfx_ren = SDL_CreateRenderer(fz_gfx_win, -1, vflag);
    }
    if (!fz_gfx_ren) fz_gfx_ren = SDL_CreateRenderer(fz_gfx_win, -1, SDL_RENDERER_SOFTWARE);
    if (!fz_gfx_ren) {
        fprintf(stderr, "fz: gfx: SDL_CreateRenderer failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(fz_gfx_win);
        fz_gfx_win = NULL;
        SDL_Quit();
        return 0;
    }
    SDL_SetRenderDrawBlendMode(fz_gfx_ren, SDL_BLENDMODE_BLEND);
    /* logical coordinates: a HiDPI or resized drawable scales the frame
       instead of cropping it, so (w, h) always means the same thing. */
    SDL_RenderSetLogicalSize(fz_gfx_ren, w, h);
    fz_gfx_w = w; fz_gfx_h = h;
    fz_gfx_t0   = SDL_GetTicks64();
    fz_gfx_live = 1;
    fz_gfx_quit = 0;
    return 1;
}

static void fz_gfx_set(int r, int g, int b, int a) {
    if (!fz_gfx_ren) return;
    SDL_SetRenderDrawColor(fz_gfx_ren,
                           (Uint8)(r < 0 ? 0 : r > 255 ? 255 : r),
                           (Uint8)(g < 0 ? 0 : g > 255 ? 255 : g),
                           (Uint8)(b < 0 ? 0 : b > 255 ? 255 : b),
                           (Uint8)(a < 0 ? 0 : a > 255 ? 255 : a));
}

/* fill the whole frame. alpha is honoured, so clear(0,0,0,0) is transparent. */
static void fz_gfx_clear(int r, int g, int b, int a) {
    if (!fz_gfx_ren) return;
    fz_gfx_set(r, g, b, a);
    SDL_RenderFillRect(fz_gfx_ren, NULL);
}

static void fz_gfx_rect(int x, int y, int w, int h, int r, int g, int b, int a) {
    if (!fz_gfx_ren) return;
    SDL_Rect q;
    q.x = x; q.y = y; q.w = w; q.h = h;
    fz_gfx_set(r, g, b, a);
    SDL_RenderFillRect(fz_gfx_ren, &q);
}

/* Filled triangle, software scanline fill.
   SDL_RenderGeometry is not dependable everywhere (it returns 0 and draws
   nothing on the llvmpipe/GL path this box lands on), so the fill is done
   here: one horizontal SDL_RenderDrawLine per scanline, colour interpolated
   along the span.  Vertices are sorted by y, the long edge is walked against
   the two short ones, and the colour is taken at the span midpoint, which
   makes the result a smooth vertical gradient per face. */
static void fz_gfx_tri_rgb(float x1, float y1, float r1, float g1, float b1,
                           float x2, float y2, float r2, float g2, float b2,
                           float x3, float y3, float r3, float g3, float b3,
                           int a) {
    float tx, ty, tr, tg, tb;
    int y, ya, yb;
    if (!fz_gfx_ren) return;
    /* sort by y ascending */
    if (y1 > y2) { tx=x1;x1=x2;x2=tx; ty=y1;y1=y2;y2=ty; tr=r1;r1=r2;r2=tr; tg=g1;g1=g2;g2=tg; tb=b1;b1=b2;b2=tb; }
    if (y2 > y3) { tx=x2;x2=x3;x3=tx; ty=y2;y2=y3;y3=ty; tr=r2;r2=r3;r3=tr; tg=g2;g2=g3;g3=tg; tb=b2;b2=b3;b3=tb; }
    if (y1 > y2) { tx=x1;x1=x2;x2=tx; ty=y1;y1=y2;y2=ty; tr=r1;r1=r2;r2=tr; tg=g1;g1=g2;g2=tg; tb=b1;b1=b2;b2=tb; }
    if (y3 - y1 < 0.0001f) return;              /* zero-height: nothing to fill */
    ya = (int)y1; if (ya < 0) ya = 0;
    yb = (int)y3; if (yb > fz_gfx_h - 1) yb = fz_gfx_h - 1;
    for (y = ya; y <= yb; y++) {
        float fy = (float)y + 0.5f;
        float t = (fy - y1) / (y3 - y1);
        float xa = x1 + (x3 - x1) * t;
        float ra = r1 + (r3 - r1) * t, ga = g1 + (g3 - g1) * t, ba = b1 + (b3 - b1) * t;
        float xb, rb, gb, bb;
        if (fy <= y2) {
            float u = (fy - y1) / ((y2 - y1) < 0.0001f ? 0.0001f : (y2 - y1));
            xb = x1 + (x2 - x1) * u;
            rb = r1 + (r2 - r1) * u; gb = g1 + (g2 - g1) * u; bb = b1 + (b2 - b1) * u;
        } else {
            float u = (fy - y2) / ((y3 - y2) < 0.0001f ? 0.0001f : (y3 - y2));
            xb = x2 + (x3 - x2) * u;
            rb = r2 + (r3 - r2) * u; gb = g2 + (g3 - g2) * u; bb = b2 + (b3 - b2) * u;
        }
        float lx = xa < xb ? xa : xb, rx = xa < xb ? xb : xa;
        float lr = xa < xb ? ra : rb, lg = xa < xb ? ga : gb, lb = xa < xb ? ba : bb;
        float rr = xa < xb ? rb : ra, rg = xa < xb ? gb : ga, rbb = xa < xb ? bb : ba;
        int ix0 = (int)lx, ix1 = (int)rx;
        if (ix1 < 0 || ix0 > fz_gfx_w - 1) continue;
        if (ix0 < 0) ix0 = 0;
        if (ix1 > fz_gfx_w - 1) ix1 = fz_gfx_w - 1;
        if (ix1 < ix0) continue;
        /* colour at the clipped span midpoint */
        float m = (rx > lx) ? (((float)ix0 + (float)ix1) * 0.5f - lx) / (rx - lx) : 0.0f;
        if (m < 0.0f) m = 0.0f;
        if (m > 1.0f) m = 1.0f;
        SDL_SetRenderDrawColor(fz_gfx_ren,
            (Uint8)(lr + (rr - lr) * m), (Uint8)(lg + (rg - lg) * m),
            (Uint8)(lb + (rbb - lb) * m), (Uint8)a);
        SDL_RenderDrawLine(fz_gfx_ren, ix0, y, ix1, y);
    }
}

/* Filled triangle, flat colour. */
static void fz_gfx_tri(int x1, int y1, int x2, int y2, int x3, int y3,
                       int r, int g, int b, int a) {
    fz_gfx_tri_rgb((float)x1, (float)y1, (float)r, (float)g, (float)b,
                   (float)x2, (float)y2, (float)r, (float)g, (float)b,
                   (float)x3, (float)y3, (float)r, (float)g, (float)b, a);
}

/* Gouraud triangle: one colour per corner, interpolated down each scanline. */
static void fz_gfx_tri3(int x1, int y1, int x2, int y2, int x3, int y3,
                        int r1, int g1, int b1,
                        int r2, int g2, int b2,
                        int r3, int g3, int b3) {
    fz_gfx_tri_rgb((float)x1, (float)y1, (float)r1, (float)g1, (float)b1,
                   (float)x2, (float)y2, (float)r2, (float)g2, (float)b2,
                   (float)x3, (float)y3, (float)r3, (float)g3, (float)b3, 255);
}

/* blend mode for everything drawn after this call.
   0 = alpha blend (the default), 1 = additive (glow), 2 = multiply, 3 = off. */
static void fz_gfx_blend(int mode) {
    if (!fz_gfx_ren) return;
    SDL_BlendMode m = SDL_BLENDMODE_BLEND;
    if (mode == 1) m = SDL_BLENDMODE_ADD;
    else if (mode == 2) m = SDL_BLENDMODE_MOD;
    else if (mode == 3) m = SDL_BLENDMODE_NONE;
    SDL_SetRenderDrawBlendMode(fz_gfx_ren, m);
}

static void fz_gfx_pixel(int x, int y, int r, int g, int b, int a) {
    if (!fz_gfx_ren) return;
    fz_gfx_set(r, g, b, a);
    SDL_RenderDrawPoint(fz_gfx_ren, x, y);
}

/* ---- software framebuffer blit ------------------------------------------
   A rasterizer that calls SDL_RenderDrawPoint per texel is one SDL call per
   pixel: 64000 of them for a 320x200 fullscreen quad, and that is the whole
   frame. Instead the caller rasterizes into an int[] and hands the finished
   image over once. Each entry is 0xFF000000 | 0xRRGGBB for a covered pixel
   and 0 for an untouched one, so untouched texels stay transparent and the
   blit composites over whatever was already drawn. */
static SDL_Texture *fz_fb_tex = NULL;
static Uint32      *fz_fb_tmp = NULL;
static int          fz_fb_w = 0, fz_fb_h = 0;

/* ---- post on a caller-owned CPU framebuffer ------------------------------
   The gfx_post_* chain works on the window backbuffer (and pays for a
   GPU->CPU readback every frame).  This runs the same recipe - quarter-res
   bloom, vignette, contrast, saturation - on an int[] the caller already
   owns, so a game can post at its internal resolution and then blit once.
   Pixels that are 0 are left alone (0 means "untouched" to gfx_blit). */
static float *fz_pfb_bl  = NULL;
static float *fz_pfb_tmp = NULL;
static int    fz_pfb_cap = 0;

static int fz_band_cpu(void);
static void fz_band_run(void (*fn)(int, int), int bands);

/* ---- parallel composite pass -------------------------------------------
   fz_gfx_post_fb's final pass touches every pixel of the internal frame
   (2M at 1080p) and used to run on one core.  Same maths, banded across the
   pthread pool. */
static int *fz_pfb_d;
static int fz_pfb_w, fz_pfb_h, fz_pfb_sw, fz_pfb_sh;
static const float *fz_pfb_blp;
static float fz_pfb_cx, fz_pfb_cy, fz_pfb_invr2;
static float fz_pfb_cf, fz_pfb_sf, fz_pfb_vg, fz_pfb_bm;

static void fz_pfb_comp_band(int band, int bands) {
    int w = fz_pfb_w, h = fz_pfb_h, sw = fz_pfb_sw, sh = fz_pfb_sh;
    int *d = fz_pfb_d;
    const float *bl = fz_pfb_blp;
    float cx = fz_pfb_cx, cy = fz_pfb_cy, invr2 = fz_pfb_invr2;
    float cf = fz_pfb_cf, sf = fz_pfb_sf, vg = fz_pfb_vg, bm = fz_pfb_bm;
    int y = band * h / bands, y_end = (band + 1) * h / bands, x;
    if (y >= y_end) return;
    for (; y < y_end; y++) {
            float sy2 = ((float)y + 0.5f) * 0.25f - 0.5f;
            int y0 = (int)floorf(sy2), y1;
            float ty = sy2 - (float)y0;
            float dyv = (float)y - cy, dy2 = dyv * dyv;
            y1 = y0 + 1;
            if (y0 < 0) y0 = 0;
            if (y1 < 0) y1 = 0;
            if (y0 >= sh) y0 = sh - 1;
            if (y1 >= sh) y1 = sh - 1;
            for (x = 0; x < w; x++) {
                float sx2 = ((float)x + 0.5f) * 0.25f - 0.5f;
                int x0 = (int)floorf(sx2), x1, i00, i10, i01, i11, c, idx;
                float tx = sx2 - (float)x0;
                float w00, w10, w01, w11, br, bg, bb, r, g, b, kk, l, dxv;
                x1 = x0 + 1;
                if (x0 < 0) x0 = 0;
                if (x1 < 0) x1 = 0;
                if (x0 >= sw) x0 = sw - 1;
                if (x1 >= sw) x1 = sw - 1;
                idx = y * w + x;
                c = d[idx];
                if (c == 0) continue;
                i00 = (y0 * sw + x0) * 3;
                i10 = (y0 * sw + x1) * 3;
                i01 = (y1 * sw + x0) * 3;
                i11 = (y1 * sw + x1) * 3;
                w00 = (1.0f - tx) * (1.0f - ty);
                w10 = tx * (1.0f - ty);
                w01 = (1.0f - tx) * ty;
                w11 = tx * ty;
                br = bl[i00] * w00 + bl[i10] * w10 + bl[i01] * w01 + bl[i11] * w11;
                bg = bl[i00+1] * w00 + bl[i10+1] * w10 + bl[i01+1] * w01 + bl[i11+1] * w11;
                bb = bl[i00+2] * w00 + bl[i10+2] * w10 + bl[i01+2] * w01 + bl[i11+2] * w11;
                r = (float)((c >> 16) & 255);
                g = (float)((c >> 8) & 255);
                b = (float)(c & 255);
                r += br * bm; g += bg * bm; b += bb * bm;
                dxv = (float)x - cx;
                kk = 1.0f - vg * (dxv * dxv + dy2) * invr2;
                if (kk < 0.0f) kk = 0.0f;
                r *= kk; g *= kk; b *= kk;
                r = (r - 128.0f) * cf + 128.0f;
                g = (g - 128.0f) * cf + 128.0f;
                b = (b - 128.0f) * cf + 128.0f;
                l = r * 0.299f + g * 0.587f + b * 0.114f;
                r = l + (r - l) * sf;
                g = l + (g - l) * sf;
                b = l + (b - l) * sf;
                if (r < 0.0f) r = 0.0f; if (r > 255.0f) r = 255.0f;
                if (g < 0.0f) g = 0.0f; if (g > 255.0f) g = 255.0f;
                if (b < 0.0f) b = 0.0f; if (b > 255.0f) b = 255.0f;
                d[idx] = (int)(0xFF000000u | ((unsigned)(int)(r + 0.5f) << 16)
                                          | ((unsigned)(int)(g + 0.5f) << 8)
                                          | (unsigned)(int)(b + 0.5f));
            }
        }
}

/* ---- post FX: FXAA-style anti-aliasing ---------------------------------
   Luminance edge detect + directional blend (the FXAA 3.11 "console"
   recipe), banded across the pthread pool.  It runs on the composited
   frame - after grade, bloom and vignette - and before the HUD is drawn,
   so it smooths geometry and particles, not text.
   fz_gfx_aa(amount): 0 = off (default), 0.5 subtle, 1.0 full. */
static int  *fz_aa_src = NULL;
static int   fz_aa_cap = 0;
static const int *fz_aa_s;
static int  *fz_aa_d;
static int   fz_aa_w, fz_aa_h;
static float fz_aa_k;
static float *fz_aa_lp = NULL;   /* luma plane, filled once per frame */
static int    fz_aa_lcap = 0;

static inline float fz_aa_lum(int c) {
    return 0.299f * (float)((c >> 16) & 255)
         + 0.587f * (float)((c >> 8) & 255)
         + 0.114f * (float)(c & 255);
}

static inline int fz_aa_mix2(int a, int b, float wb) {
    float wa = 1.0f - wb;
    int r  = (int)((float)((a >> 16) & 255) * wa + (float)((b >> 16) & 255) * wb + 0.5f);
    int g  = (int)((float)((a >>  8) & 255) * wa + (float)((b >>  8) & 255) * wb + 0.5f);
    int bl = (int)((float)(a & 255) * wa + (float)(b & 255) * wb + 0.5f);
    return (int)(0xFF000000u | ((unsigned)r << 16) | ((unsigned)g << 8) | (unsigned)bl);
}

/* bilinear tap, clamped to the frame */
static inline int fz_aa_tap(const int *d, int w, int h, float x, float y) {
    int x0, y0, x1, y1, p00, p10, p01, p11;
    float fx, fy, w00, w10, w01, w11, r, g, b;
    if (x < 0.0f) x = 0.0f;
    if (y < 0.0f) y = 0.0f;
    if (x > (float)(w - 1)) x = (float)(w - 1);
    if (y > (float)(h - 1)) y = (float)(h - 1);
    x0 = (int)x; y0 = (int)y;
    x1 = x0 + 1 < w ? x0 + 1 : x0;
    y1 = y0 + 1 < h ? y0 + 1 : y0;
    fx = x - (float)x0; fy = y - (float)y0;
    w00 = (1.0f - fx) * (1.0f - fy); w10 = fx * (1.0f - fy);
    w01 = (1.0f - fx) * fy;          w11 = fx * fy;
    p00 = d[y0 * w + x0]; p10 = d[y0 * w + x1];
    p01 = d[y1 * w + x0]; p11 = d[y1 * w + x1];
    r = (float)((p00 >> 16) & 255) * w00 + (float)((p10 >> 16) & 255) * w10
      + (float)((p01 >> 16) & 255) * w01 + (float)((p11 >> 16) & 255) * w11;
    g = (float)((p00 >>  8) & 255) * w00 + (float)((p10 >>  8) & 255) * w10
      + (float)((p01 >>  8) & 255) * w01 + (float)((p11 >>  8) & 255) * w11;
    b = (float)(p00 & 255) * w00 + (float)(p10 & 255) * w10
      + (float)(p01 & 255) * w01 + (float)(p11 & 255) * w11;
    return (int)(0xFF000000u | ((unsigned)(int)(r + 0.5f) << 16)
                              | ((unsigned)(int)(g + 0.5f) << 8)
                              | (unsigned)(int)(b + 0.5f));
}

static void fz_aa_lp_band(int band, int bands) {
    const int *s = fz_aa_s;
    float *lp = fz_aa_lp;
    int w = fz_aa_w, h = fz_aa_h, x, y;
    int y0 = band * h / bands, y1 = (band + 1) * h / bands;
    for (y = y0; y < y1; y++) {
        const int *row = s + y * w;
        float *out = lp + y * w;
        for (x = 0; x < w; x++) out[x] = fz_aa_lum(row[x]);
    }
}

static void fz_aa_band(int band, int bands) {
    const int *s = fz_aa_s;
    int *d = fz_aa_d;
    int w = fz_aa_w, h = fz_aa_h, x, y;
    float k = fz_aa_k;
    const float *lp = fz_aa_lp;
    int y0 = band * h / bands, y1 = (band + 1) * h / bands;
    if (y0 >= y1) return;
    for (y = y0; y < y1; y++) {
        const int *row = s + y * w;
        const int *rn  = s + (y > 0 ? y - 1 : 0) * w;
        const int *rs  = s + (y < h - 1 ? y + 1 : h - 1) * w;
        const float *lrow = lp + y * w;
        const float *lrn  = lp + (y > 0 ? y - 1 : 0) * w;
        const float *lrs  = lp + (y < h - 1 ? y + 1 : h - 1) * w;
        int *out = d + y * w;
        for (x = 0; x < w; x++) {
            int c = row[x], xm = x > 0 ? x - 1 : 0, xp = x < w - 1 ? x + 1 : w - 1;
            float lm, ln, ls, lw, le, lnw, lne, lsw, lse;
            float lmin, lmax, range, thr, dirx, diry, reduce, adx, ady, mn, rcp, fx, fy;
            int rgbA, rgbB, b1, b2, t, res;
            float lb;
            lm = lrow[x];
            ln = lrn[x]; ls = lrs[x];
            lw = lrow[xm]; le = lrow[xp];
            lmin = lm; lmax = lm;
            if (ln < lmin) lmin = ln; if (ln > lmax) lmax = ln;
            if (ls < lmin) lmin = ls; if (ls > lmax) lmax = ls;
            if (lw < lmin) lmin = lw; if (lw > lmax) lmax = lw;
            if (le < lmin) lmin = le; if (le > lmax) lmax = le;
            range = lmax - lmin;
            thr = lmax * 0.125f;
            if (thr < 0.0833f) thr = 0.0833f;
            if (range < thr) { out[x] = c; continue; }
            lnw = lrn[xm]; lne = lrn[xp];
            lsw = lrs[xm]; lse = lrs[xp];
            dirx = -((lnw + lne) - (lsw + lse));
            diry =  ((lnw + lsw) - (lne + lse));
            reduce = (lnw + lne + lsw + lse) * 0.03125f;
            if (reduce < 0.0078125f) reduce = 0.0078125f;
            adx = dirx < 0.0f ? -dirx : dirx;
            ady = diry < 0.0f ? -diry : diry;
            mn = adx < ady ? adx : ady;
            rcp = 1.0f / (mn + reduce);
            dirx *= rcp; diry *= rcp;
            if (dirx >  8.0f) dirx =  8.0f;
            if (dirx < -8.0f) dirx = -8.0f;
            if (diry >  8.0f) diry =  8.0f;
            if (diry < -8.0f) diry = -8.0f;
            dirx *= 0.125f; diry *= 0.125f;
            fx = (float)x; fy = (float)y;
            rgbA = fz_aa_mix2(
                fz_aa_tap(s, w, h, fx + dirx * (1.0f / 3.0f - 0.5f), fy + diry * (1.0f / 3.0f - 0.5f)),
                fz_aa_tap(s, w, h, fx + dirx * (2.0f / 3.0f - 0.5f), fy + diry * (2.0f / 3.0f - 0.5f)),
                0.5f);
            b1 = fz_aa_tap(s, w, h, fx - dirx * 0.5f, fy - diry * 0.5f);
            b2 = fz_aa_tap(s, w, h, fx + dirx * 0.5f, fy + diry * 0.5f);
            t = fz_aa_mix2(b1, b2, 0.5f);
            rgbB = fz_aa_mix2(rgbA, t, 0.5f);
            lb = fz_aa_lum(rgbB);
            res = (lb < lmin || lb > lmax) ? rgbA : rgbB;
            out[x] = (k < 1.0f) ? fz_aa_mix2(c, res, k) : res;
        }
    }
}

static void fz_aa_apply(int *d, int w, int h) {
    size_t n = (size_t)w * (size_t)h;
    int nb;
    if (fz_aa_amt <= 0.0f || !d) return;
    if ((size_t)fz_aa_cap < n) {
        free(fz_aa_src);
        fz_aa_src = (int *)malloc(n * sizeof(int));
        fz_aa_cap = fz_aa_src ? (int)n : 0;
        if (!fz_aa_cap) return;
    }
    if ((size_t)fz_aa_lcap < n) {
        free(fz_aa_lp);
        fz_aa_lp = (float *)malloc(n * sizeof(float));
        fz_aa_lcap = fz_aa_lp ? (int)n : 0;
        if (!fz_aa_lcap) return;
    }
    memcpy(fz_aa_src, d, n * sizeof(int));
    fz_aa_s = fz_aa_src; fz_aa_d = d; fz_aa_w = w; fz_aa_h = h;
    fz_aa_k = fz_aa_amt;
    nb = fz_band_cpu() * 4;
    if (nb > h) nb = h;
    if (nb < 1) nb = 1;
    fz_band_run(fz_aa_lp_band, nb);
    fz_band_run(fz_aa_band, nb);
}

static void fz_gfx_post_fb(FzIntArr *fb, int w, int h,
                           double vig, double contrast, double sat, double bloom) {
    int sw, sh, n3, x, y, i, k;
    int *d;
    float *bl, *tmp;
    if (!fb || !fb->d || w < 8 || h < 8) return;
    if (fb->len < w * h) return;
    d = fb->d;
    sw = (w + 3) / 4;
    sh = (h + 3) / 4;
    n3 = sw * sh * 3;
    if (fz_pfb_cap < n3) {
        free(fz_pfb_bl); free(fz_pfb_tmp);
        fz_pfb_bl  = (float *)malloc((size_t)n3 * sizeof(float));
        fz_pfb_tmp = (float *)malloc((size_t)n3 * sizeof(float));
        fz_pfb_cap = (fz_pfb_bl && fz_pfb_tmp) ? n3 : 0;
        if (!fz_pfb_cap) return;
    }
    bl = fz_pfb_bl; tmp = fz_pfb_tmp;

    /* bright pass: 4x box downsample, threshold on the brightest channel */
    for (y = 0; y < sh; y++) {
        for (x = 0; x < sw; x++) {
            float rr = 0.0f, gg = 0.0f, bb = 0.0f, cnt = 0.0f, mx, t = 0.0f;
            for (k = 0; k < 4; k++) {
                int py = y * 4 + k;
                if (py >= h) break;
                for (i = 0; i < 4; i++) {
                    int px = x * 4 + i, c;
                    if (px >= w) break;
                    c = d[py * w + px];
                    rr += (float)((c >> 16) & 255);
                    gg += (float)((c >> 8) & 255);
                    bb += (float)(c & 255);
                    cnt += 1.0f;
                }
            }
            if (cnt > 0.0f) { rr /= cnt; gg /= cnt; bb /= cnt; }
            mx = rr > gg ? rr : gg;
            if (bb > mx) mx = bb;
            if (mx > 232.0f) { t = (mx - 232.0f) / 23.0f; if (t > 1.0f) t = 1.0f; }
            i = (y * sw + x) * 3;
            bl[i] = rr * t; bl[i + 1] = gg * t; bl[i + 2] = bb * t;
        }
    }

    /* two separable box blurs, radius 2 at quarter res */
    for (k = 0; k < 2; k++) {
        for (y = 0; y < sh; y++) {
            for (x = 0; x < sw; x++) {
                float rr = 0.0f, gg = 0.0f, bb = 0.0f;
                for (i = -2; i <= 2; i++) {
                    int xx = (k == 0) ? x + i : x;
                    int yy = (k == 0) ? y : y + i;
                    int j;
                    if (xx < 0) xx = 0;
                    if (xx >= sw) xx = sw - 1;
                    if (yy < 0) yy = 0;
                    if (yy >= sh) yy = sh - 1;
                    j = (yy * sw + xx) * 3;
                    rr += bl[j]; gg += bl[j + 1]; bb += bl[j + 2];
                }
                i = (y * sw + x) * 3;
                tmp[i] = rr * 0.2f; tmp[i + 1] = gg * 0.2f; tmp[i + 2] = bb * 0.2f;
            }
        }
        memcpy(bl, tmp, (size_t)n3 * sizeof(float));
    }

    fz_pfb_d = d; fz_pfb_w = w; fz_pfb_h = h; fz_pfb_sw = sw; fz_pfb_sh = sh;
    fz_pfb_blp = bl;
    fz_pfb_cx = (float)w * 0.5f;
    fz_pfb_cy = (float)h * 0.5f;
    fz_pfb_invr2 = 1.0f / (fz_pfb_cx * fz_pfb_cx + fz_pfb_cy * fz_pfb_cy);
    fz_pfb_cf = (float)contrast; fz_pfb_sf = (float)sat;
    fz_pfb_vg = (float)vig;      fz_pfb_bm = (float)bloom;
    {
        int nb = fz_band_cpu() * 4;
        if (nb > h) nb = h;
        if (nb < 1) nb = 1;
        fz_band_run(fz_pfb_comp_band, nb);
    }
    fz_aa_apply(d, w, h);
}

/* ---- textured triangle scan-convert --------------------------------------
   Same math as Renderer.draw_tex_2d in lib/fz3d.fz (edge functions stepped
   across the row, 1/z depth, perspective-correct uv, tint), but in C so a
   full scene doesn't spend its life in checked array accesses and doubles
   that gcc can't fold.  fb is 0xAARRGGBB, zb holds 1/z depths. */
/* microsecond clock for the gfx_us() builtin */
static double fz_us_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e6 + (double)ts.tv_nsec / 1e3;
}

static void fz_gfx_tri_tex(FzIntArr *fb, FzFloatArr *zb, int w, int h,
                           double x0, double y0, double iz0, double uz0, double vz0,
                           double x1, double y1, double iz1, double uz1, double vz1,
                           double x2, double y2, double iz2, double uz2, double vz2,
                           FzIntArr *tpx, int tw, int th, int wrap,
                           int tr, int tg, int tb) {
    double area, inv_area, d0x, d0y, d1x, d1y, start_fx, start_fy, row_w0, row_w1;
    double lo, hi, ly, hy;
    int min_x, max_x, min_y, max_y, px, py;
    int *d, *tp;
    double *z;
    if (!fb || !zb || !tpx || !fb->d || !zb->d || !tpx->d) return;
    if (w <= 0 || h <= 0 || tw < 1 || th < 1) return;
    if (tpx->len < tw * th || fb->len < w * h || zb->len < w * h) return;
    area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
    if (fabs(area) < 0.0001) return;
    inv_area = 1.0 / area;
    lo = x0 < x1 ? x0 : x1; if (x2 < lo) lo = x2;
    hi = x0 > x1 ? x0 : x1; if (x2 > hi) hi = x2;
    ly = y0 < y1 ? y0 : y1; if (y2 < ly) ly = y2;
    hy = y0 > y1 ? y0 : y1; if (y2 > hy) hy = y2;
    lo = floor(lo); hi = ceil(hi); ly = floor(ly); hy = ceil(hy);
    if (lo < 0.0) lo = 0.0;
    if (ly < 0.0) ly = 0.0;
    if (hi > (double)(w - 1)) hi = (double)(w - 1);
    if (hy > (double)(h - 1)) hy = (double)(h - 1);
    min_x = (int)lo; max_x = (int)hi;
    min_y = (int)ly; max_y = (int)hy;
    if (min_x > max_x || min_y > max_y) return;
    d0x = (y1 - y2) * inv_area;
    d0y = (x2 - x1) * inv_area;
    d1x = (y2 - y0) * inv_area;
    d1y = (x0 - x2) * inv_area;
    start_fx = (double)min_x + 0.5;
    start_fy = (double)min_y + 0.5;
    row_w0 = ((x1 - start_fx) * (y2 - start_fy) - (y1 - start_fy) * (x2 - start_fx)) * inv_area;
    row_w1 = ((x2 - start_fx) * (y0 - start_fy) - (y2 - start_fy) * (x0 - start_fx)) * inv_area;
    d = fb->d; z = zb->d; tp = tpx->d;
    int ufast;
    /* Fast wrap.  When the triangle's UVs are non-negative (so truncation
       equals floor) and the texture is a power of two in both axes, the
       original "u -= floor(u); tx = (int)(u*tw); clamp" is exactly
       "(int)(u*tw) & (tw-1)": no floor(), no clamps, no subtraction.
       Everything else keeps the original path. */
    ufast = (tw > 0 && th > 0 && (tw & (tw - 1)) == 0 && (th & (th - 1)) == 0
             && uz0 >= 0.0 && uz1 >= 0.0 && uz2 >= 0.0
             && vz0 >= 0.0 && vz1 >= 0.0 && vz2 >= 0.0);
    for (py = min_y; py <= max_y; py++) {
        double w0 = row_w0, w1 = row_w1;
        int row_off = py * w;
        for (px = min_x; px <= max_x; px++) {
            double w2 = 1.0 - w0 - w1;
            if (w0 >= 0.0 && w1 >= 0.0 && w2 >= 0.0) {
                double iz = w0 * iz0 + w1 * iz1 + w2 * iz2;
                if (iz > 0.0) {
                    double depth = 1.0 / iz;
                    int idx = row_off + px;
                    if (depth < z[idx]) {
                        double u = (w0 * uz0 + w1 * uz1 + w2 * uz2) * depth;
                        double v = (w0 * vz0 + w1 * vz1 + w2 * vz2) * depth;
                        int tx, ty, c;
                        z[idx] = depth;
                        if (wrap == 0) {
                            if (ufast) {
                                tx = (int)((long long)(u * (double)tw) & (long long)(tw - 1));
                                ty = (int)((long long)(v * (double)th) & (long long)(th - 1));
                            } else {
                                u -= floor(u); v -= floor(v);
                                tx = (int)(u * (double)tw);
                                ty = (int)(v * (double)th);
                            }
                        } else {
                            if (u < 0.0) u = 0.0;
                            if (v < 0.0) v = 0.0;
                            if (u > 1.0) u = 1.0;
                            if (v > 1.0) v = 1.0;
                            tx = (int)(u * (double)tw);
                            ty = (int)(v * (double)th);
                        }
                        if (tx < 0) tx = 0;
                        if (tx >= tw) tx = tw - 1;
                        if (ty < 0) ty = 0;
                        if (ty >= th) ty = th - 1;
                        c = tp[ty * tw + tx];
                        d[idx] = (int)(0xFF000000u
                            | ((unsigned)((((c >> 16) & 255) * tr) / 255) << 16)
                            | ((unsigned)((((c >> 8) & 255) * tg) / 255) << 8)
                            | (unsigned)(((c & 255) * tb) / 255));
                    }
                }
            }
            w0 += d0x; w1 += d1x;
        }
        row_w0 += d0y; row_w1 += d1y;
    }
}

/* ==================== deferred triangle queue ====================
   Every triangle the scene wants drawn is pushed here instead of being
   scan-converted on the spot.  A flush then rasterises the whole queue in
   horizontal bands across the band pool.  Depth testing is order independent,
   so triangles may be processed in any order and in parallel.  */

typedef struct FzTri {
    int kind;                 /* 0 = flat lit, 1 = textured */
    int r, g, b;
    int wrap, tw, th;
    FzIntArr *tpx;
    double x0, y0, iz0, x1, y1, iz1, x2, y2, iz2;
    double p0, q0, r0, p1, q1, r1, p2, q2, r2;   /* flat: light x,y,d   tex: u,v,0 */
    double bias;                                 /* this triangle's shadow depth slack */
    double miny, maxy;
} FzTri;

/* One triangle queue per worker thread.  Painting is fanned out over the
   horseback pool, so each worker appends to its own slot and the band pass
   walks every slot.  No lock, no merge copy. */
#define FZ_TQ_SLOTS 64
typedef struct { FzTri *d; int n, cap; } FzTqSlot;
static FzTqSlot fz_tq_slots[FZ_TQ_SLOTS];
/* -1 = "never claimed": fz_tq_push falls back to slot 0 so the main thread
   works without calling begin().  A pool worker claims a slot once, on its
   first frame, and keeps it for the life of the process. */
static _Thread_local int fz_tq_slot = -1;
static int fz_tq_nslot = 1;
static int fz_tq_next = 1;

static int fz_tq_total(void) {
    int i, t = 0;
    for (i = 0; i < fz_tq_nslot; i++) t += fz_tq_slots[i].n;
    return t;
}
static void fz_tq_reset(void) {
    int i;
    for (i = 0; i < fz_tq_nslot; i++) fz_tq_slots[i].n = 0;
}

/* lighting state, set once per frame */
static FzFloatArr *fz_lit_map = NULL;
static int    fz_lit_res = 0;
static double fz_lit_bias = 0.002;
static double fz_lit_str = 1.0;
static int    fz_lit_soft = 1;
static int    fz_lit_on = 0;
static int    fz_lit_ao_on = 0;
static int    fz_lit_ao_taps = 2;
static double fz_lit_ao_bias = 0.02;
static double fz_lit_ao_rad = 0.5;
static double fz_lit_ao_str = 0.6;

static void fz_gfx_lit_begin(FzFloatArr *map, int res, double bias,
                             double strength, int soft) {
    fz_lit_map = map;
    fz_lit_res = res;
    fz_lit_bias = bias;
    fz_lit_str = strength;
    fz_lit_soft = soft;
    fz_lit_on = (map && map->d && res >= 16) ? 1 : 0;
}

static void fz_gfx_lit_ao(int on, int taps, double bias, double radius,
                          double strength) {
    fz_lit_ao_on = on;
    fz_lit_ao_taps = taps;
    fz_lit_ao_bias = bias;
    fz_lit_ao_rad = radius;
    fz_lit_ao_str = strength;
}

static int fz_lit_level(double fx, double fy, double fd, double bias) {
    int res = fz_lit_res, ix, iy, lvl;
    double f = 1.0;
    double sh_occ = 0.0;   /* how much the key light is blocked, 0..1 */
    const double *m;
    if (res < 16 || !fz_lit_map || !fz_lit_map->d) return 64;
    m = fz_lit_map->d;
    ix = (int)fx; iy = (int)fy;
    if (ix < 0 || ix >= res || iy < 0 || iy >= res) return 64;

    if (fz_lit_on) {
        double thresh = fd + bias;
        double occ = 0.0;
        if (fz_lit_soft <= 0) {
            if (m[iy * res + ix] > thresh) occ = 1.0;
        } else if (fz_lit_soft == 1) {
            double gx = fx - 0.5, gy = fy - 0.5;
            int x0 = (int)floor(gx), y0 = (int)floor(gy);
            double tx = gx - (double)x0, ty = gy - (double)y0;
            double wx0 = 1.0 - tx, wy0 = 1.0 - ty;
            int x1 = x0 + 1, y1 = y0 + 1;
            if (x0 >= 0 && x0 < res && y0 >= 0 && y0 < res)
                if (m[y0 * res + x0] > thresh) occ += wx0 * wy0;
            if (x1 >= 0 && x1 < res && y0 >= 0 && y0 < res)
                if (m[y0 * res + x1] > thresh) occ += tx * wy0;
            if (x0 >= 0 && x0 < res && y1 >= 0 && y1 < res)
                if (m[y1 * res + x0] > thresh) occ += wx0 * ty;
            if (x1 >= 0 && x1 < res && y1 >= 0 && y1 < res)
                if (m[y1 * res + x1] > thresh) occ += tx * ty;
        } else {
            int rad = fz_lit_soft - 1, hits = 0, taps = 0, oy, ox;
            if (rad > 3) rad = 3;
            for (oy = -rad; oy <= rad; oy++) {
                int sy = iy + oy;
                if (sy < 0 || sy >= res) continue;
                for (ox = -rad; ox <= rad; ox++) {
                    int sx = ix + ox;
                    if (sx < 0 || sx >= res) continue;
                    taps++;
                    if (m[sy * res + sx] > thresh) hits++;
                }
            }
            if (taps > 0) occ = (double)hits / (double)taps;
        }
        sh_occ = occ;
        f = 1.0 - fz_lit_str * occ;
    }

    if (fz_lit_ao_on) {
        int rad = fz_lit_ao_taps, occ = 0, taps = 0, oy, ox;
        int y0, y1, x0, x1;
        if (rad < 1) rad = 1;
        /* Clamp the kernel window once, then walk rows with a hoisted
           pointer: same tap set as the per-tap bounds checks, minus the
           multiply and two compares per tap. */
        y0 = iy - rad; y1 = iy + rad;
        x0 = ix - rad; x1 = ix + rad;
        if (y0 < 0) y0 = 0;
        if (y1 >= res) y1 = res - 1;
        if (x0 < 0) x0 = 0;
        if (x1 >= res) x1 = res - 1;
        for (oy = y0; oy <= y1; oy++) {
            const double *row = m + (size_t)oy * (size_t)res;
            taps += x1 - x0 + 1;
            for (ox = x0; ox <= x1; ox++) {
                double near = row[ox] - fd;
                if (near > fz_lit_ao_bias && near < fz_lit_ao_rad) occ++;
            }
        }
        /* AO samples the light's shadow map, so on a face the key light
         * already misses, the same texels read as occluders a second time
         * and the two terms stack into a near-black patch. Fade AO out by
         * the shadow occlusion so a shadowed face is darkened once, not
         * twice. A camera-space AO would be the proper fix - bigger change. */
        if (taps > 0) {
            double ao = 1.0 - fz_lit_ao_str * (double)occ / (double)taps;
            double w = 1.0 - sh_occ;
            f = f * (1.0 - (1.0 - ao) * w);
        }
    }

    lvl = (int)(f * 64.0);
    if (lvl < 0) lvl = 0;
    if (lvl > 64) lvl = 64;
    return lvl;
}

/* ---- band pool -------------------------------------------------------- */

#define FZ_BAND_MAX 64

static pthread_t       fz_band_th[FZ_BAND_MAX];
static pthread_mutex_t fz_band_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  fz_band_go = PTHREAD_COND_INITIALIZER;
static pthread_cond_t  fz_band_done = PTHREAD_COND_INITIALIZER;
static int  fz_band_n = 0;
static int  fz_band_gen = 0;
static int  fz_band_fin = 0;    /* atomic: bands finished this generation */
static int  fz_band_quit = 0;
static int  fz_band_bands = 1;
/* The band cursor and the completion counter are indexed by generation.
   A worker that is descheduled across a barrier must never touch the next
   generation's queue: with a single shared cursor it woke up, grabbed band 0
   of the NEW generation, and ran the OLD fn on it (bin_count running during
   bin_fill, or a stale merge reading half-written counts).  That is what
   dropped ~35% of the tile entries in the captured tear. */
#define FZ_BAND_GENS 64
static int  fz_band_next_g[FZ_BAND_GENS];
static int  fz_band_fin_g[FZ_BAND_GENS];
static void (*fz_band_fn)(int, int) = NULL;

static void *fz_band_worker(void *arg) {
    int id = (int)(intptr_t)arg;
    int seen = 0;
    for (;;) {
        void (*fn)(int, int);
        int bands;
        pthread_mutex_lock(&fz_band_mu);
        while (fz_band_gen == seen && !fz_band_quit)
            pthread_cond_wait(&fz_band_go, &fz_band_mu);
        if (fz_band_quit) { pthread_mutex_unlock(&fz_band_mu); break; }
        seen = fz_band_gen;
        fn = fz_band_fn;
        bands = fz_band_bands;
        pthread_mutex_unlock(&fz_band_mu);
        {   int slot = seen % FZ_BAND_GENS;
            for (;;) {
                int b;
                /* the generation moved on while we were parked here: the
                   queue in front of us is somebody else's now, so drop it */
                if (__atomic_load_n(&fz_band_gen, __ATOMIC_ACQUIRE) != seen) break;
                b = __atomic_fetch_add(&fz_band_next_g[slot], 1, __ATOMIC_RELAXED);
                if (b >= bands) break;
                fn(b, bands);
                __atomic_fetch_add(&fz_band_fin_g[slot], 1, __ATOMIC_RELEASE);
            }
        }
    }
    return NULL;
}

static int fz_band_cpu(void) {
    int n = (int)sysconf(_SC_NPROCESSORS_ONLN);
    if (n < 1) n = 1;
    if (n > FZ_BAND_MAX) n = FZ_BAND_MAX;
    return n;
}

/* Runs fn(band, bands) on `bands` bands across the pool.  band 0 is this
   thread, the rest are the persistent workers. */
static void fz_band_run(void (*fn)(int, int), int bands) {
    int i, n;
    if (bands <= 1) { fn(0, 1); return; }
    if (!fz_band_n) {
        n = fz_band_cpu() - 1;
        if (n > FZ_BAND_MAX - 1) n = FZ_BAND_MAX - 1;
        for (i = 0; i < n; i++) {
            if (pthread_create(&fz_band_th[i], NULL, fz_band_worker,
                               (void *)(intptr_t)(i + 1)) != 0) break;
        }
        fz_band_n = i;
    }
    /* 4x oversubscription from the callers must survive: the work-stealing
       loop in fz_band_worker is what balances dense bands. */
    if (bands <= 1) { fn(0, 1); return; }
    {   int mygen, slot;
    pthread_mutex_lock(&fz_band_mu);
    fz_band_fn = fn;
    fz_band_bands = bands;
    mygen = ++fz_band_gen;
    slot = mygen % FZ_BAND_GENS;
    __atomic_store_n(&fz_band_next_g[slot], 0, __ATOMIC_RELAXED);
    __atomic_store_n(&fz_band_fin_g[slot], 0, __ATOMIC_RELAXED);
    pthread_cond_broadcast(&fz_band_go);
    pthread_mutex_unlock(&fz_band_mu);
    for (;;) {
        int b = __atomic_fetch_add(&fz_band_next_g[slot], 1, __ATOMIC_RELAXED);
        if (b >= bands) break;
        fn(b, bands);
        __atomic_fetch_add(&fz_band_fin_g[slot], 1, __ATOMIC_RELEASE);
    }
    /* wait only for the bands that were actually handed out; a worker that
       has not woken yet simply finds an empty queue when it does. */
    {
        int spin = 0;
        while (__atomic_load_n(&fz_band_fin_g[slot], __ATOMIC_ACQUIRE) < bands) {
            if (++spin < 20000) {
#if defined(__x86_64__) || defined(__i386__)
                __builtin_ia32_pause();
#endif
            } else {
                sched_yield();
            }
        }
    }
    }
}

/* ---- rasterisers ------------------------------------------------------ */

static int  *fz_r_d = NULL;
static double *fz_r_z = NULL;
static int   fz_r_w = 0, fz_r_h = 0;

/* Per-pixel light-space coords written by the depth pass, and the half-res
   light grid built from them (1 byte per 2x2 block, bilinearly sampled). */
static double *fz_r_lx = NULL, *fz_r_ly = NULL, *fz_r_ld = NULL;
static float  *fz_r_lb = NULL;
static unsigned char *fz_r_lg = NULL;
static int fz_r_lgw = 0, fz_r_lgh = 0;
static int fz_r_lx_w = 0, fz_r_lx_h = 0;
static int fz_r_mode = 0;   /* 0 = lit per pixel, 1 = depth only, 2 = color only */
static int fz_r_lit = 0;    /* 1 when the frame is being lit at all */

/* Bilinear lookup into the half-res light grid.  The grid is one byte per
   2x2 pixel block, so this is four reads and three lerps per pixel instead
   of a shadow-map tap and an ambient-occlusion neighbourhood. */
static int fz_lgrid_at(int px, int py) {
    double gx = ((double)px + 0.5) * 0.5 - 0.5;
    double gy = ((double)py + 0.5) * 0.5 - 0.5;
    int x0 = (int)floor(gx), y0 = (int)floor(gy);
    int x1 = x0 + 1, y1 = y0 + 1;
    double tx = gx - (double)x0, ty = gy - (double)y0;
    int a, b, c, d;
    if (!fz_r_lg || fz_r_lgw < 1 || fz_r_lgh < 1) return 64;
    if (x0 < 0) x0 = 0; if (x0 > fz_r_lgw - 1) x0 = fz_r_lgw - 1;
    if (x1 < 0) x1 = 0; if (x1 > fz_r_lgw - 1) x1 = fz_r_lgw - 1;
    if (y0 < 0) y0 = 0; if (y0 > fz_r_lgh - 1) y0 = fz_r_lgh - 1;
    if (y1 < 0) y1 = 0; if (y1 > fz_r_lgh - 1) y1 = fz_r_lgh - 1;
    a = fz_r_lg[y0 * fz_r_lgw + x0];
    b = fz_r_lg[y0 * fz_r_lgw + x1];
    c = fz_r_lg[y1 * fz_r_lgw + x0];
    d = fz_r_lg[y1 * fz_r_lgw + x1];
    {
        double top = (double)a + ((double)b - (double)a) * tx;
        double bot = (double)c + ((double)d - (double)c) * tx;
        int v = (int)(top + (bot - top) * ty + 0.5);
        if (v < 0) v = 0;
        if (v > 64) v = 64;
        return v;
    }
}

static void fz_raster_flat(const FzTri *t, int by0, int by1) {
    double x0 = t->x0, y0 = t->y0, x1 = t->x1, y1 = t->y1, x2 = t->x2, y2 = t->y2;
    double area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
    double inv_area, d0x, d0y, d1x, d1y, sfx, sfy, row_w0, row_w1;
    double iz0 = t->iz0, iz1 = t->iz1, iz2 = t->iz2;
    double ltx0, lty0, ltd0, ltx1, lty1, ltd1, ltx2, lty2, ltd2;
    double atx0, atx1, aty0, aty1, atd0, atd1;
    int min_x, max_x, min_y, max_y, px, py, lit;
    int *d = fz_r_d;
    double *z = fz_r_z;
    int w = fz_r_w;

    if (fabs(area) < 0.0001) return;
    inv_area = 1.0 / area;

    min_x = (int)floor(x0 < x1 ? (x2 < x0 ? x2 : x0) : (x2 < x1 ? x2 : x1));
    max_x = (int)ceil(x0 > x1 ? (x2 > x0 ? x2 : x0) : (x2 > x1 ? x2 : x1));
    min_y = (int)floor(y0 < y1 ? (y2 < y0 ? y2 : y0) : (y2 < y1 ? y2 : y1));
    max_y = (int)ceil(y0 > y1 ? (y2 > y0 ? y2 : y0) : (y2 > y1 ? y2 : y1));
    if (min_x < 0) min_x = 0;
    if (min_y < 0) min_y = 0;
    if (max_x > w - 1) max_x = w - 1;
    if (max_y > fz_r_h - 1) max_y = fz_r_h - 1;
    if (min_y < by0) min_y = by0;
    if (max_y >= by1) max_y = by1 - 1;
    if (min_x > max_x || min_y > max_y) return;

    d0x = (y1 - y2) * inv_area;
    d0y = (x2 - x1) * inv_area;
    d1x = (y2 - y0) * inv_area;
    d1y = (x0 - x2) * inv_area;
    sfx = (double)min_x + 0.5;
    sfy = (double)min_y + 0.5;
    row_w0 = ((x1 - sfx) * (y2 - sfy) - (y1 - sfy) * (x2 - sfx)) * inv_area;
    row_w1 = ((x2 - sfx) * (y0 - sfy) - (y2 - sfy) * (x0 - sfx)) * inv_area;

    lit = fz_r_lit;
    ltx0 = t->p0 * iz0; ltx1 = t->p1 * iz1; ltx2 = t->p2 * iz2;
    lty0 = t->q0 * iz0; lty1 = t->q1 * iz1; lty2 = t->q2 * iz2;
    ltd0 = t->r0 * iz0; ltd1 = t->r1 * iz1; ltd2 = t->r2 * iz2;
    atx0 = ltx0 - ltx2; atx1 = ltx1 - ltx2;
    aty0 = lty0 - lty2; aty1 = lty1 - lty2;
    atd0 = ltd0 - ltd2; atd1 = ltd1 - ltd2;

    for (py = min_y; py <= max_y; py++) {
        double w0 = row_w0, w1 = row_w1;
        int row_off = py * w;
        for (px = min_x; px <= max_x; px++) {
            double w2 = 1.0 - w0 - w1;
            if (w0 >= 0.0 && w1 >= 0.0 && w2 >= 0.0) {
                double iz = w0 * iz0 + w1 * iz1 + w2 * iz2;
                if (iz > 0.0) {
                    double depth = 1.0 / iz;
                    int idx = row_off + px;
                    if (fz_r_mode == 1) {
                        /* depth only: the nearest surface also leaves behind
                           its light-space coords for the light grid */
                        if (depth < z[idx]) {
                            z[idx] = depth;
                            if (lit) {
                                fz_r_lx[idx] = (ltx2 + w0 * atx0 + w1 * atx1) * depth;
                                fz_r_ly[idx] = (lty2 + w0 * aty0 + w1 * aty1) * depth;
                                fz_r_ld[idx] = (ltd2 + w0 * atd0 + w1 * atd1) * depth;
                                fz_r_lb[idx] = (float)t->bias;
                            }
                        }
                    } else if (fz_r_mode == 2) {
                        /* color only: the zbuf is final, so a fragment belongs
                           to the visible surface when its depth matches */
                        if (depth <= z[idx] * (1.0 + 1e-9) + 1e-9) {
                            int lvl = fz_lgrid_at(px, py);
                            if (lvl >= 64) {
                                d[idx] = (int)(0xFF000000u | ((unsigned)t->r << 16) |
                                               ((unsigned)t->g << 8) | (unsigned)t->b);
                            } else if (lvl > 0) {
                                double f = (double)lvl * (1.0 / 64.0);
                                int rr = (int)((double)t->r * f);
                                int gg = (int)((double)t->g * f);
                                int bb = (int)((double)t->b * f);
                                if (rr < 0) rr = 0; if (rr > 255) rr = 255;
                                if (gg < 0) gg = 0; if (gg > 255) gg = 255;
                                if (bb < 0) bb = 0; if (bb > 255) bb = 255;
                                d[idx] = (int)(0xFF000000u | ((unsigned)rr << 16) |
                                               ((unsigned)gg << 8) | (unsigned)bb);
                            } else {
                                d[idx] = (int)0xFF000000u;
                            }
                        }
                    } else if (depth < z[idx]) {
                        z[idx] = depth;
                        if (lit) {
                            int lvl = fz_lit_level((ltx2 + w0 * atx0 + w1 * atx1) * depth,
                                                   (lty2 + w0 * aty0 + w1 * aty1) * depth,
                                                   (ltd2 + w0 * atd0 + w1 * atd1) * depth,
                                                   t->bias);
                            double f = (double)lvl * (1.0 / 64.0);
                            int rr = (int)((double)t->r * f);
                            int gg = (int)((double)t->g * f);
                            int bb = (int)((double)t->b * f);
                            if (rr < 0) rr = 0; if (rr > 255) rr = 255;
                            if (gg < 0) gg = 0; if (gg > 255) gg = 255;
                            if (bb < 0) bb = 0; if (bb > 255) bb = 255;
                            d[idx] = (int)(0xFF000000u | ((unsigned)rr << 16) |
                                           ((unsigned)gg << 8) | (unsigned)bb);
                        } else {
                            d[idx] = (int)(0xFF000000u | ((unsigned)t->r << 16) |
                                           ((unsigned)t->g << 8) | (unsigned)t->b);
                        }
                    }
                }
            }
            w0 += d0x; w1 += d1x;
        }
        row_w0 += d0y; row_w1 += d1y;
    }
}

static void fz_raster_tex(const FzTri *t, int by0, int by1) {
    double x0 = t->x0, y0 = t->y0, x1 = t->x1, y1 = t->y1, x2 = t->x2, y2 = t->y2;
    double iz0 = t->iz0, iz1 = t->iz1, iz2 = t->iz2;
    double uz0 = t->p0, uz1 = t->p1, uz2 = t->p2;
    double vz0 = t->q0, vz1 = t->q1, vz2 = t->q2;
    double area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
    double inv_area, d0x, d0y, d1x, d1y, sfx, sfy, row_w0, row_w1;
    int min_x, max_x, min_y, max_y, px, py;
    int *d = fz_r_d, *tp = t->tpx ? t->tpx->d : NULL;
    double *z = fz_r_z;
    int w = fz_r_w, tw = t->tw, th = t->th, wrap = t->wrap;
    int ufast;

    if (!tp) return;
    if (fabs(area) < 0.0001) return;
    inv_area = 1.0 / area;

    min_x = (int)floor(x0 < x1 ? (x2 < x0 ? x2 : x0) : (x2 < x1 ? x2 : x1));
    max_x = (int)ceil(x0 > x1 ? (x2 > x0 ? x2 : x0) : (x2 > x1 ? x2 : x1));
    min_y = (int)floor(y0 < y1 ? (y2 < y0 ? y2 : y0) : (y2 < y1 ? y2 : y1));
    max_y = (int)ceil(y0 > y1 ? (y2 > y0 ? y2 : y0) : (y2 > y1 ? y2 : y1));
    if (min_x < 0) min_x = 0;
    if (min_y < 0) min_y = 0;
    if (max_x > w - 1) max_x = w - 1;
    if (max_y > fz_r_h - 1) max_y = fz_r_h - 1;
    if (min_y < by0) min_y = by0;
    if (max_y >= by1) max_y = by1 - 1;
    if (min_x > max_x || min_y > max_y) return;

    d0x = (y1 - y2) * inv_area;
    d0y = (x2 - x1) * inv_area;
    d1x = (y2 - y0) * inv_area;
    d1y = (x0 - x2) * inv_area;
    sfx = (double)min_x + 0.5;
    sfy = (double)min_y + 0.5;
    row_w0 = ((x1 - sfx) * (y2 - sfy) - (y1 - sfy) * (x2 - sfx)) * inv_area;
    row_w1 = ((x2 - sfx) * (y0 - sfy) - (y2 - sfy) * (x0 - sfx)) * inv_area;

    /* Fast wrap: non-negative UVs + power-of-two texture means the original
       "u -= floor(u); tx=(int)(u*tw); clamp" is exactly "(int)(u*tw) & (tw-1)".
       Everything else keeps the original path. */
    ufast = (tw > 0 && th > 0 && (tw & (tw - 1)) == 0 && (th & (th - 1)) == 0
             && uz0 >= 0.0 && uz1 >= 0.0 && uz2 >= 0.0
             && vz0 >= 0.0 && vz1 >= 0.0 && vz2 >= 0.0);

    for (py = min_y; py <= max_y; py++) {
        double w0 = row_w0, w1 = row_w1;
        int row_off = py * w;
        for (px = min_x; px <= max_x; px++) {
            double w2 = 1.0 - w0 - w1;
            if (w0 >= 0.0 && w1 >= 0.0 && w2 >= 0.0) {
                double iz = w0 * iz0 + w1 * iz1 + w2 * iz2;
                if (iz > 0.0) {
                    double depth = 1.0 / iz;
                    int idx = row_off + px;
                    if (fz_r_mode == 1) {
                        if (depth < z[idx]) z[idx] = depth;
                    } else if (fz_r_mode == 2) {
                        if (depth <= z[idx] * (1.0 + 1e-9) + 1e-9) {
                            double u = (w0 * uz0 + w1 * uz1 + w2 * uz2) * depth;
                            double v = (w0 * vz0 + w1 * vz1 + w2 * vz2) * depth;
                            int tx, ty, c;
                            if (wrap == 0 && ufast) {
                                tx = (int)((long long)(u * (double)tw) & (long long)(tw - 1));
                                ty = (int)((long long)(v * (double)th) & (long long)(th - 1));
                            } else {
                                if (wrap == 0) { u -= floor(u); v -= floor(v); }
                                else {
                                    if (u < 0.0) u = 0.0; if (u > 1.0) u = 1.0;
                                    if (v < 0.0) v = 0.0; if (v > 1.0) v = 1.0;
                                }
                                tx = (int)(u * (double)tw);
                                ty = (int)(v * (double)th);
                                if (tx < 0) tx = 0; if (tx >= tw) tx = tw - 1;
                                if (ty < 0) ty = 0; if (ty >= th) ty = th - 1;
                            }
                            c = tp[ty * tw + tx];
                            if (c) {
                                int cr = (c >> 16) & 255, cg = (c >> 8) & 255, cb = c & 255;
                                cr = cr * t->r / 255;
                                cg = cg * t->g / 255;
                                cb = cb * t->b / 255;
                                d[idx] = (int)(0xFF000000u | ((unsigned)cr << 16) |
                                               ((unsigned)cg << 8) | (unsigned)cb);
                            }
                        }
                    } else if (depth < z[idx]) {
                        double u = (w0 * uz0 + w1 * uz1 + w2 * uz2) * depth;
                        double v = (w0 * vz0 + w1 * vz1 + w2 * vz2) * depth;
                        int tx, ty, c;
                        z[idx] = depth;
                        if (wrap == 0 && ufast) {
                            tx = (int)((long long)(u * (double)tw) & (long long)(tw - 1));
                            ty = (int)((long long)(v * (double)th) & (long long)(th - 1));
                        } else {
                            if (wrap == 0) { u -= floor(u); v -= floor(v); }
                            else {
                                if (u < 0.0) u = 0.0; if (u > 1.0) u = 1.0;
                                if (v < 0.0) v = 0.0; if (v > 1.0) v = 1.0;
                            }
                            tx = (int)(u * (double)tw);
                            ty = (int)(v * (double)th);
                            if (tx < 0) tx = 0; if (tx >= tw) tx = tw - 1;
                            if (ty < 0) ty = 0; if (ty >= th) ty = th - 1;
                        }
                        c = tp[ty * tw + tx];
                        if (c) {
                            int cr = (c >> 16) & 255, cg = (c >> 8) & 255, cb = c & 255;
                            cr = cr * t->r / 255;
                            cg = cg * t->g / 255;
                            cb = cb * t->b / 255;
                            d[idx] = (int)(0xFF000000u | ((unsigned)cr << 16) |
                                           ((unsigned)cg << 8) | (unsigned)cb);
                        }
                    }
                }
            }
            w0 += d0x; w1 += d1x;
        }
        row_w0 += d0y; row_w1 += d1y;
    }
}

static void fz_triq_band(int band, int bands) {
    int y0 = band * fz_r_h / bands;
    int y1 = (band + 1) * fz_r_h / bands;
    int i, q;
    if (y0 >= y1) return;
    for (q = 0; q < fz_tq_nslot; q++) {
        FzTri *qd = fz_tq_slots[q].d;
        int qn = fz_tq_slots[q].n;
        if (!qd) continue;
        for (i = 0; i < qn; i++) {
            FzTri *t = &qd[i];
            if (t->maxy < (double)y0 || t->miny >= (double)y1) continue;
            if (t->kind == 0) fz_raster_flat(t, y0, y1);
            else fz_raster_tex(t, y0, y1);
        }
    }
}

/* One band of the light grid: one evaluation per 2x2 pixel block. */
static void fz_lgrid_band(int band, int bands) {
    int y0 = band * fz_r_lgh / bands;
    int y1 = (band + 1) * fz_r_lgh / bands;
    int gx, gy;
    if (y0 >= y1) return;
    for (gy = y0; gy < y1; gy++) {
        int py = gy * 2 + 1;
        if (py >= fz_r_h) py = fz_r_h - 1;
        for (gx = 0; gx < fz_r_lgw; gx++) {
            int px = gx * 2 + 1;
            int idx;
            if (px >= fz_r_w) px = fz_r_w - 1;
            idx = py * fz_r_w + px;
            if (fz_r_z[idx] >= 1e6) {
                fz_r_lg[gy * fz_r_lgw + gx] = 64;
            } else {
                fz_r_lg[gy * fz_r_lgw + gx] =
                    (unsigned char)fz_lit_level(fz_r_lx[idx], fz_r_ly[idx],
                                                fz_r_ld[idx], (double)fz_r_lb[idx]);
            }
        }
    }
}

static FzTri *fz_tq_push(void) {
    int sl = fz_tq_slot;
    FzTqSlot *q = &fz_tq_slots[sl < 0 ? 0 : sl];
    if (q->n >= q->cap) {
        int nc = q->cap ? q->cap * 2 : 1024;
        FzTri *p = (FzTri *)realloc(q->d, (size_t)nc * sizeof(FzTri));
        if (!p) return NULL;
        q->d = p;
        q->cap = nc;
    }
    return &q->d[q->n++];
}

/* Called on a pool worker before it paints; gives the thread its own queue.
   The main thread keeps slot 0. */
static int fz_gfx_triq_worker_begin(void) {
    if (fz_tq_slot < 0) {
        int s = __atomic_fetch_add(&fz_tq_next, 1, __ATOMIC_RELAXED);
        if (s >= FZ_TQ_SLOTS) s = 0;
        fz_tq_slot = s;
        int cur = fz_tq_nslot;
        while (s + 1 > cur &&
               !__atomic_compare_exchange_n(&fz_tq_nslot, &cur, s + 1, 0,
                                            __ATOMIC_RELAXED, __ATOMIC_RELAXED)) { }
    }
    return fz_tq_slot;
}
/* The slot is kept, not released: the thread owns it for good. */
static void fz_gfx_triq_worker_end(void) { }

static void fz_gfx_triq_flat(double x0, double y0, double z0,
                             double x1, double y1, double z1,
                             double x2, double y2, double z2,
                             double lx0, double ly0, double ld0,
                             double lx1, double ly1, double ld1,
                             double lx2, double ly2, double ld2,
                             int r, int g, int b, double bias) {
    FzTri *t = fz_tq_push();
    double ly, hy;
    if (!t) return;
    t->bias = bias;
    t->kind = 0;
    t->r = r; t->g = g; t->b = b;
    t->wrap = 0; t->tw = 0; t->th = 0; t->tpx = NULL;
    t->x0 = x0; t->y0 = y0; t->x1 = x1; t->y1 = y1; t->x2 = x2; t->y2 = y2;
    t->iz0 = z0 != 0.0 ? 1.0 / z0 : 0.0;
    t->iz1 = z1 != 0.0 ? 1.0 / z1 : 0.0;
    t->iz2 = z2 != 0.0 ? 1.0 / z2 : 0.0;
    t->p0 = lx0; t->q0 = ly0; t->r0 = ld0;
    t->p1 = lx1; t->q1 = ly1; t->r1 = ld1;
    t->p2 = lx2; t->q2 = ly2; t->r2 = ld2;
    ly = y0 < y1 ? (y2 < y0 ? y2 : y0) : (y2 < y1 ? y2 : y1);
    hy = y0 > y1 ? (y2 > y0 ? y2 : y0) : (y2 > y1 ? y2 : y1);
    t->miny = ly; t->maxy = hy;
}


/* ---- paint: CPU geometry emission --------------------------------------
   The fz-level render_mesh/clip_and_draw_tri/project_and_draw_tri/shade_rgb
   path, ported to C.  Same maths, same order of operations, but the loop is
   fanned out over the band pool: fz pushes one job per visible entity, then
   one call runs them all.  Each worker appends into its own triangle queue
   (fz_tq_slot), so no locking and no merge. */

typedef struct { double x, y, z; } FzP3;

typedef struct {
    /* camera */
    int    w, h;
    double fov;
    double inv[12];             /* inverse view, 3x4 row major */
    /* shading */
    double uvx, uvy, uvz;       /* up, in view space */
    double lvx, lvy, lvz;       /* key light, view space */
    double fvx, fvy, fvz;       /* fill light, view space */
    double asr, asg, asb;       /* ambient sky */
    double agr, agg, agb;       /* ambient ground */
    double key, fill, spec, exposure;
    int    spec_pow;
    /* shadow */
    int    lit;                 /* shadow_ready && (shadows || ao) */
    double shadow_offset, sh_texel, shadow_bias;
    double sh_res, sh_inv;
    double sh_cx, sh_cy, sh_cz;
    double sh_rx, sh_ry, sh_rz;
    double sh_ux, sh_uy, sh_uz;
    double sh_lx, sh_ly, sh_lz;
} FzPaint;

static FzPaint fz_pt;

typedef struct {
    const double *verts; int nverts;
    const int    *tris;  int ntris;
    const int    *colors; int ncolors;
    double mv[12];
} FzPaintJob;

static FzPaintJob *fz_pj = NULL;
static int fz_pj_n = 0, fz_pj_cap = 0;

static void fz_gfx_paint_cam(int w, int h, double fov, FzFloatArr *inv) {
    int i;
    fz_pt.w = w; fz_pt.h = h; fz_pt.fov = fov;
    for (i = 0; i < 12 && inv && inv->d && i < inv->len; i++) fz_pt.inv[i] = inv->d[i];
}

static void fz_gfx_paint_light(double uvx, double uvy, double uvz,
                               double lvx, double lvy, double lvz,
                               double fvx, double fvy, double fvz,
                               double asr, double asg, double asb,
                               double agr, double agg, double agb,
                               double key, double fill, double spec,
                               int spec_pow, double exposure) {
    fz_pt.uvx = uvx; fz_pt.uvy = uvy; fz_pt.uvz = uvz;
    fz_pt.lvx = lvx; fz_pt.lvy = lvy; fz_pt.lvz = lvz;
    fz_pt.fvx = fvx; fz_pt.fvy = fvy; fz_pt.fvz = fvz;
    fz_pt.asr = asr; fz_pt.asg = asg; fz_pt.asb = asb;
    fz_pt.agr = agr; fz_pt.agg = agg; fz_pt.agb = agb;
    fz_pt.key = key; fz_pt.fill = fill; fz_pt.spec = spec;
    fz_pt.spec_pow = spec_pow; fz_pt.exposure = exposure;
}

static void fz_gfx_paint_shadow(int lit, double offset, double texel,
                                double bias, double res, double inv,
                                double cx, double cy, double cz,
                                double rx, double ry, double rz,
                                double ux, double uy, double uz,
                                double lx, double ly, double lz) {
    fz_pt.lit = lit;
    fz_pt.shadow_offset = offset; fz_pt.sh_texel = texel;
    fz_pt.shadow_bias = bias; fz_pt.sh_res = res; fz_pt.sh_inv = inv;
    fz_pt.sh_cx = cx; fz_pt.sh_cy = cy; fz_pt.sh_cz = cz;
    fz_pt.sh_rx = rx; fz_pt.sh_ry = ry; fz_pt.sh_rz = rz;
    fz_pt.sh_ux = ux; fz_pt.sh_uy = uy; fz_pt.sh_uz = uz;
    fz_pt.sh_lx = lx; fz_pt.sh_ly = ly; fz_pt.sh_lz = lz;
}

/* Hemisphere ambient + one key + one fill + Blinn-Phong specular. */
static void fz_paint_shade(double nx, double ny, double nz,
                           double *sh_r, double *sh_g, double *sh_b,
                           double *sh_spec) {
    /* hemisphere: 1 facing straight up, 0 facing straight down */
    double t = (nx * fz_pt.uvx + ny * fz_pt.uvy + nz * fz_pt.uvz) * 0.5 + 0.5;
    double ar, ag, ab, dl, df, lit, sp;
    if (t < 0.0) t = 0.0;
    if (t > 1.0) t = 1.0;
    ar = fz_pt.agr + (fz_pt.asr - fz_pt.agr) * t;
    ag = fz_pt.agg + (fz_pt.asg - fz_pt.agg) * t;
    ab = fz_pt.agb + (fz_pt.asb - fz_pt.agb) * t;

    dl = nx * fz_pt.lvx + ny * fz_pt.lvy + nz * fz_pt.lvz;
    if (dl < 0.0) dl = 0.0;
    df = nx * fz_pt.fvx + ny * fz_pt.fvy + nz * fz_pt.fvz;
    if (df < 0.0) df = 0.0;

    lit = fz_pt.key * dl + fz_pt.fill * df;

    /* Blinn-Phong: the camera looks down +Z, so the vector from the surface
       back to the eye is (0, 0, -1) and the half vector is light - (0,0,1). */
    sp = 0.0;
    if (fz_pt.spec > 0.0 && dl > 0.0) {
        double hx = fz_pt.lvx;
        double hy = fz_pt.lvy;
        double hz = fz_pt.lvz - 1.0;
        double hl = sqrt(hx * hx + hy * hy + hz * hz);
        if (hl > 0.0000001) {
            double nh = (nx * hx + ny * hy + nz * hz) / hl;
            if (nh > 0.0) {
                double p = 1.0;
                int k = 0;
                while (k < fz_pt.spec_pow) { p = p * nh; k++; }
                sp = fz_pt.spec * p;
            }
        }
    }

    *sh_r = (ar + lit) * fz_pt.exposure;
    *sh_g = (ag + lit) * fz_pt.exposure;
    *sh_b = (ab + lit) * fz_pt.exposure;
    *sh_spec = sp * fz_pt.exposure;
}

static FzP3 fz_paint_near(FzP3 a, FzP3 b, double nz) {
    double t = (nz - a.z) / (b.z - a.z);
    FzP3 r;
    r.x = a.x + t * (b.x - a.x);
    r.y = a.y + t * (b.y - a.y);
    r.z = nz;
    return r;
}

/* project_and_draw_tri: view-space triangle -> screen coords + light-space
   coords -> queue. */
static void fz_paint_project(FzP3 a, FzP3 b, FzP3 c, int r, int g, int bl,
                             double wnx, double wny, double wnz, double bias) {
    double half_w = (double)fz_pt.w * 0.5;
    double half_h = (double)fz_pt.h * 0.5;
    double aspect = (double)fz_pt.w / (double)fz_pt.h;
    double pf = fz_pt.fov / aspect;
    double sx0, sy0, sx1, sy1, sx2, sy2;
    double lx0 = 0.0, ly0 = 0.0, ld0 = 0.0;
    double lx1 = 0.0, ly1 = 0.0, ld1 = 0.0;
    double lx2 = 0.0, ly2 = 0.0, ld2 = 0.0;

    sx0 = (a.x * pf / a.z + 1.0) * half_w;
    sy0 = (1.0 - a.y * fz_pt.fov / a.z) * half_h;
    sx1 = (b.x * pf / b.z + 1.0) * half_w;
    sy1 = (1.0 - b.y * fz_pt.fov / b.z) * half_h;
    sx2 = (c.x * pf / c.z + 1.0) * half_w;
    sy2 = (1.0 - c.y * fz_pt.fov / c.z) * half_h;

    if (fz_pt.lit) {
        double off = fz_pt.shadow_offset * fz_pt.sh_texel;
        double onx = wnx * off, ony = wny * off, onz = wnz * off;
        double fres = fz_pt.sh_res;
        double inv = fz_pt.sh_inv * 0.5 * fres;
        double hf = 0.5 * fres;
        double dx, dy, dz, wx, wy, wz;
        const double *iv = fz_pt.inv;

        wx = iv[0] * a.x + iv[1] * a.y + iv[2] * a.z + iv[3] + onx;
        wy = iv[4] * a.x + iv[5] * a.y + iv[6] * a.z + iv[7] + ony;
        wz = iv[8] * a.x + iv[9] * a.y + iv[10] * a.z + iv[11] + onz;
        dx = wx - fz_pt.sh_cx; dy = wy - fz_pt.sh_cy; dz = wz - fz_pt.sh_cz;
        lx0 = (dx * fz_pt.sh_rx + dy * fz_pt.sh_ry + dz * fz_pt.sh_rz) * inv + hf;
        ly0 = (dx * fz_pt.sh_ux + dy * fz_pt.sh_uy + dz * fz_pt.sh_uz) * inv + hf;
        ld0 = dx * fz_pt.sh_lx + dy * fz_pt.sh_ly + dz * fz_pt.sh_lz;

        wx = iv[0] * b.x + iv[1] * b.y + iv[2] * b.z + iv[3] + onx;
        wy = iv[4] * b.x + iv[5] * b.y + iv[6] * b.z + iv[7] + ony;
        wz = iv[8] * b.x + iv[9] * b.y + iv[10] * b.z + iv[11] + onz;
        dx = wx - fz_pt.sh_cx; dy = wy - fz_pt.sh_cy; dz = wz - fz_pt.sh_cz;
        lx1 = (dx * fz_pt.sh_rx + dy * fz_pt.sh_ry + dz * fz_pt.sh_rz) * inv + hf;
        ly1 = (dx * fz_pt.sh_ux + dy * fz_pt.sh_uy + dz * fz_pt.sh_uz) * inv + hf;
        ld1 = dx * fz_pt.sh_lx + dy * fz_pt.sh_ly + dz * fz_pt.sh_lz;

        wx = iv[0] * c.x + iv[1] * c.y + iv[2] * c.z + iv[3] + onx;
        wy = iv[4] * c.x + iv[5] * c.y + iv[6] * c.z + iv[7] + ony;
        wz = iv[8] * c.x + iv[9] * c.y + iv[10] * c.z + iv[11] + onz;
        dx = wx - fz_pt.sh_cx; dy = wy - fz_pt.sh_cy; dz = wz - fz_pt.sh_cz;
        lx2 = (dx * fz_pt.sh_rx + dy * fz_pt.sh_ry + dz * fz_pt.sh_rz) * inv + hf;
        ly2 = (dx * fz_pt.sh_ux + dy * fz_pt.sh_uy + dz * fz_pt.sh_uz) * inv + hf;
        ld2 = dx * fz_pt.sh_lx + dy * fz_pt.sh_ly + dz * fz_pt.sh_lz;
    }

    {
        double area = (sx1 - sx0) * (sy2 - sy0) - (sy1 - sy0) * (sx2 - sx0);
        if (area < 0.0001 && area > -0.0001) return;
    }

    fz_gfx_triq_flat(sx0, sy0, a.z, sx1, sy1, b.z, sx2, sy2, c.z,
                     lx0, ly0, ld0, lx1, ly1, ld1, lx2, ly2, ld2,
                     r, g, bl, bias);
}

/* clip_and_draw_tri: near-plane clip, then project each piece. */
static void fz_paint_clip(FzP3 v0, FzP3 v1, FzP3 v2, int br, int bg, int bb) {
    const double near_z = 0.2;
    int in0 = v0.z >= near_z, in1 = v1.z >= near_z, in2 = v2.z >= near_z;
    double ax, ay, az, bx, by, bz, nx, ny, nz, nlen;
    double sh_r, sh_g, sh_b, sh_spec, tr, tg, tb;
    int r, g, b;
    double wnx, wny, wnz, dl, adl, sq, bias;

    if (!in0 && !in1 && !in2) return;

    ax = v1.x - v0.x; ay = v1.y - v0.y; az = v1.z - v0.z;
    bx = v2.x - v0.x; by = v2.y - v0.y; bz = v2.z - v0.z;
    nx = ay * bz - az * by;
    ny = az * bx - ax * bz;
    nz = ax * by - ay * bx;

    nlen = sqrt(nx * nx + ny * ny + nz * nz);
    if (nlen < 0.0000001) return;
    nx = nx / nlen; ny = ny / nlen; nz = nz / nlen;

    if (nx * v0.x + ny * v0.y + nz * v0.z >= 0.0) return;

    fz_paint_shade(nx, ny, nz, &sh_r, &sh_g, &sh_b, &sh_spec);

    tr = (double)br * sh_r + sh_spec * 255.0;
    tg = (double)bg * sh_g + sh_spec * 255.0;
    tb = (double)bb * sh_b + sh_spec * 255.0;
    r = (int)tr; g = (int)tg; b = (int)tb;
    if (r < 0) r = 0; if (r > 255) r = 255;
    if (g < 0) g = 0; if (g > 255) g = 255;
    if (b < 0) b = 0; if (b > 255) b = 255;

    /* shadow bias for this face: edge-on to the light needs more slack,
       and one shadow-map texel of depth is the floor */
    wnx = fz_pt.inv[0] * nx + fz_pt.inv[1] * ny + fz_pt.inv[2] * nz;
    wny = fz_pt.inv[4] * nx + fz_pt.inv[5] * ny + fz_pt.inv[6] * nz;
    wnz = fz_pt.inv[8] * nx + fz_pt.inv[9] * ny + fz_pt.inv[10] * nz;
    dl = wnx * fz_pt.sh_lx + wny * fz_pt.sh_ly + wnz * fz_pt.sh_lz;
    adl = dl < 0.0 ? -dl : dl;
    if (adl < 0.15) adl = 0.15;
    sq = 1.0 - dl * dl;
    if (sq < 0.0) sq = 0.0;
    bias = fz_pt.shadow_bias + fz_pt.sh_texel * sqrt(sq) / adl;

    if (in0 && in1 && in2) {
        fz_paint_project(v0, v1, v2, r, g, b, wnx, wny, wnz, bias);
        return;
    }
    if (in0 && !in1 && !in2) {
        FzP3 p1 = fz_paint_near(v0, v1, near_z);
        FzP3 p2 = fz_paint_near(v0, v2, near_z);
        fz_paint_project(v0, p1, p2, r, g, b, wnx, wny, wnz, bias);
        return;
    }
    if (in1 && !in0 && !in2) {
        FzP3 p0 = fz_paint_near(v1, v0, near_z);
        FzP3 p2 = fz_paint_near(v1, v2, near_z);
        fz_paint_project(p0, v1, p2, r, g, b, wnx, wny, wnz, bias);
        return;
    }
    if (in2 && !in0 && !in1) {
        FzP3 p0 = fz_paint_near(v2, v0, near_z);
        FzP3 p1 = fz_paint_near(v2, v1, near_z);
        fz_paint_project(p0, p1, v2, r, g, b, wnx, wny, wnz, bias);
        return;
    }
    if (!in0 && in1 && in2) {
        FzP3 p01 = fz_paint_near(v0, v1, near_z);
        FzP3 p02 = fz_paint_near(v0, v2, near_z);
        fz_paint_project(p01, v1, v2, r, g, b, wnx, wny, wnz, bias);
        fz_paint_project(p01, v2, p02, r, g, b, wnx, wny, wnz, bias);
        return;
    }
    if (!in1 && in0 && in2) {
        FzP3 p10 = fz_paint_near(v1, v0, near_z);
        FzP3 p12 = fz_paint_near(v1, v2, near_z);
        fz_paint_project(v0, p10, p12, r, g, b, wnx, wny, wnz, bias);
        fz_paint_project(v0, p12, v2, r, g, b, wnx, wny, wnz, bias);
        return;
    }
    if (!in2 && in0 && in1) {
        FzP3 p20 = fz_paint_near(v2, v0, near_z);
        FzP3 p21 = fz_paint_near(v2, v1, near_z);
        fz_paint_project(v0, v1, p21, r, g, b, wnx, wny, wnz, bias);
        fz_paint_project(v0, p21, p20, r, g, b, wnx, wny, wnz, bias);
        return;
    }
}

static void fz_paint_mesh(const double *verts, int nverts,
                          const int *tris, int ntris,
                          const int *colors, int ncolors,
                          const double *mv) {
    double m0 = mv[0], m1 = mv[1], m2 = mv[2], m3 = mv[3];
    double m4 = mv[4], m5 = mv[5], m6 = mv[6], m7 = mv[7];
    double m8 = mv[8], m9 = mv[9], m10 = mv[10], m11 = mv[11];
    int t;
    for (t = 0; t < ntris; t++) {
        int i0 = tris[t * 3] * 3, i1 = tris[t * 3 + 1] * 3, i2 = tris[t * 3 + 2] * 3;
        FzP3 a, b, c;
        if (i0 < 0 || i0 + 2 >= nverts) continue;
        if (i1 < 0 || i1 + 2 >= nverts) continue;
        if (i2 < 0 || i2 + 2 >= nverts) continue;
        if (t * 3 + 2 >= ncolors) break;
        a.x = m0 * verts[i0] + m1 * verts[i0 + 1] + m2 * verts[i0 + 2] + m3;
        a.y = m4 * verts[i0] + m5 * verts[i0 + 1] + m6 * verts[i0 + 2] + m7;
        a.z = m8 * verts[i0] + m9 * verts[i0 + 1] + m10 * verts[i0 + 2] + m11;
        b.x = m0 * verts[i1] + m1 * verts[i1 + 1] + m2 * verts[i1 + 2] + m3;
        b.y = m4 * verts[i1] + m5 * verts[i1 + 1] + m6 * verts[i1 + 2] + m7;
        b.z = m8 * verts[i1] + m9 * verts[i1 + 1] + m10 * verts[i1 + 2] + m11;
        c.x = m0 * verts[i2] + m1 * verts[i2 + 1] + m2 * verts[i2 + 2] + m3;
        c.y = m4 * verts[i2] + m5 * verts[i2 + 1] + m6 * verts[i2 + 2] + m7;
        c.z = m8 * verts[i2] + m9 * verts[i2 + 1] + m10 * verts[i2 + 2] + m11;
        fz_paint_clip(a, b, c, colors[t * 3], colors[t * 3 + 1], colors[t * 3 + 2]);
    }
}

static void fz_gfx_paint_begin(void) { fz_pj_n = 0; }

static void fz_gfx_paint_add(FzFloatArr *verts, FzIntArr *tris,
                             FzIntArr *colors, FzFloatArr *mv) {
    FzPaintJob *j;
    int i;
    if (!verts || !verts->d || !tris || !tris->d || !colors || !colors->d) return;
    if (!mv || !mv->d || mv->len < 12) return;
    if (fz_pj_n >= fz_pj_cap) {
        int nc = fz_pj_cap ? fz_pj_cap * 2 : 64;
        FzPaintJob *p = (FzPaintJob *)realloc(fz_pj, (size_t)nc * sizeof(FzPaintJob));
        if (!p) return;
        fz_pj = p; fz_pj_cap = nc;
    }
    j = &fz_pj[fz_pj_n++];
    j->verts = verts->d; j->nverts = verts->len;
    j->tris = tris->d;   j->ntris = tris->len / 3;
    j->colors = colors->d; j->ncolors = colors->len;
    for (i = 0; i < 12; i++) j->mv[i] = mv->d[i];
}

static void fz_paint_band(int band, int bands) {
    int i0 = band * fz_pj_n / bands;
    int i1 = (band + 1) * fz_pj_n / bands;
    int i;
    if (i0 >= i1) return;
    fz_gfx_triq_worker_begin();
    for (i = i0; i < i1; i++) {
        FzPaintJob *j = &fz_pj[i];
        fz_paint_mesh(j->verts, j->nverts, j->tris, j->ntris,
                      j->colors, j->ncolors, j->mv);
    }
}

static void fz_gfx_paint_run(int threads) {
    int bands;
    if (fz_pj_n <= 0) return;
    bands = threads > 0 ? threads : fz_band_cpu();
    if (bands < 1) bands = 1;
    if (fz_pj_n < 2) bands = 1;
    else {
        bands *= 4;
        if (bands > fz_pj_n) bands = fz_pj_n;
    }
    fz_band_run(fz_paint_band, bands);
    fz_pj_n = 0;
}

static void fz_gfx_triq_tex(double x0, double y0, double iz0, double u0, double v0,
                            double x1, double y1, double iz1, double u1, double v1,
                            double x2, double y2, double iz2, double u2, double v2,
                            FzIntArr *tpx, int tw, int th, int wrap,
                            int r, int g, int b) {
    FzTri *t = fz_tq_push();
    double ly, hy;
    if (!t) return;
    t->kind = 1;
    t->r = r; t->g = g; t->b = b;
    t->tpx = tpx; t->tw = tw; t->th = th; t->wrap = wrap;
    t->bias = 0.0;
    t->x0 = x0; t->y0 = y0; t->x1 = x1; t->y1 = y1; t->x2 = x2; t->y2 = y2;
    t->iz0 = iz0; t->iz1 = iz1; t->iz2 = iz2;
    t->p0 = u0; t->q0 = v0; t->r0 = 0.0;
    t->p1 = u1; t->q1 = v1; t->r1 = 0.0;
    t->p2 = u2; t->q2 = v2; t->r2 = 0.0;
    ly = y0 < y1 ? (y2 < y0 ? y2 : y0) : (y2 < y1 ? y2 : y1);
    hy = y0 > y1 ? (y2 > y0 ? y2 : y0) : (y2 > y1 ? y2 : y1);
    t->miny = ly; t->maxy = hy;
}


/* ---- shadow map pass -------------------------------------------------
   Same maths as World.shadow_add, done in C so the per-triangle setup and
   the edge walk are not paid for in generated code.  The basis is set once
   per frame by shadow_setup(); shadow_add() then rasterises a whole mesh. */

static double fz_sh_lx, fz_sh_ly, fz_sh_lz;
static double fz_sh_rx, fz_sh_ry, fz_sh_rz;
static double fz_sh_ux, fz_sh_uy, fz_sh_uz;
static double fz_sh_cx, fz_sh_cy, fz_sh_cz, fz_sh_inv;

static void fz_gfx_shadow_setup(double lx, double ly, double lz,
                                double rx, double ry, double rz,
                                double ux, double uy, double uz,
                                double cx, double cy, double cz,
                                double inv) {
    fz_sh_lx = lx; fz_sh_ly = ly; fz_sh_lz = lz;
    fz_sh_rx = rx; fz_sh_ry = ry; fz_sh_rz = rz;
    fz_sh_ux = ux; fz_sh_uy = uy; fz_sh_uz = uz;
    fz_sh_cx = cx; fz_sh_cy = cy; fz_sh_cz = cz;
    fz_sh_inv = inv;
}

static void fz_gfx_shadow_fill(FzFloatArr *buf, int n, double v) {
    int i;
    if (!buf || !buf->d) return;
    if (n > buf->len) n = buf->len;
    for (i = 0; i < n; i++) buf->d[i] = v;
}

/* The shadow pass is queued the same way the colour pass is: shadow_add()
   only transforms the triangle into light space and pushes it, then
   shadow_flush() rasterises the whole queue in horizontal bands across the
   worker pool.  Nearest-to-light wins, so bands cannot disagree. */

typedef struct FzShTri {
    double x[3], y[3], d[3];
    double minx, maxx, miny, maxy;
    double a0, b0, c0, a1, b1, c1, dd0, dd1;
    int min_x, max_x, min_y, max_y;
    int degenerate;
} FzShTri;

/* One shadow soup per worker thread, same slot index as the triangle queue. */
typedef struct { FzShTri *d; int n, cap; } FzSqSlot;
static FzSqSlot fz_sq_slots[FZ_TQ_SLOTS];

static int fz_sq_total(void) {
    int i, t = 0;
    for (i = 0; i < fz_tq_nslot; i++) t += fz_sq_slots[i].n;
    return t;
}
static void fz_sq_reset(void) {
    int i;
    for (i = 0; i < fz_tq_nslot; i++) fz_sq_slots[i].n = 0;
}
static FzFloatArr *fz_sh_buf = NULL;
static int fz_sh_res = 0;

static FzShTri *fz_sq_push(void) {
    FzSqSlot *q = &fz_sq_slots[fz_tq_slot < 0 ? 0 : fz_tq_slot];
    if (q->n >= q->cap) {
        int nc = q->cap ? q->cap * 2 : 256;
        FzShTri *p = (FzShTri *)realloc(q->d, (size_t)nc * sizeof(FzShTri));
        if (!p) return NULL;
        q->d = p;
        q->cap = nc;
    }
    return &q->d[q->n++];
}

/* The soup build for one mesh, in whatever thread calls it. */
static void fz_shadow_emit(const double *verts, int nverts,
                           const int *tris, int ntris, int tri_count,
                           const double *m, int res) {
    double fres, inv, cx, cy, cz;
    double lx, ly, lz, rx, ry, rz, ux, uy, uz;
    double m0 = m[0], m1 = m[1], m2 = m[2], m3 = m[3];
    double m4 = m[4], m5 = m[5], m6 = m[6], m7 = m[7];
    double m8 = m[8], m9 = m[9], m10 = m[10], m11 = m[11];
    int t;
    fres = (double)res;
    inv = fz_sh_inv; cx = fz_sh_cx; cy = fz_sh_cy; cz = fz_sh_cz;
    lx = fz_sh_lx; ly = fz_sh_ly; lz = fz_sh_lz;
    rx = fz_sh_rx; ry = fz_sh_ry; rz = fz_sh_rz;
    ux = fz_sh_ux; uy = fz_sh_uy; uz = fz_sh_uz;

    for (t = 0; t < tri_count; t++) {
        FzShTri *q;
        int k, i0, i1, i2;
        double area, inv_area;
        double fminx, fmaxx, fminy, fmaxy;
        if (t * 3 + 2 >= ntris * 3) break;
        i0 = tris[t * 3] * 3;
        i1 = tris[t * 3 + 1] * 3;
        i2 = tris[t * 3 + 2] * 3;
        if (i0 + 2 >= nverts || i1 + 2 >= nverts || i2 + 2 >= nverts) break;
        q = fz_sq_push();
        if (!q) return;
        for (k = 0; k < 3; k++) {
            int i = k == 0 ? i0 : (k == 1 ? i1 : i2);
            double vx = verts[i], vy = verts[i + 1], vz = verts[i + 2];
            double dx = m0 * vx + m1 * vy + m2 * vz + m3 - cx;
            double dy = m4 * vx + m5 * vy + m6 * vz + m7 - cy;
            double dz = m8 * vx + m9 * vy + m10 * vz + m11 - cz;
            q->x[k] = ((dx * rx + dy * ry + dz * rz) * inv * 0.5 + 0.5) * fres;
            q->y[k] = ((dx * ux + dy * uy + dz * uz) * inv * 0.5 + 0.5) * fres;
            q->d[k] = dx * lx + dy * ly + dz * lz;
        }
        area = (q->x[1] - q->x[0]) * (q->y[2] - q->y[0]) -
               (q->x[2] - q->x[0]) * (q->y[1] - q->y[0]);
        if (area > -0.000001 && area < 0.000001) { q->degenerate = 1; continue; }
        q->degenerate = 0;
        inv_area = 1.0 / area;
        fminx = q->x[0] < q->x[1] ? (q->x[2] < q->x[0] ? q->x[2] : q->x[0])
                                  : (q->x[2] < q->x[1] ? q->x[2] : q->x[1]);
        fmaxx = q->x[0] > q->x[1] ? (q->x[2] > q->x[0] ? q->x[2] : q->x[0])
                                  : (q->x[2] > q->x[1] ? q->x[2] : q->x[1]);
        fminy = q->y[0] < q->y[1] ? (q->y[2] < q->y[0] ? q->y[2] : q->y[0])
                                  : (q->y[2] < q->y[1] ? q->y[2] : q->y[1]);
        fmaxy = q->y[0] > q->y[1] ? (q->y[2] > q->y[0] ? q->y[2] : q->y[0])
                                  : (q->y[2] > q->y[1] ? q->y[2] : q->y[1]);
        q->min_x = (int)fminx - 1; q->max_x = (int)fmaxx + 1;
        q->min_y = (int)fminy - 1; q->max_y = (int)fmaxy + 1;
        if (q->min_x < 0) q->min_x = 0;
        if (q->min_y < 0) q->min_y = 0;
        if (q->max_x >= res) q->max_x = res - 1;
        if (q->max_y >= res) q->max_y = res - 1;
        if (q->min_x > q->max_x || q->min_y > q->max_y) { q->degenerate = 1; continue; }

        q->a0 = (q->y[1] - q->y[2]) * inv_area;
        q->b0 = (q->x[2] - q->x[1]) * inv_area;
        q->c0 = (q->x[1] * q->y[2] - q->x[2] * q->y[1]) * inv_area;
        q->a1 = (q->y[2] - q->y[0]) * inv_area;
        q->b1 = (q->x[0] - q->x[2]) * inv_area;
        q->c1 = (q->x[2] * q->y[0] - q->x[0] * q->y[2]) * inv_area;
        q->dd0 = q->d[0] - q->d[2];
        q->dd1 = q->d[1] - q->d[2];
        q->minx = (double)q->min_x; q->maxx = (double)q->max_x;
        q->miny = (double)q->min_y; q->maxy = (double)q->max_y;
    }
}

/* One job per shadow-casting entity; flushed as a band pass. */
typedef struct {
    const double *verts; int nverts;
    const int *tris; int ntris, tri_count;
    double m[12];
    int res;
} FzShJob;

static FzShJob *fz_sj = NULL;
static int fz_sj_n = 0, fz_sj_cap = 0;

static void fz_gfx_shadow_add(FzFloatArr *buf, int res,
                              FzFloatArr *verts, FzIntArr *tris, int tri_count,
                              double m0, double m1, double m2, double m3,
                              double m4, double m5, double m6, double m7,
                              double m8, double m9, double m10, double m11) {
    FzShJob *j;
    if (!buf || !buf->d || !verts || !verts->d || !tris || !tris->d) return;
    if (res < 16) res = 16;
    if (buf->len < res * res) return;
    fz_sh_buf = buf;
    fz_sh_res = res;
    if (fz_sj_n >= fz_sj_cap) {
        int nc = fz_sj_cap ? fz_sj_cap * 2 : 32;
        FzShJob *p = (FzShJob *)realloc(fz_sj, (size_t)nc * sizeof(FzShJob));
        if (!p) return;
        fz_sj = p; fz_sj_cap = nc;
    }
    j = &fz_sj[fz_sj_n++];
    j->verts = verts->d; j->nverts = verts->len;
    j->tris = tris->d; j->ntris = tris->len / 3; j->tri_count = tri_count;
    j->m[0] = m0; j->m[1] = m1; j->m[2] = m2; j->m[3] = m3;
    j->m[4] = m4; j->m[5] = m5; j->m[6] = m6; j->m[7] = m7;
    j->m[8] = m8; j->m[9] = m9; j->m[10] = m10; j->m[11] = m11;
    j->res = res;
}

static void fz_shadow_build_band(int band, int bands) {
    int i0 = band * fz_sj_n / bands;
    int i1 = (band + 1) * fz_sj_n / bands;
    int i;
    if (i0 >= i1) return;
    fz_gfx_triq_worker_begin();
    for (i = i0; i < i1; i++) {
        FzShJob *j = &fz_sj[i];
        fz_shadow_emit(j->verts, j->nverts, j->tris, j->ntris,
                       j->tri_count, j->m, j->res);
    }
}

static void fz_shadow_build_run(int threads) {
    int bands;
    if (fz_sj_n <= 0) return;
    bands = threads > 0 ? threads : fz_band_cpu();
    if (bands < 1) bands = 1;
    if (fz_sj_n < 2) bands = 1;
    else {
        bands *= 4;
        if (bands > fz_sj_n) bands = fz_sj_n;
    }
    fz_band_run(fz_shadow_build_band, bands);
    fz_sj_n = 0;
}

static void fz_shadow_band(int band, int bands) {
    int res = fz_sh_res, i, sl;
    int y0 = band * res / bands;
    int y1 = (band + 1) * res / bands;
    double *b = fz_sh_buf->d;
    if (y0 >= y1) return;
    for (sl = 0; sl < fz_tq_nslot; sl++) {
    FzShTri *qd = fz_sq_slots[sl].d;
    int qn = fz_sq_slots[sl].n;
    if (!qd) continue;
    for (i = 0; i < qn; i++) {
        FzShTri *q = &qd[i];
        int px, py, r0, r1;
        double fy, row_w0, row_w1;
        if (q->degenerate) continue;
        if (q->max_y < y0 || q->min_y >= y1) continue;
        r0 = q->min_y < y0 ? y0 : q->min_y;
        r1 = q->max_y >= y1 ? y1 - 1 : q->max_y;
        fy = (double)r0 + 0.5;
        row_w0 = q->c0 + q->b0 * fy + q->a0 * ((double)q->min_x + 0.5);
        row_w1 = q->c1 + q->b1 * fy + q->a1 * ((double)q->min_x + 0.5);
        for (py = r0; py <= r1; py++) {
            double w0 = row_w0, w1 = row_w1;
            int row = py * res;
            for (px = q->min_x; px <= q->max_x; px++) {
                if (w0 >= 0.0 && w1 >= 0.0 && w0 + w1 <= 1.0) {
                    double dv = q->d[2] + w0 * q->dd0 + w1 * q->dd1;
                    int idx = row + px;
                    if (dv > b[idx]) b[idx] = dv;
                }
                w0 += q->a0; w1 += q->a1;
            }
            row_w0 += q->b0; row_w1 += q->b1;
        }
    }
    }
}

static void fz_gfx_shadow_flush(FzFloatArr *buf, int res, int threads) {
    int bands;
    if (fz_sj_n > 0) fz_shadow_build_run(threads);
    if (!buf || !buf->d || fz_sq_total() <= 0) { fz_sq_reset(); return; }
    if (res < 16) res = 16;
    if (buf->len < res * res) { fz_sq_reset(); return; }
    fz_sh_buf = buf;
    fz_sh_res = res;
    bands = threads > 0 ? threads : fz_band_cpu();
    if (bands < 1) bands = 1;
    if (fz_sq_total() < 2) bands = 1;
    else {
        bands *= 4;
        if (bands > res) bands = res;
    }
    fz_band_run(fz_shadow_band, bands);
    fz_sq_reset();
}


static void fz_gfx_triq_flush(FzIntArr *fb, FzFloatArr *zb, int w, int h, int threads) {
    int bands;
    if (fz_tq_total() <= 0) return;
    if (!fb || !zb || !fb->d || !zb->d) { fz_tq_reset(); return; }
    if (fb->len < w * h || zb->len < w * h) { fz_tq_reset(); return; }
    fz_r_d = fb->d;
    fz_r_z = zb->d;
    fz_r_w = w;
    fz_r_h = h;
    bands = threads > 0 ? threads : fz_band_cpu();
    if (bands < 1) bands = 1;
    if (fz_tq_total() < 2) bands = 1; /* a 2-tri floor still fills 2M pixels */
    else {
        /* four bands per worker so a scene that is dense at the bottom of
           the screen and empty at the top still balances out */
        bands *= 4;
        if (bands > h) bands = h;
    }

    fz_r_lit = fz_lit_on || fz_lit_ao_on;
    if (!fz_r_lit) {
        /* nothing to light: one pass, depth and color together */
        fz_r_mode = 0;
        fz_band_run(fz_triq_band, bands);
        fz_tq_reset();
        return;
    }

    if (fz_lit_soft <= 0) {
        /* hard shadows: evaluate the light map per pixel in ONE pass.  The
           half-res grid + bilinear upsample rounds and shifts crisp shadow
           corners by 1-2 px, and a 2x2 block of a hard edge is a blur. */
        fz_r_mode = 0;
        fz_band_run(fz_triq_band, bands);
        fz_tq_reset();
        return;
    }

    /* ---- lit frame: depth pass, half-res light grid, color pass ---- */
    if (!fz_r_lx || fz_r_lx_w != w || fz_r_lx_h != h) {
        free(fz_r_lx); free(fz_r_ly); free(fz_r_ld); free(fz_r_lb);
        fz_r_lx = (double *)malloc((size_t)w * h * sizeof(double));
        fz_r_ly = (double *)malloc((size_t)w * h * sizeof(double));
        fz_r_ld = (double *)malloc((size_t)w * h * sizeof(double));
        fz_r_lb = (float *)malloc((size_t)w * h * sizeof(float));
        fz_r_lx_w = w; fz_r_lx_h = h;
    }
    if (!fz_r_lx || !fz_r_ly || !fz_r_ld || !fz_r_lb) { fz_tq_reset(); return; }
    fz_r_lgw = (w + 1) / 2;
    fz_r_lgh = (h + 1) / 2;
    if (!fz_r_lg) {
        fz_r_lg = (unsigned char *)malloc((size_t)fz_r_lgw * fz_r_lgh);
    } else {
        unsigned char *p = (unsigned char *)realloc(fz_r_lg,
                            (size_t)fz_r_lgw * fz_r_lgh);
        if (p) fz_r_lg = p;
    }
    if (!fz_r_lg) { fz_tq_reset(); return; }

    fz_r_mode = 1;
    fz_band_run(fz_triq_band, bands);
    fz_band_run(fz_lgrid_band, bands);
    fz_r_mode = 2;
    fz_band_run(fz_triq_band, bands);
    fz_r_mode = 0;
    fz_tq_reset();
}


static int fz_gfx_triq_count(void) { return fz_tq_total(); }
static void fz_gfx_triq_clear(void) { fz_tq_reset(); }

static FzIntArr *fz_blit_px = NULL;
static void fz_blit_band(int band, int bands) {
    int y0 = band * fz_fb_h / bands;
    int y1 = (band + 1) * fz_fb_h / bands;
    size_t i, e;
    if (y0 >= y1) return;
    i = (size_t)y0 * (size_t)fz_fb_w;
    e = (size_t)y1 * (size_t)fz_fb_w;
    for (; i < e; i++) {
        int c = fz_blit_px->d[i];
        fz_fb_tmp[i] = (c == 0) ? 0u : (Uint32)c;
    }
}

static void fz_gfx_blit(FzIntArr *px, int w, int h) {
    SDL_Rect dst;
    size_t n, i;
    if (!fz_gfx_ren || !px || w <= 0 || h <= 0) return;
    if (px->len < w * h) return;
    if (!fz_fb_tex || fz_fb_w != w || fz_fb_h != h) {
        if (fz_fb_tex) { SDL_DestroyTexture(fz_fb_tex); fz_fb_tex = NULL; }
        free(fz_fb_tmp); fz_fb_tmp = NULL;
        fz_fb_tex = SDL_CreateTexture(fz_gfx_ren, SDL_PIXELFORMAT_ARGB8888,
                                      SDL_TEXTUREACCESS_STREAMING, w, h);
        fz_fb_tmp = (Uint32 *)malloc((size_t)w * (size_t)h * 4);
        fz_fb_w = w; fz_fb_h = h;
        if (!fz_fb_tex || !fz_fb_tmp) return;
        SDL_SetTextureBlendMode(fz_fb_tex, SDL_BLENDMODE_BLEND);
    }
    n = (size_t)w * (size_t)h;
    (void)n; (void)i;
    /* the old copy into fz_fb_tmp was (c == 0) ? 0u : (Uint32)c - an identity
       on every 32-bit value, so the int[] goes straight to SDL and one whole
       frame-sized memcpy per frame disappears */
    SDL_UpdateTexture(fz_fb_tex, NULL, px->d, w * 4);
    dst.x = 0; dst.y = 0; dst.w = fz_gfx_w; dst.h = fz_gfx_h;
    SDL_RenderCopy(fz_gfx_ren, fz_fb_tex, NULL, &dst);
}


static void fz_gfx_line(int x1, int y1, int x2, int y2, int r, int g, int b, int a) {
    if (!fz_gfx_ren) return;
    fz_gfx_set(r, g, b, a);
    SDL_RenderDrawLine(fz_gfx_ren, x1, y1, x2, y2);
}

/* ---- post-processing -----------------------------------------------------
   Everything above draws straight to the SDL renderer, so a post chain has to
   go through system memory: gfx_post_capture() pulls the frame back into a CPU
   buffer, the gfx_post_* effects chew on it, and gfx_post_present() throws the
   result back up over the whole canvas.  Buffers are ARGB8888, so a pixel is
   one Uint32 and the shifts are free.  All of it runs at the renderer's OUTPUT
   size, so a resized or HiDPI window is handled without a resample.

   The convention every effect follows: they edit fz_post_px in place. */

static Uint32 *fz_post_px    = NULL;   /* the frame being worked on */
static Uint32 *fz_post_tmp   = NULL;   /* scratch A */
static Uint32 *fz_post_tmp2  = NULL;   /* scratch B */
static Uint32 *fz_post_prev  = NULL;   /* last presented frame (feedback) */
static SDL_Texture *fz_post_tex = NULL;
static int fz_post_w = 0, fz_post_h = 0;

static void fz_post_free(void) {
    free(fz_post_px); free(fz_post_tmp); free(fz_post_tmp2); free(fz_post_prev);
    fz_post_px = fz_post_tmp = fz_post_tmp2 = fz_post_prev = NULL;
    if (fz_post_tex) SDL_DestroyTexture(fz_post_tex);
    fz_post_tex = NULL;
    fz_post_w = fz_post_h = 0;
}

static int fz_post_ensure(void) {
    int ow = 0, oh = 0;
    if (!fz_gfx_ren) return 0;
    SDL_GetRendererOutputSize(fz_gfx_ren, &ow, &oh);
    if (ow <= 0 || oh <= 0) return 0;
    if (fz_post_px && fz_post_w == ow && fz_post_h == oh) return 1;
    fz_post_free();
    size_t n = (size_t)ow * (size_t)oh;
    fz_post_px   = (Uint32 *)malloc(n * 4);
    fz_post_tmp  = (Uint32 *)malloc(n * 4);
    fz_post_tmp2 = (Uint32 *)malloc(n * 4);
    fz_post_prev = (Uint32 *)calloc(n, 4);
    if (!fz_post_px || !fz_post_tmp || !fz_post_tmp2 || !fz_post_prev) { fz_post_free(); return 0; }
    fz_post_tex = SDL_CreateTexture(fz_gfx_ren, SDL_PIXELFORMAT_ARGB8888,
                                    SDL_TEXTUREACCESS_STREAMING, ow, oh);
    if (!fz_post_tex) { fz_post_free(); return 0; }
    fz_post_w = ow; fz_post_h = oh;
    return 1;
}

/* Pull the current render target into the post buffer.  1 on success, 0 if
   there is no canvas or the readback failed. */
static int fz_post_capture(void) {
    if (!fz_gfx_live || !fz_post_ensure()) return 0;
    if (SDL_RenderReadPixels(fz_gfx_ren, NULL, SDL_PIXELFORMAT_ARGB8888,
                             fz_post_px, fz_post_w * 4) != 0) return 0;
    size_t n = (size_t)fz_post_w * (size_t)fz_post_h;
    for (size_t i = 0; i < n; i++) fz_post_px[i] |= 0xFF000000u;
    return 1;
}

/* Push the post buffer back over the whole canvas.  The caller can keep
   drawing (HUD, weapon, text) on top of it afterwards. */
static void fz_post_present(void) {
    SDL_Rect dst;
    if (!fz_gfx_live || !fz_post_px || !fz_post_tex) return;
    SDL_UpdateTexture(fz_post_tex, NULL, fz_post_px, fz_post_w * 4);
    dst.x = 0; dst.y = 0; dst.w = fz_gfx_w; dst.h = fz_gfx_h;
    SDL_RenderCopy(fz_gfx_ren, fz_post_tex, NULL, &dst);
    memcpy(fz_post_prev, fz_post_px, (size_t)fz_post_w * fz_post_h * 4);
}

static inline Uint32 fz_pack(int r, int g, int b) {
    if (r < 0) r = 0; if (r > 255) r = 255;
    if (g < 0) g = 0; if (g > 255) g = 255;
    if (b < 0) b = 0; if (b > 255) b = 255;
    return 0xFF000000u | ((Uint32)r << 16) | ((Uint32)g << 8) | (Uint32)b;
}

/* One separable box blur, in place on buf.  tmp is scratch, same size.
   Running sums make it O(1) per pixel regardless of radius. */
static void fz_post_hpass(const Uint32 *src, Uint32 *dst, int w, int h, int r) {
    int win = 2 * r + 1;
    /* 1/win as 16.16 fixed point: an integer divide per channel per pixel was
       the whole cost of this loop (3 divides x ~921k px x 6 passes a frame). */
    int recip = 65536 / win;
    for (int y = 0; y < h; y++) {
        const Uint32 *row = src + (size_t)y * w;
        Uint32 *out = dst + (size_t)y * w;
        int sr = 0, sg = 0, sb = 0;
        for (int i = -r; i <= r; i++) {
            int x = i < 0 ? 0 : (i >= w ? w - 1 : i);
            Uint32 p = row[x];
            sr += (int)((p >> 16) & 255); sg += (int)((p >> 8) & 255); sb += (int)(p & 255);
        }
        for (int x = 0; x < w; x++) {
            out[x] = 0xFF000000u | ((Uint32)((sr * recip + 32768) >> 16) << 16)
                                 | ((Uint32)((sg * recip + 32768) >> 16) << 8)
                                 | (Uint32)((sb * recip + 32768) >> 16);
            int xo = x - r; if (xo < 0) xo = 0;
            int xn = x + r + 1; if (xn >= w) xn = w - 1;
            Uint32 po = row[xo], pn = row[xn];
            sr += (int)((pn >> 16) & 255) - (int)((po >> 16) & 255);
            sg += (int)((pn >> 8) & 255)  - (int)((po >> 8) & 255);
            sb += (int)(pn & 255)         - (int)(po & 255);
        }
    }
}

/* Blocked transpose of a w*h image into an h*w one.  Walking a column in
   place costs a cache miss per pixel; tiling 16x16 keeps both sides hot. */
static void fz_post_transpose(const Uint32 *src, Uint32 *dst, int w, int h) {
    enum { B = 16 };
    for (int y0 = 0; y0 < h; y0 += B) {
        int y1 = y0 + B < h ? y0 + B : h;
        for (int x0 = 0; x0 < w; x0 += B) {
            int x1 = x0 + B < w ? x0 + B : w;
            for (int y = y0; y < y1; y++)
                for (int x = x0; x < x1; x++)
                    dst[(size_t)x * h + y] = src[(size_t)y * w + x];
        }
    }
}

/* One separable box blur, in place on buf.  tmp is scratch, same size.
   Running sums make it O(1) per pixel regardless of radius.  The vertical
   half is run as a horizontal pass over the transposed image: the old
   column walk stepped w*4 bytes per pixel and missed cache every time. */
static void fz_post_box_at(Uint32 *buf, Uint32 *tmp, int w, int h, int r) {
    if (r < 1) return;
    fz_post_hpass(buf, tmp, w, h, r);      /* horizontal, w x h */
    fz_post_transpose(tmp, buf, w, h);     /* buf is now h x w */
    fz_post_hpass(buf, tmp, h, w, r);      /* what was the vertical pass */
    fz_post_transpose(tmp, buf, h, w);     /* back to w x h */
}

static void fz_post_box(Uint32 *buf, Uint32 *tmp, int r) {
    fz_post_box_at(buf, tmp, fz_post_w, fz_post_h, r);
}

/* Three box passes stack into something close enough to a gaussian. */
static void fz_post_blur(int radius) {
    if (!fz_post_px || radius < 1) return;
    for (int k = 0; k < 3; k++) fz_post_box(fz_post_px, fz_post_tmp, radius);
}

/* bloom: bright-pass, blur the brights, add them back.
   threshold 0..255 (what counts as "bright"), radius in px, intensity ~0.6-2.

   The glow is low-frequency, so the bright pass is built at 1/BLOOM_DS and
   blurred there, then bilinearly stretched back over the frame.  At full
   resolution this was 12 full-image sweeps (2 hpass + 2 transpose per box,
   3 boxes) = ~30 ms a frame at 1280x720, i.e. 90% of the whole frame. */
static void fz_post_bloom(int threshold, int radius, float intensity) {
    enum { BLOOM_DS = 4 };
    int w = fz_post_w, h = fz_post_h;
    if (!fz_post_px || radius < 1) return;
    int sw = (w + BLOOM_DS - 1) / BLOOM_DS;
    int sh = (h + BLOOM_DS - 1) / BLOOM_DS;
    Uint32 *small = fz_post_tmp2;    /* sw*sh <= w*h, safe to reuse */
    Uint32 *scr  = fz_post_tmp;
    int span = 255 - threshold;

    /* 1. bright pass, box-averaged down by BLOOM_DS */
    for (int sy = 0; sy < sh; sy++) {
        int y0 = sy * BLOOM_DS, y1 = y0 + BLOOM_DS; if (y1 > h) y1 = h;
        for (int sx = 0; sx < sw; sx++) {
            int x0 = sx * BLOOM_DS, x1 = x0 + BLOOM_DS; if (x1 > w) x1 = w;
            int sr = 0, sg = 0, sb = 0, cnt = 0;
            for (int y = y0; y < y1; y++) {
                const Uint32 *row = fz_post_px + (size_t)y * w;
                for (int x = x0; x < x1; x++) {
                    Uint32 p = row[x];
                    sr += (int)((p >> 16) & 255);
                    sg += (int)((p >> 8) & 255);
                    sb += (int)(p & 255);
                    cnt++;
                }
            }
            int r = sr / cnt, g = sg / cnt, b = sb / cnt;
            int m = r > g ? (r > b ? r : b) : (g > b ? g : b);
            if (m <= threshold || span <= 0) { small[(size_t)sy * sw + sx] = 0xFF000000u; continue; }
            float k = (float)(m - threshold) / (float)span;
            small[(size_t)sy * sw + sx] = fz_pack((int)(r * k), (int)(g * k), (int)(b * k));
        }
    }

    /* 2. three box passes, at the small size (radius scaled to match) */
    int sr_ = radius / BLOOM_DS; if (sr_ < 1) sr_ = 1;
    for (int k = 0; k < 3; k++) fz_post_box_at(small, scr, sw, sh, sr_);

    /* 3. upsample + add, separable and in 8.8 fixed point: horizontal into a
       mid buffer (w x sh), then vertical straight onto the frame.  A direct
       4-tap bilinear per pixel was 12 float multiplies + 2 floorf()s and cost
       more than the blur it was serving. */
    Uint32 *mid = small + (((size_t)sw * sh + 63) & ~(size_t)63);
    int *xtab = (int *)malloc(sizeof(int) * (size_t)w * 2);   /* ix, frac */
    if (!xtab) return;
    for (int x = 0; x < w; x++) {
        float fx = ((float)x + 0.5f) / BLOOM_DS - 0.5f;
        int ix = (int)floorf(fx);
        float tx = fx - (float)ix;
        if (ix < 0) { ix = 0; tx = 0.0f; }
        if (ix > sw - 2) { ix = sw - 2; tx = 1.0f; }
        if (ix < 0) ix = 0;
        xtab[x * 2] = ix;
        xtab[x * 2 + 1] = (int)(tx * 256.0f);
    }
    for (int sy = 0; sy < sh; sy++) {
        const Uint32 *srow = small + (size_t)sy * sw;
        Uint32 *mrow = mid + (size_t)sy * w;
        for (int x = 0; x < w; x++) {
            int ix = xtab[x * 2], tx = xtab[x * 2 + 1], it = 256 - tx;
            Uint32 a = srow[ix], b = srow[ix + 1];
            int r = (((int)((a >> 16) & 255) * it + (int)((b >> 16) & 255) * tx) >> 8);
            int g = (((int)((a >> 8) & 255) * it  + (int)((b >> 8) & 255) * tx) >> 8);
            int bl = (((int)(a & 255) * it         + (int)(b & 255) * tx) >> 8);
            mrow[x] = fz_pack(r, g, bl);
        }
    }
    free(xtab);
    for (int y = 0; y < h; y++) {
        float fy = ((float)y + 0.5f) / BLOOM_DS - 0.5f;
        int iy = (int)floorf(fy);
        float ty = fy - (float)iy;
        if (iy < 0) { iy = 0; ty = 0.0f; }
        if (iy > sh - 2) { iy = sh - 2; ty = 1.0f; }
        if (iy < 0) iy = 0;
        int it = 256 - (int)(ty * 256.0f), itt = (int)(ty * 256.0f);
        const Uint32 *m0 = mid + (size_t)iy * w;
        const Uint32 *m1 = mid + (size_t)(iy + 1) * w;
        Uint32 *dst = fz_post_px + (size_t)y * w;
        for (int x = 0; x < w; x++) {
            Uint32 a = m0[x], b = m1[x];
            int gr = ((int)((a >> 16) & 255) * it + (int)((b >> 16) & 255) * itt) >> 8;
            int gg = ((int)((a >> 8) & 255) * it  + (int)((b >> 8) & 255) * itt) >> 8;
            int gb = ((int)(a & 255) * it         + (int)(b & 255) * itt) >> 8;
            Uint32 p = dst[x];
            dst[x] = fz_pack((int)((p >> 16) & 255) + (int)(gr * intensity),
                             (int)((p >> 8) & 255)  + (int)(gg * intensity),
                             (int)(p & 255)         + (int)(gb * intensity));
        }
    }
}

/* unsharp mask: out = px + amount * (px - blur(px)).  amount 0.3 subtle,
   1.0 crunchy, 2.0 looks like a bad TV. */
static void fz_post_sharpen(float amount) {
    size_t n, i;
    if (!fz_post_px) return;
    n = (size_t)fz_post_w * fz_post_h;
    memcpy(fz_post_tmp2, fz_post_px, n * 4);
    fz_post_box(fz_post_tmp2, fz_post_tmp, 1);
    fz_post_box(fz_post_tmp2, fz_post_tmp, 1);
    for (i = 0; i < n; i++) {
        Uint32 p = fz_post_px[i], q = fz_post_tmp2[i];
        int r = (int)((p >> 16) & 255), g = (int)((p >> 8) & 255), b = (int)(p & 255);
        int br = (int)((q >> 16) & 255), bg = (int)((q >> 8) & 255), bb = (int)(q & 255);
        fz_post_px[i] = fz_pack(r + (int)((r - br) * amount),
                                g + (int)((g - bg) * amount),
                                b + (int)((b - bb) * amount));
    }
}

/* darken the corners.  strength 0..1.5 */
static void fz_post_vignette(float strength) {
    int w = fz_post_w, h = fz_post_h;
    float cx = (float)w * 0.5f, cy = (float)h * 0.5f;
    float inv = 1.0f / sqrtf(cx * cx + cy * cy);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            float dx = (float)x - cx, dy = (float)y - cy;
            /* d*d without the sqrt: (dx^2+dy^2) * inv^2 */
            float d2 = (dx * dx + dy * dy) * inv * inv;    /* 0 centre .. 1 corner */
            float k = 1.0f - strength * d2;
            if (k < 0.0f) k = 0.0f;
            Uint32 p = fz_post_px[(size_t)y * w + x];
            fz_post_px[(size_t)y * w + x] = fz_pack(
                (int)(((p >> 16) & 255) * k), (int)(((p >> 8) & 255) * k), (int)((p & 255) * k));
        }
    }
}

/* radial chromatic aberration: R pushed out, B pulled in.  amount in px at
   the edge.  1-3 is a subtle lens, 10+ is a hangover. */
static void fz_post_chroma(float amount) {
    int w = fz_post_w, h = fz_post_h;
    float cx = (float)w * 0.5f, cy = (float)h * 0.5f;
    float inv = 1.0f / sqrtf(cx * cx + cy * cy);
    memcpy(fz_post_tmp, fz_post_px, (size_t)w * h * 4);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            float dx = (float)x - cx, dy = (float)y - cy;
            float len = sqrtf(dx * dx + dy * dy);
            float k = amount * len * inv;
            float ux = 0.0f, uy = 0.0f;
            if (len > 0.0001f) { ux = dx / len; uy = dy / len; }
            int rx = (int)(x + ux * k), ry = (int)(y + uy * k);
            int bx = (int)(x - ux * k), by = (int)(y - uy * k);
            if (rx < 0) rx = 0; if (rx >= w) rx = w - 1;
            if (ry < 0) ry = 0; if (ry >= h) ry = h - 1;
            if (bx < 0) bx = 0; if (bx >= w) bx = w - 1;
            if (by < 0) by = 0; if (by >= h) by = h - 1;
            Uint32 pr = fz_post_tmp[(size_t)ry * w + rx];
            Uint32 pg = fz_post_tmp[(size_t)y * w + x];
            Uint32 pb = fz_post_tmp[(size_t)by * w + bx];
            fz_post_px[(size_t)y * w + x] = 0xFF000000u
                | (((pr >> 16) & 255) << 16) | (((pg >> 8) & 255) << 8) | (pb & 255);
        }
    }
}

/* film grain.  amount 0..60 is the useful range. */
static void fz_post_grain(float amount) {
    size_t n = (size_t)fz_post_w * fz_post_h;
    Uint32 seed = (Uint32)(SDL_GetTicks64() * 2654435761u) | 1u;
    for (size_t i = 0; i < n; i++) {
        seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
        int g = (int)((seed & 255) - 128) * (int)amount / 128;
        Uint32 p = fz_post_px[i];
        fz_post_px[i] = fz_pack((int)((p >> 16) & 255) + g,
                                (int)((p >> 8) & 255) + g,
                                (int)(p & 255) + g);
    }
}

/* CRT scanlines.  strength 0..1. */
static void fz_post_scanlines(float strength) {
    int w = fz_post_w, h = fz_post_h;
    for (int y = 0; y < h; y++) {
        float k = (y & 1) ? (1.0f - strength) : 1.0f;
        for (int x = 0; x < w; x++) {
            Uint32 p = fz_post_px[(size_t)y * w + x];
            fz_post_px[(size_t)y * w + x] = fz_pack(
                (int)(((p >> 16) & 255) * k), (int)(((p >> 8) & 255) * k), (int)((p & 255) * k));
        }
    }
}

/* contrast around mid-grey.  amount 1.0 = unchanged, 1.3 punchy, 0.7 flat. */
static void fz_post_contrast(float amount) {
    size_t n = (size_t)fz_post_w * fz_post_h;
    for (size_t i = 0; i < n; i++) {
        Uint32 p = fz_post_px[i];
        fz_post_px[i] = fz_pack(
            (int)((((int)((p >> 16) & 255)) - 128) * amount + 128),
            (int)((((int)((p >> 8) & 255)) - 128) * amount + 128),
            (int)((((int)(p & 255)) - 128) * amount + 128));
    }
}

/* saturation.  amount 0 = greyscale, 1 = unchanged, 1.6 = lurid. */
static void fz_post_saturate(float amount) {
    size_t n = (size_t)fz_post_w * fz_post_h;
    for (size_t i = 0; i < n; i++) {
        Uint32 p = fz_post_px[i];
        float r = (float)((p >> 16) & 255), g = (float)((p >> 8) & 255), b = (float)(p & 255);
        float l = r * 0.299f + g * 0.587f + b * 0.114f;
        fz_post_px[i] = fz_pack((int)(l + (r - l) * amount),
                                (int)(l + (g - l) * amount),
                                (int)(l + (b - l) * amount));
    }
}

/* brightness: add a flat value, -255..255 */
static void fz_post_brightness(int amount) {
    size_t n = (size_t)fz_post_w * fz_post_h;
    for (size_t i = 0; i < n; i++) {
        Uint32 p = fz_post_px[i];
        fz_post_px[i] = fz_pack((int)((p >> 16) & 255) + amount,
                                (int)((p >> 8) & 255) + amount,
                                (int)(p & 255) + amount);
    }
}

/* tint towards a colour.  amount 0..1 */
static void fz_post_tint(int r, int g, int b, float amount) {
    size_t n = (size_t)fz_post_w * fz_post_h;
    for (size_t i = 0; i < n; i++) {
        Uint32 p = fz_post_px[i];
        fz_post_px[i] = fz_pack(
            (int)(((p >> 16) & 255) * (1.0f - amount) + r * amount),
            (int)(((p >> 8) & 255)  * (1.0f - amount) + g * amount),
            (int)((p & 255)         * (1.0f - amount) + b * amount));
    }
}

/* invert the image (a flashbang, or a hit reaction) */
static void fz_post_invert(void) {
    size_t n = (size_t)fz_post_w * fz_post_h;
    for (size_t i = 0; i < n; i++) {
        Uint32 p = fz_post_px[i];
        fz_post_px[i] = fz_pack(255 - (int)((p >> 16) & 255),
                                255 - (int)((p >> 8) & 255),
                                255 - (int)(p & 255));
    }
}

/* blocky pixelate: every size x size block becomes one flat colour. */
static void fz_post_pixelate(int size) {
    int w = fz_post_w, h = fz_post_h;
    if (size < 2) return;
    for (int by = 0; by < h; by += size) {
        for (int bx = 0; bx < w; bx += size) {
            int ex = bx + size; if (ex > w) ex = w;
            int ey = by + size; if (ey > h) ey = h;
            int sr = 0, sg = 0, sb = 0, cnt = 0;
            for (int y = by; y < ey; y++) {
                for (int x = bx; x < ex; x++) {
                    Uint32 p = fz_post_px[(size_t)y * w + x];
                    sr += (int)((p >> 16) & 255); sg += (int)((p >> 8) & 255); sb += (int)(p & 255);
                    cnt++;
                }
            }
            if (cnt < 1) cnt = 1;
            Uint32 c = fz_pack(sr / cnt, sg / cnt, sb / cnt);
            for (int y = by; y < ey; y++)
                for (int x = bx; x < ex; x++) fz_post_px[(size_t)y * w + x] = c;
        }
    }
}

/* frame feedback / trails: blend the previous presented frame in.
   amount 0..0.95.  Big amounts smear into a light-trail. */
static void fz_post_feedback(float amount) {
    size_t n = (size_t)fz_post_w * fz_post_h;
    for (size_t i = 0; i < n; i++) {
        Uint32 p = fz_post_px[i], q = fz_post_prev[i];
        fz_post_px[i] = fz_pack(
            (int)(((p >> 16) & 255) * (1.0f - amount) + ((q >> 16) & 255) * amount),
            (int)(((p >> 8) & 255)  * (1.0f - amount) + ((q >> 8) & 255)  * amount),
            (int)((p & 255)         * (1.0f - amount) + (q & 255)         * amount));
    }
}

/* relative mouse motion, sampled at most once per frame.  dx() and dy() must
   both read the same sample, and SDL_GetRelativeMouseState consumes the
   accumulator on every call, so the pair is cached and gfx_present() clears it. */
static int fz_gfx_mdx = 0, fz_gfx_mdy = 0, fz_gfx_rel_fresh = 0;
static void fz_gfx_rel_sync(void) {
    int dx = 0, dy = 0;
    if (fz_gfx_rel_fresh) return;
    SDL_GetRelativeMouseState(&dx, &dy);
    fz_gfx_mdx = dx; fz_gfx_mdy = dy; fz_gfx_rel_fresh = 1;
}

static void fz_gfx_present(void) {
    SDL_Event peek;
    fz_gfx_frames++;
    if (fz_gfx_ren) SDL_RenderPresent(fz_gfx_ren);
    fz_gfx_rel_fresh = 0;
    /* Pump here, because a loop that only calls present() and delay() would
       otherwise never pump at all: SDL_GetKeyboardState() would stay frozen
       (every key_down false) and SDL_QUIT would never be seen. Peek rather
       than poll so a key event stays queued for gfx_key() to drain. */
    SDL_PumpEvents();
    if (SDL_PeepEvents(&peek, 1, SDL_PEEKEVENT, SDL_QUIT, SDL_QUIT) > 0) {
        fz_gfx_quit = 1;
    }
}

/* mouse moved this frame, in canvas pixels. Negative dx = left, negative dy =
   up (screen y grows downward, as everywhere else in the canvas). */
static int fz_gfx_mouse_dx(void) { if (!fz_gfx_live) return 0; fz_gfx_rel_sync(); return fz_gfx_mdx; }
static int fz_gfx_mouse_dy(void) { if (!fz_gfx_live) return 0; fz_gfx_rel_sync(); return fz_gfx_mdy; }

/* relative mouse mode: 1 locks the pointer to the window and reports only
   deltas (no cursor, no screen edge to hit); 0 gives the cursor back. */
static void fz_gfx_mouse_capture(int on) {
    if (!fz_gfx_live) return;
    SDL_SetRelativeMouseMode(on ? SDL_TRUE : SDL_FALSE);
}

/* ms since the first successful begin(); 0 before that */
static double fz_gfx_us_t0 = 0;
static int fz_gfx_us(void) {
    if (fz_gfx_us_t0 == 0) fz_gfx_us_t0 = fz_us_now();
    return (int)(fz_us_now() - fz_gfx_us_t0);
}
static int fz_gfx_now(void) {
    if (!fz_gfx_live) return 0;
    return (int)(SDL_GetTicks64() - fz_gfx_t0);
}

static void fz_gfx_delay(int ms) {
    if (ms > 0) SDL_Delay((Uint32)ms);
}

/* Drain the event queue. Returns 0 for "nothing", -1 for "the user asked to
   quit" (window closed or ESC), otherwise the SDL keycode of a key-down. */
/* The event queue is drained ONCE per frame into this list.  gfx_key() used to
   drain it on every call, so the first caller in a frame (tick() checking
   escape) swallowed every keydown and pressed() was dead for the rest of the
   frame.  Now every keydown of the frame is kept and any of them can be
   queried with gfx_key_pressed(). */
#define FZ_KEYQ 16
static int fz_gfx_keyq[FZ_KEYQ];
static int fz_gfx_keyq_n = 0;
static int fz_gfx_keyq_frame = -1;

static void fz_gfx_keyq_fill(void) {
    SDL_Event e;
    if (fz_gfx_keyq_frame == fz_gfx_frames) return;
    fz_gfx_keyq_frame = fz_gfx_frames;
    fz_gfx_keyq_n = 0;
    if (!fz_gfx_live) return;
    while (SDL_PollEvent(&e)) {
        if (e.type == SDL_QUIT) { fz_gfx_quit = 1; }
        else if (e.type == SDL_MOUSEBUTTONDOWN) {
            /* SDL_GetMouseState is a snapshot: a press and release that both
               land between two frames read as "up" and the click vanishes.
               Remember the press for the frame it arrived in. */
            if (e.button.button == SDL_BUTTON_LEFT) { fz_gfx_lmb_frame = fz_gfx_frames; }
        }
        else if (e.type == SDL_KEYDOWN) {
            if (e.key.keysym.sym == SDLK_ESCAPE) fz_gfx_quit = 1;
            else if (fz_gfx_keyq_n < FZ_KEYQ) { fz_gfx_keyq[fz_gfx_keyq_n++] = (int)e.key.keysym.sym; }
        }
    }
}

static int fz_gfx_key(void) {
    fz_gfx_keyq_fill();
    if (fz_gfx_quit) return -1;
    if (fz_gfx_keyq_n > 0) return fz_gfx_keyq[0];
    return 0;
}

/* 1 if `code` went down this frame.  Unlike gfx_key() this does not consume
   anything, so several keys can be tested in one frame. */
static int fz_gfx_key_pressed(int code) {
    int i;
    fz_gfx_keyq_fill();
    for (i = 0; i < fz_gfx_keyq_n; i++) {
        if (fz_gfx_keyq[i] == code) return 1;
    }
    return 0;
}

/* 1 if a quit has been requested at any point */
static int fz_gfx_should_quit(void) { return fz_gfx_quit; }

/* The LOGICAL canvas size - the space gfx_rect, gfx_text and the mouse all
   work in.  The window can be resized; SDL_RenderSetLogicalSize letterboxes
   the canvas inside it and everything is scaled for you, so this stays the
   size the program asked for. */
static int fz_gfx_width(void) {
    if (fz_gfx_w > 0) return fz_gfx_w;
    return 0;
}
static int fz_gfx_height(void) {
    if (fz_gfx_h > 0) return fz_gfx_h;
    return 0;
}

/* Mouse position in logical canvas coordinates (0,0 = top-left, matching
   gfx_rect), not raw window pixels. */
static void fz_gfx_mouse(int *ox, int *oy) {
    int wx = 0, wy = 0, ww = 0, wh = 0;
    float s = 1.0f, vx = 0.0f, vy = 0.0f;
    float lx = 0.0f, ly = 0.0f;
    if (ox) *ox = 0;
    if (oy) *oy = 0;
    if (!fz_gfx_live) return;
    SDL_GetMouseState(&wx, &wy);
    /* SDL_RenderWindowToLogical maps the window linearly onto the logical
       size and ignores the letterbox SDL_RenderSetLogicalSize puts around
       the logical area.  When the window is not the same shape as the
       canvas (a tiled or resized window) that puts the pointer nowhere
       near the pixel it is over.  Do the letterbox arithmetic here. */
    if (fz_gfx_win) SDL_GetWindowSize(fz_gfx_win, &ww, &wh);
    if (ww <= 0 || wh <= 0 || fz_gfx_w <= 0 || fz_gfx_h <= 0) {
        lx = (float)wx; ly = (float)wy;
    } else {
        float sx = (float)ww / (float)fz_gfx_w;
        float sy = (float)wh / (float)fz_gfx_h;
        s = sx < sy ? sx : sy;
        vx = ((float)ww - (float)fz_gfx_w * s) * 0.5f;
        vy = ((float)wh - (float)fz_gfx_h * s) * 0.5f;
        lx = ((float)wx - vx) / s;
        ly = ((float)wy - vy) / s;
    }
    if (ox) *ox = (int)lx;
    if (oy) *oy = (int)ly;
}

static int fz_gfx_mouse_x(void) { int x = 0, y = 0; fz_gfx_mouse(&x, &y); return x; }
static int fz_gfx_mouse_y(void) { int x = 0, y = 0; fz_gfx_mouse(&x, &y); return y; }

/* button bitmask: 1 left, 2 middle, 4 right, held right now */
static int fz_gfx_mouse_btn(void) {
    Uint32 m;
    int b = 0;
    if (!fz_gfx_live) return 0;
    m = SDL_GetMouseState(NULL, NULL);
    if (m & SDL_BUTTON_LMASK) b |= 1;
    if (fz_gfx_lmb_frame == fz_gfx_frames) b |= 1;
    if (m & SDL_BUTTON_MMASK) b |= 2;
    if (m & SDL_BUTTON_RMASK) b |= 4;
    return b;
}

/* 1 if the key with this SDL keycode is held down right now. SDLK values for
   letters and digits are their ASCII codes (97 'a', 119 'w', 32 space), which
   is what a game wants to test every frame - gfx_key() only reports the
   key-down *events*, one per call, so it cannot see a held key. */
/* fullscreen on/off (desktop fullscreen, keeps the logical canvas size).
   The renderer's logical size is fixed at Canvas creation, so the frame is
   scaled and letterboxed and mouse coordinates stay in canvas space. */
static void fz_gfx_fullscreen(int on) {
    if (!fz_gfx_win) return;
    SDL_SetWindowFullscreen(fz_gfx_win, on ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
}

static int fz_gfx_is_fullscreen(void) {
    if (!fz_gfx_win) return 0;
    return (SDL_GetWindowFlags(fz_gfx_win) & SDL_WINDOW_FULLSCREEN_DESKTOP) ? 1 : 0;
}

static int fz_gfx_key_down(int code) {
    SDL_Scancode sc;
    const Uint8 *ks;
    if (!fz_gfx_live) return 0;
    sc = SDL_GetScancodeFromKey((SDL_Keycode)code);
    if (sc == SDL_SCANCODE_UNKNOWN) return 0;
    ks = SDL_GetKeyboardState(NULL);
    return (ks && ks[sc]) ? 1 : 0;
}

static void fz_blit_stage_free(void);

static void fz_gfx_end(void) {
    fz_post_free();
    fz_blit_stage_free();
    if (fz_gfx_ren) { SDL_DestroyRenderer(fz_gfx_ren); fz_gfx_ren = NULL; }
    if (fz_gfx_win) { SDL_DestroyWindow(fz_gfx_win);   fz_gfx_win = NULL; }
    if (fz_gfx_live) { SDL_Quit(); fz_gfx_live = 0; }
}
#endif /* FZ_GFX */

/* The OpenCL tile rasteriser below is compiled even without --gfx, but the
   band pool and the microsecond clock live inside the FZ_GFX block.  Give a
   non-gfx build a single-threaded stand-in so it still links. */
#ifndef FZ_GFX
#define FZ_BAND_MAX 1
static double fz_us_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e6 + (double)ts.tv_nsec / 1e3;
}
static int fz_band_cpu(void) { return 1; }
static void fz_band_run(void (*fn)(int, int), int bands) { (void)bands; fn(0, 1); }
#endif

/* ---------------- int64 (long long) scalars ---------------- */
static long long fz_i64div(long long a, long long b, const char *file, int line) {
    if (b == 0) fz_panic("division by zero", file, line);
    return a / b;
}
static long long fz_i64mod(long long a, long long b, const char *file, int line) {
    if (b == 0) fz_panic("modulo by zero", file, line);
    return a % b;
}
static FzString *fz_str_of_int64(long long v) {
    char t[32];
    int n = snprintf(t, sizeof t, "%lld", v);
    return fz_str_new(t, n);
}
static void fz_print_int64(long long v) {
    pthread_mutex_lock(&fz_io_lock); printf("%lld", v); pthread_mutex_unlock(&fz_io_lock);
}
static void fz_println_int64(long long v) {
    pthread_mutex_lock(&fz_io_lock); printf("%lld\n", v); fflush(stdout);
    pthread_mutex_unlock(&fz_io_lock);
}
static FzString *fz_concat_s64(FzString *a, long long b) { FzString *x = fz_str_of_int64(b); FzString *r = fz_concat_ss(a, x); fz_str_free(x); return r; }
static FzString *fz_str_append_s64(FzString *a, long long b) { FzString *x = fz_str_of_int64(b); FzString *r = fz_str_append(a, x); fz_str_free(x); return r; }
static FzString *fz_concat_64s(long long a, FzString *b) { FzString *x = fz_str_of_int64(a); FzString *r = fz_concat_ss(x, b); fz_str_free(x); return r; }

/* ---------------- int64 arrays ---------------- */
typedef struct FzI64Arr { int rc; long long *d; int len; int cap; } FzI64Arr;

static FzI64Arr *fz_i64arr_new(void) {
    FzI64Arr *a = (FzI64Arr *)fz_alloc(sizeof(FzI64Arr), "int64[]");
    a->cap = 4; a->len = 0;
    a->d = (long long *)fz_alloc(sizeof(long long) * 4, "int64[].body");
        a->rc = 1;
    return a;
}
static void fz_i64arr_push(FzI64Arr *a, long long v) {
    if (a->len == a->cap) { a->cap *= 2; a->d = (long long *)fz_realloc(a->d, sizeof(long long) * (size_t)a->cap); }
    a->d[a->len++] = v;
}
static long long fz_i64arr_pop(FzI64Arr *a) {
    if (a->len == 0) fz_panic("pop() from an empty int64[]", "?", 0);
    return a->d[--a->len];
}
static void fz_i64arr_free(FzI64Arr *a) {
    if (!a) return;   /* refcounted: only the last owner frees */
    if (__atomic_sub_fetch(&a->rc, 1, __ATOMIC_ACQ_REL) > 0) return;
    long long *d = a->d;
    if (!fz_release(a)) return;   /* already freed: a no-op */
    fz_release(d);
}
static void fz_i64arr_insert(FzI64Arr *a, int i, long long v, const char *f, int ln) {
    if (i < 0 || i > a->len) {
        char b[128]; snprintf(b, sizeof b, "insert index %d out of bounds for length %d", i, a->len);
        fz_panic(b, f, ln);
    }
    if (a->len == a->cap) { a->cap *= 2; a->d = (long long *)fz_realloc(a->d, sizeof(long long) * (size_t)a->cap); }
    for (int j = a->len; j > i; j--) a->d[j] = a->d[j - 1];
    a->d[i] = v; a->len++;
}
static long long fz_i64arr_remove(FzI64Arr *a, int i, const char *f, int ln) {
    if (i < 0 || i >= a->len) {
        char b[128]; snprintf(b, sizeof b, "remove index %d out of bounds for length %d", i, a->len);
        fz_panic(b, f, ln);
    }
    long long v = a->d[i];
    for (int j = i; j + 1 < a->len; j++) a->d[j] = a->d[j + 1];
    a->len--; return v;
}
static void fz_i64arr_clear(FzI64Arr *a) { a->len = 0; }
static void fz_i64arr_reverse(FzI64Arr *a) {
    for (int i = 0, j = a->len - 1; i < j; i++, j--) { long long t = a->d[i]; a->d[i] = a->d[j]; a->d[j] = t; }
}
static int fz_i64arr_has(FzI64Arr *a, long long v) {
    for (int i = 0; i < a->len; i++) if (a->d[i] == v) return 1;
    return 0;
}
static int fz_i64arr_find(FzI64Arr *a, long long v) {
    for (int i = 0; i < a->len; i++) if (a->d[i] == v) return i;
    return -1;
}
static void fz_i64arr_sort(FzI64Arr *a) {
    for (int i = 1; i < a->len; i++) {
        long long v = a->d[i]; int j = i - 1;
        while (j >= 0 && a->d[j] > v) { a->d[j + 1] = a->d[j]; j--; }
        a->d[j + 1] = v;
    }
}
static long long fz_i64arr_sum(FzI64Arr *a) {
    long long s = 0;
    for (int i = 0; i < a->len; i++) s += a->d[i];
    return s;
}
static long long fz_i64arr_avg(FzI64Arr *a) {
    if (a->len == 0) return 0;
    return fz_i64arr_sum(a) / a->len;
}
static long long fz_i64arr_min(FzI64Arr *a, const char *file, int line) {
    if (a->len == 0) { fprintf(stderr, "fz: %s:%d: error: min of an empty array\n", file, line); exit(1); }
    long long m = a->d[0];
    for (int i = 1; i < a->len; i++) if (a->d[i] < m) m = a->d[i];
    return m;
}
static long long fz_i64arr_max(FzI64Arr *a, const char *file, int line) {
    if (a->len == 0) { fprintf(stderr, "fz: %s:%d: error: max of an empty array\n", file, line); exit(1); }
    long long m = a->d[0];
    for (int i = 1; i < a->len; i++) if (a->d[i] > m) m = a->d[i];
    return m;
}
static long long fz_i64arr_first(FzI64Arr *a, const char *f, int ln) { return a->d[fz_check_index(0, a->len, f, ln)]; }
static long long fz_i64arr_last(FzI64Arr *a, const char *f, int ln) { return a->d[fz_check_index(a->len - 1, a->len, f, ln)]; }
static int fz_i64arr_count(FzI64Arr *a, long long v) { int c = 0; for (int i = 0; i < a->len; i++) if (a->d[i] == v) c++; return c; }
static FzI64Arr *fz_i64arr_slice(FzI64Arr *a, int lo, int hi, const char *f, int ln) {
    fz_check_index(lo, a->len + 1, f, ln);
    fz_check_index(hi, a->len + 1, f, ln);
    if (hi < lo) fz_panic("slice end is before its start", f, ln);
    FzI64Arr *r = fz_i64arr_new();
    for (int i = lo; i < hi; i++) fz_i64arr_push(r, a->d[i]);
    return r;
}
static FzI64Arr *fz_i64arr_concat(FzI64Arr *a, FzI64Arr *b) {
    FzI64Arr *r = fz_i64arr_new();
    for (int i = 0; i < a->len; i++) fz_i64arr_push(r, a->d[i]);
    for (int i = 0; i < b->len; i++) fz_i64arr_push(r, b->d[i]);
    return r;
}
static FzI64Arr *fz_i64arr_copy(FzI64Arr *a) {
    FzI64Arr *r = fz_i64arr_new();
    for (int i = 0; i < a->len; i++) fz_i64arr_push(r, a->d[i]);
    return r;
}
static void fz_i64arr_fill(FzI64Arr *a, long long v) { for (int i = 0; i < a->len; i++) a->d[i] = v; }
static FzI64Arr *fz_i64arr_unique(FzI64Arr *a) {
    FzI64Arr *r = fz_i64arr_new();
    for (int i = 0; i < a->len; i++) if (!fz_i64arr_has(r, a->d[i])) fz_i64arr_push(r, a->d[i]);
    return r;
}
static void fz_i64arr_shuffle(FzI64Arr *a) {
    for (int i = a->len - 1; i > 0; i--) {
        int j = fz_random(0, i + 1);
        long long t = a->d[i]; a->d[i] = a->d[j]; a->d[j] = t;
    }
}
static int fz_i64arr_bsearch(FzI64Arr *a, long long v) {
    int lo = 0, hi = a->len - 1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (a->d[mid] == v) return mid;
        if (a->d[mid] < v) lo = mid + 1; else hi = mid - 1;
    }
    return -(lo + 1);
}
static void fz_i64arr_freeelem(void *p) { fz_i64arr_free((FzI64Arr *)p); }


/* ---------------- blacksmith: the GPU ----------------

   `forge` runs a procedure you wrote over a block of device memory. fz does
   not link against libOpenCL: the ICD loader is dlopen()ed the first time a
   program actually forges something, so a machine with no driver still builds
   and runs every program that never mentions the GPU. The card is a resource,
   not a build dependency. */

#include <dlfcn.h>

#define FZ_MT_INT   0
#define FZ_MT_I64   1
#define FZ_MT_FLOAT 2

typedef int32_t  fz_cl_int;
typedef uint32_t fz_cl_uint;
typedef uint64_t fz_cl_ulong;
typedef fz_cl_ulong fz_cl_bitfield;
typedef void *fz_cl_handle;
typedef fz_cl_handle fz_cl_platform_id, fz_cl_device_id, fz_cl_context,
                     fz_cl_command_queue, fz_cl_program, fz_cl_kernel, fz_cl_mem,
                     fz_cl_event;
#define FZ_CL_DEVICE_TYPE_GPU        4u
#define FZ_CL_QUEUE_PROFILING_ENABLE 2u
#define FZ_CL_PROFILING_COMMAND_START 0x1280u
#define FZ_CL_PROFILING_COMMAND_END   0x1281u

#define FZ_CL_SUCCESS             0
#define FZ_CL_DEVICE_TYPE_ALL     0xFFFFFFFFu
#define FZ_CL_MEM_READ_WRITE      1u
#define FZ_CL_MEM_WRITE_ONLY      2u
#define FZ_CL_MEM_READ_ONLY       4u
#define FZ_CL_MEM_COPY_HOST_PTR   32u
#define FZ_CL_TRUE                1u
#define FZ_CL_FALSE               0u
#define FZ_CL_PROGRAM_BUILD_LOG   0x1183u

typedef fz_cl_int (*fz_pf_GetPlatformIDs)(fz_cl_uint, fz_cl_platform_id *, fz_cl_uint *);
typedef fz_cl_int (*fz_pf_GetDeviceIDs)(fz_cl_platform_id, fz_cl_ulong, fz_cl_uint,
                                        fz_cl_device_id *, fz_cl_uint *);
typedef fz_cl_int (*fz_pf_GetDeviceInfo)(fz_cl_device_id, fz_cl_uint, size_t, void *, size_t *);
typedef fz_cl_context (*fz_pf_CreateContext)(const void *, fz_cl_uint,
                                             const fz_cl_device_id *,
                                             void (*)(const char *, const void *, size_t, void *),
                                             void *, fz_cl_int *);
typedef fz_cl_command_queue (*fz_pf_CreateCommandQueue)(fz_cl_context, fz_cl_device_id,
                                                        fz_cl_bitfield, fz_cl_int *);
typedef fz_cl_command_queue (*fz_pf_CreateCommandQueueWP)(fz_cl_context, fz_cl_device_id,
                                                          const fz_cl_bitfield *, fz_cl_int *);
typedef fz_cl_program (*fz_pf_CreateProgramWithSource)(fz_cl_context, fz_cl_uint,
                                                       const char **, const size_t *, fz_cl_int *);
typedef fz_cl_int (*fz_pf_BuildProgram)(fz_cl_program, fz_cl_uint, const fz_cl_device_id *,
                                        const char *,
                                        void (*)(fz_cl_program, void *), void *);
typedef fz_cl_int (*fz_pf_GetProgramBuildInfo)(fz_cl_program, fz_cl_device_id, fz_cl_uint,
                                               size_t, void *, size_t *);
typedef fz_cl_kernel (*fz_pf_CreateKernel)(fz_cl_program, const char *, fz_cl_int *);
typedef fz_cl_mem (*fz_pf_CreateBuffer)(fz_cl_context, fz_cl_bitfield, size_t, void *, fz_cl_int *);
typedef fz_cl_int (*fz_pf_CopyBuffer)(fz_cl_command_queue, fz_cl_mem, fz_cl_mem, size_t, size_t,
                                      size_t, fz_cl_uint, void *, void *);
typedef fz_cl_int (*fz_pf_UnmapBuffer)(fz_cl_command_queue, fz_cl_mem, void *, fz_cl_uint, void *, void *);
typedef void *(*fz_pf_MapBuffer)(fz_cl_command_queue, fz_cl_mem, fz_cl_uint, fz_cl_bitfield,
                                 size_t, size_t, fz_cl_uint, void *, void *, fz_cl_int *);
typedef fz_cl_int (*fz_pf_SetKernelArg)(fz_cl_kernel, fz_cl_uint, size_t, const void *);
typedef fz_cl_int (*fz_pf_EnqueueNDRange)(fz_cl_command_queue, fz_cl_kernel, fz_cl_uint,
                                          const size_t *, const size_t *, const size_t *,
                                          fz_cl_uint, const void *, void *);
typedef fz_cl_int (*fz_pf_EnqueueRead)(fz_cl_command_queue, fz_cl_mem, fz_cl_uint,
                                       size_t, size_t, void *, fz_cl_uint,
                                       const void *, void *);
typedef fz_cl_int (*fz_pf_EnqueueWrite)(fz_cl_command_queue, fz_cl_mem, fz_cl_uint,
                                        size_t, size_t, const void *, fz_cl_uint,
                                        const void *, void *);
typedef fz_cl_int (*fz_pf_Finish)(fz_cl_command_queue);
typedef fz_cl_int (*fz_pf_ReleaseMem)(fz_cl_mem);
typedef fz_cl_int (*fz_pf_ReleaseKernel)(fz_cl_kernel);
typedef fz_cl_int (*fz_pf_GetEventProfilingInfo)(fz_cl_event, fz_cl_uint, size_t, void *, size_t *);
typedef fz_cl_int (*fz_pf_ReleaseEvent)(fz_cl_event);
typedef fz_cl_int (*fz_pf_ReleaseContext)(fz_cl_context);
typedef fz_cl_int (*fz_pf_ReleaseQueue)(fz_cl_command_queue);
typedef fz_cl_int (*fz_pf_ReleaseProgram)(fz_cl_program);

static void *fz_cl_lib = NULL;
static fz_cl_platform_id fz_cl_plat;
static fz_cl_device_id   fz_cl_dev;
static fz_cl_context     fz_cl_ctx;
static fz_cl_command_queue fz_cl_q;
#define FZ_PROF_MAX 24
#define FZ_PROF_EVMAX 96
static int    fz_prof_on = 0, fz_prof_n = 0;
static const char *fz_prof_name[FZ_PROF_MAX];
static double fz_prof_tot[FZ_PROF_MAX];
static int    fz_prof_cnt[FZ_PROF_MAX];
static fz_cl_event fz_prof_ev[FZ_PROF_EVMAX];
static int    fz_prof_slot_of[FZ_PROF_EVMAX];
static int    fz_prof_ev_n = 0;
static int    fz_mc_hits = 0, fz_mc_miss = 0;
/* host-clock split of the last gpu_frame_soup(): 0 project+bin, 1 upload, 2 launch */
static double fz_gt_t[16];
static char fz_cl_name[256] = "no GPU";
static int  fz_cl_ready = 0;      /* 0 = not tried, 1 = up, -1 = unavailable */
static char fz_cl_why[512] = "";

static fz_pf_GetPlatformIDs      fz_cl_GetPlatformIDs;
static fz_pf_GetDeviceIDs        fz_cl_GetDeviceIDs;
static fz_pf_GetDeviceInfo       fz_cl_GetDeviceInfo;
static fz_pf_CreateContext       fz_cl_CreateContext;
static fz_pf_CreateCommandQueue  fz_cl_CreateCommandQueue;
static fz_pf_CreateCommandQueueWP fz_cl_CreateCommandQueueWP;
static fz_pf_CreateProgramWithSource fz_cl_CreateProgramWithSource;
static fz_pf_BuildProgram        fz_cl_BuildProgram;
static fz_pf_GetProgramBuildInfo fz_cl_GetProgramBuildInfo;
static fz_pf_CreateKernel        fz_cl_CreateKernel;
static fz_pf_CreateBuffer        fz_cl_CreateBuffer;
static fz_pf_CopyBuffer          fz_cl_CopyBuffer;
static fz_pf_MapBuffer           fz_cl_MapBuffer;
static fz_pf_UnmapBuffer         fz_cl_UnmapBuffer;
static fz_pf_SetKernelArg        fz_cl_SetKernelArg;
static fz_pf_EnqueueNDRange      fz_cl_EnqueueNDRange;
static fz_pf_EnqueueRead         fz_cl_EnqueueRead;
static fz_pf_EnqueueWrite        fz_cl_EnqueueWrite;
static fz_pf_Finish              fz_cl_Finish;
static fz_pf_ReleaseMem          fz_cl_ReleaseMem;
static fz_pf_ReleaseKernel       fz_cl_ReleaseKernel;
static fz_pf_GetEventProfilingInfo fz_cl_GetEventProfilingInfo;
static fz_pf_ReleaseEvent        fz_cl_ReleaseEvent;
static fz_pf_ReleaseContext      fz_cl_ReleaseContext;
static fz_pf_ReleaseQueue        fz_cl_ReleaseQueue;
static fz_pf_ReleaseProgram      fz_cl_ReleaseProgram;

/* one built program per kernel name; the source never changes for a name */
typedef struct FzClProg { char name[96]; fz_cl_program prog; fz_cl_kernel kern;
                          struct FzClProg *next; } FzClProg;
static FzClProg *fz_cl_progs = NULL;

static void fz_cl_fail(const char *why) {
    snprintf(fz_cl_why, sizeof fz_cl_why, "%s", why);
    fz_cl_ready = -1;
}

/* Bring the device up once. Every failure is remembered, never fatal: the
   error is only raised if the program actually asks to forge. */
static void fz_gt_teardown(void);   /* frees the cached GPU buffers at exit */

static void fz_cl_boot(void) {
    if (fz_cl_ready) return;
    const char *names[] = { "libOpenCL.so.1", "libOpenCL.so", "libOpenCL.so.2" };
    for (int i = 0; i < 3 && !fz_cl_lib; i++) fz_cl_lib = dlopen(names[i], RTLD_LAZY | RTLD_LOCAL);
    if (!fz_cl_lib) { fz_cl_fail("no OpenCL loader (install ocl-icd)"); return; }

#define FZ_CL_SYM(var, ty, sym) \
    var = (ty)dlsym(fz_cl_lib, sym); \
    if (!var) { fz_cl_fail("the OpenCL loader is missing " sym); return; }
    FZ_CL_SYM(fz_cl_GetPlatformIDs, fz_pf_GetPlatformIDs, "clGetPlatformIDs")
    FZ_CL_SYM(fz_cl_GetDeviceIDs, fz_pf_GetDeviceIDs, "clGetDeviceIDs")
    FZ_CL_SYM(fz_cl_GetDeviceInfo, fz_pf_GetDeviceInfo, "clGetDeviceInfo")
    FZ_CL_SYM(fz_cl_CreateContext, fz_pf_CreateContext, "clCreateContext")
    FZ_CL_SYM(fz_cl_CreateCommandQueue, fz_pf_CreateCommandQueue, "clCreateCommandQueue")
    fz_cl_CreateCommandQueueWP =
        (fz_pf_CreateCommandQueueWP)dlsym(fz_cl_lib, "clCreateCommandQueueWithProperties");
    FZ_CL_SYM(fz_cl_CreateProgramWithSource, fz_pf_CreateProgramWithSource, "clCreateProgramWithSource")
    FZ_CL_SYM(fz_cl_BuildProgram, fz_pf_BuildProgram, "clBuildProgram")
    FZ_CL_SYM(fz_cl_GetProgramBuildInfo, fz_pf_GetProgramBuildInfo, "clGetProgramBuildInfo")
    FZ_CL_SYM(fz_cl_CreateKernel, fz_pf_CreateKernel, "clCreateKernel")
    FZ_CL_SYM(fz_cl_CreateBuffer, fz_pf_CreateBuffer, "clCreateBuffer")
    /* optional: present-through-staging.  Absent on an old loader, in which
       case the staged path simply reports itself unavailable. */
    fz_cl_CopyBuffer = (fz_pf_CopyBuffer)dlsym(fz_cl_lib, "clEnqueueCopyBuffer");
    fz_cl_MapBuffer  = (fz_pf_MapBuffer)dlsym(fz_cl_lib, "clEnqueueMapBuffer");
    fz_cl_UnmapBuffer = (fz_pf_UnmapBuffer)dlsym(fz_cl_lib, "clEnqueueUnmapMemObject");
    FZ_CL_SYM(fz_cl_SetKernelArg, fz_pf_SetKernelArg, "clSetKernelArg")
    FZ_CL_SYM(fz_cl_EnqueueNDRange, fz_pf_EnqueueNDRange, "clEnqueueNDRangeKernel")
    FZ_CL_SYM(fz_cl_EnqueueRead, fz_pf_EnqueueRead, "clEnqueueReadBuffer")
    FZ_CL_SYM(fz_cl_EnqueueWrite, fz_pf_EnqueueWrite, "clEnqueueWriteBuffer")
    FZ_CL_SYM(fz_cl_Finish, fz_pf_Finish, "clFinish")
    FZ_CL_SYM(fz_cl_ReleaseMem, fz_pf_ReleaseMem, "clReleaseMemObject")
    FZ_CL_SYM(fz_cl_ReleaseKernel, fz_pf_ReleaseKernel, "clReleaseKernel")
    FZ_CL_SYM(fz_cl_ReleaseContext, fz_pf_ReleaseContext, "clReleaseContext")
    FZ_CL_SYM(fz_cl_ReleaseQueue, fz_pf_ReleaseQueue, "clReleaseCommandQueue")
    FZ_CL_SYM(fz_cl_ReleaseProgram, fz_pf_ReleaseProgram, "clReleaseProgram")
#undef FZ_CL_SYM
    /* optional: only present in a driver with event profiling */
    fz_cl_GetEventProfilingInfo = (fz_pf_GetEventProfilingInfo)dlsym(fz_cl_lib, "clGetEventProfilingInfo");
    fz_cl_ReleaseEvent = (fz_pf_ReleaseEvent)dlsym(fz_cl_lib, "clReleaseEvent");

    fz_cl_uint np = 0;
    if (fz_cl_GetPlatformIDs(0, NULL, &np) != FZ_CL_SUCCESS || np == 0) {
        fz_cl_fail("no OpenCL platform - is a driver installed?"); return;
    }
    fz_cl_platform_id plats[8];
    if (np > 8) np = 8;
    fz_cl_GetPlatformIDs(np, plats, NULL);
    /* Prefer a real GPU device over a CPU OpenCL device, so a machine with
       both never silently falls into software.  Two passes: GPU only, then
       anything (a CPU device is still a valid fallback). */
    for (int pass = 0; pass < 2 && !fz_cl_ctx; pass++) {
        fz_cl_ulong want = pass == 0 ? FZ_CL_DEVICE_TYPE_GPU : FZ_CL_DEVICE_TYPE_ALL;
        for (fz_cl_uint i = 0; i < np && !fz_cl_ctx; i++) {
            fz_cl_uint nd = 0;
            if (fz_cl_GetDeviceIDs(plats[i], want, 0, NULL, &nd) != FZ_CL_SUCCESS
                || nd == 0) continue;
            fz_cl_GetDeviceIDs(plats[i], want, 1, &fz_cl_dev, NULL);
            fz_cl_int e = 0;
            fz_cl_ctx = fz_cl_CreateContext(NULL, 1, &fz_cl_dev, NULL, NULL, &e);
            if (!fz_cl_ctx || e != FZ_CL_SUCCESS) { fz_cl_ctx = NULL; continue; }
            fz_cl_plat = plats[i];
        }
    }
    if (!fz_cl_ctx) { fz_cl_fail("no usable OpenCL device"); return; }
    fz_cl_int e = 0;
    if (getenv("FZ_GPU_PROF")) { fz_prof_on = 1; }
    if (fz_cl_CreateCommandQueueWP) {
        if (fz_prof_on) {
            fz_cl_ulong qp = FZ_CL_QUEUE_PROFILING_ENABLE;
            fz_cl_q = fz_cl_CreateCommandQueueWP(fz_cl_ctx, fz_cl_dev, &qp, &e);
        } else
            fz_cl_q = fz_cl_CreateCommandQueueWP(fz_cl_ctx, fz_cl_dev, NULL, &e);
    }
    if (!fz_cl_q)
        fz_cl_q = fz_cl_CreateCommandQueue(fz_cl_ctx, fz_cl_dev,
                                           fz_prof_on ? FZ_CL_QUEUE_PROFILING_ENABLE : 0, &e);
    if (!fz_cl_q) { fz_cl_fail("could not make a command queue"); return; }
    fz_cl_GetDeviceInfo(fz_cl_dev, 0x102B, sizeof fz_cl_name, fz_cl_name, NULL);
    if (fz_prof_on || getenv("FZ_GPU_INFO"))
        fprintf(stderr, "fz: OpenCL device: %s%s\n", fz_cl_name,
                fz_prof_on ? "  [event profiling on]" : "");
    fz_cl_ready = 1;
    atexit(fz_gt_teardown);
}


/* ---------------- optional OpenCL event profiling ----------------
   Enabled by FZ_GPU_PROF=1.  The command queue is created with
   CL_QUEUE_PROFILING_ENABLE and every enqueue is given an event; once the
   blocking readback has drained the in-order queue we ask the driver for
   each event's real start/end on the device.  That is GPU execution time,
   not the microseconds the host spent submitting the kernel. */

static int fz_prof_slot(const char *nm) {
    int i;
    for (i = 0; i < fz_prof_n; i++) if (!strcmp(fz_prof_name[i], nm)) return i;
    if (fz_prof_n >= FZ_PROF_MAX) return -1;
    fz_prof_name[fz_prof_n] = nm;
    fz_prof_tot[fz_prof_n] = 0.0;
    fz_prof_cnt[fz_prof_n] = 0;
    return fz_prof_n++;
}
static void fz_prof_keep(fz_cl_event ev, const char *nm) {
    int s = fz_prof_slot(nm);
    if (ev && s >= 0 && fz_prof_ev_n < FZ_PROF_EVMAX) {
        fz_prof_ev[fz_prof_ev_n] = ev;
        fz_prof_slot_of[fz_prof_ev_n] = s;
        fz_prof_ev_n++;
    }
}
/* call once the queue has drained (after a blocking read) */
static void fz_prof_drain(void) {
    int i;
    if (!fz_prof_on) return;
    for (i = 0; i < fz_prof_ev_n; i++) {
        fz_cl_ulong a = 0, b = 0;
        if (fz_cl_GetEventProfilingInfo &&
            fz_cl_GetEventProfilingInfo(fz_prof_ev[i], FZ_CL_PROFILING_COMMAND_START,
                                        sizeof a, &a, NULL) == FZ_CL_SUCCESS &&
            fz_cl_GetEventProfilingInfo(fz_prof_ev[i], FZ_CL_PROFILING_COMMAND_END,
                                        sizeof b, &b, NULL) == FZ_CL_SUCCESS) {
            fz_prof_tot[fz_prof_slot_of[i]] += (double)(b - a);
            fz_prof_cnt[fz_prof_slot_of[i]] += 1;
        }
        if (fz_cl_ReleaseEvent) fz_cl_ReleaseEvent(fz_prof_ev[i]);
    }
    fz_prof_ev_n = 0;
}
/* block until the queue is empty (host clock brackets the real GPU time;
   the Intel driver's event timestamps are not trustworthy) */
static void fz_gpu_finish(void) {
    if (fz_cl_ready == 1 && fz_cl_q && fz_cl_Finish) fz_cl_Finish(fz_cl_q);
}
static double fz_gt_prof(int i) {
    if (i == 8) return (double)fz_mc_hits;
    if (i == 9) return (double)fz_mc_miss;
    if (i < 0 || i >= 16) return 0.0;
    return fz_gt_t[i];
}
static void fz_gpu_prof_reset(void) {
    int i;
    for (i = 0; i < fz_prof_n; i++) { fz_prof_tot[i] = 0.0; fz_prof_cnt[i] = 0; }
}
/* average device microseconds per occurrence of a named enqueue */
static double fz_gpu_prof_us(FzString *nm) {
    int s;
    if (!fz_prof_on || !nm) return 0.0;
    s = fz_prof_slot(nm->data);
    if (s < 0 || fz_prof_cnt[s] == 0) return 0.0;
    return fz_prof_tot[s] / (double)fz_prof_cnt[s] / 1000.0;
}
static int fz_gpu_prof_cnt(FzString *nm) {
    int s;
    if (!fz_prof_on || !nm) return 0;
    s = fz_prof_slot(nm->data);
    return s < 0 ? 0 : fz_prof_cnt[s];
}
static fz_cl_int fz_cl_nd(const char *nm, fz_cl_kernel k, fz_cl_uint dim, size_t *gsz) {
    fz_cl_event ev = NULL;
    fz_cl_int e = fz_cl_EnqueueNDRange(fz_cl_q, k, dim, NULL, gsz, NULL, 0, NULL,
                                       fz_prof_on ? &ev : NULL);
    if (fz_prof_on && ev) fz_prof_keep(ev, nm);
    return e;
}
static fz_cl_int fz_cl_wr(const char *nm, fz_cl_mem m, size_t bytes, const void *p) {
    fz_cl_event ev = NULL;
    fz_cl_int e = fz_cl_EnqueueWrite(fz_cl_q, m, FZ_CL_FALSE, 0, bytes, p, 0, NULL,
                                     fz_prof_on ? &ev : NULL);
    if (fz_prof_on && ev) fz_prof_keep(ev, nm);
    return e;
}
static fz_cl_int fz_cl_rd(const char *nm, fz_cl_mem m, size_t bytes, void *p) {
    fz_cl_event ev = NULL;
    fz_cl_int e = fz_cl_EnqueueRead(fz_cl_q, m, FZ_CL_TRUE, 0, bytes, p, 0, NULL,
                                    fz_prof_on ? &ev : NULL);
    if (fz_prof_on && ev) fz_prof_keep(ev, nm);
    fz_prof_drain();   /* blocking read on an in-order queue: everything before it is done */
    return e;
}

/* ---------------- the metal itself ----------------
   A `metal` is a block of device memory plus the element kind, so thaw()
   knows what to read back without the caller repeating themselves. */
typedef struct FzMetal { void *mem; size_t n; int elem; } FzMetal;

static const char *fz_metal_ename(int e) {
    return e == FZ_MT_FLOAT ? "float" : e == FZ_MT_I64 ? "int64" : "int";
}
/* a float crosses the bus as a 32-bit float: that is the width the GPU works
   in, and the consumer Arc has no fp64 at all. fz's own float is a double on
   the host, so the conversion happens here, once, at the edge. */
static size_t fz_metal_esz(int e) {
    return e == FZ_MT_FLOAT ? sizeof(float) : e == FZ_MT_I64 ? sizeof(long long) : sizeof(int);
}

static FzMetal *fz_metal_new(size_t n, int elem) {
    fz_cl_boot();
    if (fz_cl_ready != 1) fz_panic(fz_cl_why, "?", 0);
    fz_cl_int e = 0;
    fz_cl_mem m = fz_cl_CreateBuffer(fz_cl_ctx, FZ_CL_MEM_READ_WRITE,
                                     fz_metal_esz(elem) * (n ? n : 1), NULL, &e);
    if (!m || e != FZ_CL_SUCCESS) fz_panic("the GPU would not allocate that much metal", "?", 0);
    FzMetal *r = (FzMetal *)fz_alloc(sizeof(FzMetal), "metal");
    r->mem = (void *)m; r->n = n; r->elem = elem;
    return r;
}
static void fz_metal_free(FzMetal *m) {
    if (!m || !fz_is_live(m)) return;   /* already freed: a no-op */
    if (m->mem) fz_cl_ReleaseMem((fz_cl_mem)m->mem);
    fz_release(m);
}
static void fz_freeelem_metal(void *p) { fz_metal_free((FzMetal *)p); }
/* the element freer for a FzArrArr whose elements are metal[] (metal[][]) */
static void fz_ptrarr_freeelem_metal(void *p) { fz_ptrarr_free((FzPtrArr *)p, fz_freeelem_metal); }
static int fz_metal_len(FzMetal *m) { return m ? (int)m->n : 0; }
static const char *fz_metal_device(void) {
    fz_cl_boot();
    return fz_cl_ready == 1 ? fz_cl_name : fz_cl_why;
}
static FzString *fz_metal_device_str(void) {
    const char *d = fz_metal_device();
    return fz_str_new(d, (int)strlen(d));
}

/* upload: one per host element kind */
static FzMetal *fz_metal_of_int(FzIntArr *a) {
    FzMetal *m = fz_metal_new((size_t)(a ? a->len : 0), FZ_MT_INT);
    if (a && a->len) {
        fz_cl_int e = fz_cl_EnqueueWrite(fz_cl_q, (fz_cl_mem)m->mem, FZ_CL_TRUE, 0,
                                         sizeof(int) * (size_t)a->len, a->d, 0, NULL, NULL);
        if (e != FZ_CL_SUCCESS) fz_panic("upload to the GPU failed", "?", 0);
    }
    return m;
}
static FzMetal *fz_metal_of_i64(FzI64Arr *a) {
    FzMetal *m = fz_metal_new((size_t)(a ? a->len : 0), FZ_MT_I64);
    if (a && a->len) {
        fz_cl_int e = fz_cl_EnqueueWrite(fz_cl_q, (fz_cl_mem)m->mem, FZ_CL_TRUE, 0,
                                         sizeof(long long) * (size_t)a->len, a->d, 0, NULL, NULL);
        if (e != FZ_CL_SUCCESS) fz_panic("upload to the GPU failed", "?", 0);
    }
    return m;
}
static FzMetal *fz_metal_of_float(FzFloatArr *a) {
    FzMetal *m = fz_metal_new((size_t)(a ? a->len : 0), FZ_MT_FLOAT);
    if (a && a->len) {
        float *narrow = (float *)malloc(sizeof(float) * (size_t)a->len);
        if (!narrow) fz_panic("out of memory", "?", 0);
        for (int i = 0; i < a->len; i++) narrow[i] = (float)a->d[i];
        fz_cl_int e = fz_cl_EnqueueWrite(fz_cl_q, (fz_cl_mem)m->mem, FZ_CL_TRUE, 0,
                                         sizeof(float) * (size_t)a->len, narrow, 0, NULL, NULL);
        free(narrow);
        if (e != FZ_CL_SUCCESS) fz_panic("upload to the GPU failed", "?", 0);
    }
    return m;
}

/* read back */
static FzIntArr *fz_metal_thaw_int(FzMetal *m) {
    if (!m) fz_panic("thaw() was given no metal", "?", 0);
    if (m->elem != FZ_MT_INT)
        fz_panic("thaw() wants the int[] form of this metal - use the matching "
                 "thaw_int / thaw_i64 / thaw_float", "?", 0);
    FzIntArr *a = fz_intarr_new();
    for (size_t i = 0; i < m->n; i++) fz_intarr_push(a, 0);
    if (m->n) {
        fz_cl_int e = fz_cl_EnqueueRead(fz_cl_q, (fz_cl_mem)m->mem, FZ_CL_TRUE, 0,
                                        sizeof(int) * m->n, a->d, 0, NULL, NULL);
        if (e != FZ_CL_SUCCESS) fz_panic("read back from the GPU failed", "?", 0);
    }
    return a;
}
/* metal_read_into(m, dst): the same readback as thaw_int(), but straight into
   an int[] you already own - no allocation, so it is safe to call per frame. */
static void fz_metal_read_into(FzMetal *m, FzIntArr *dst) {
    if (!m) fz_panic("metal_read_into() was given no metal", "?", 0);
    if (m->elem != FZ_MT_INT)
        fz_panic("metal_read_into() wants an int[] metal", "?", 0);
    if (!dst || !dst->d) fz_panic("metal_read_into() was given no destination", "?", 0);
    if ((size_t)dst->len < m->n)
        fz_panic("metal_read_into() destination is smaller than the metal", "?", 0);
    if (m->n) {
        fz_cl_int e = fz_cl_rd("readback", (fz_cl_mem)m->mem,
                               sizeof(int) * m->n, dst->d);
        if (e != FZ_CL_SUCCESS) fz_panic("read back from the GPU failed", "?", 0);
    }
}

static FzI64Arr *fz_metal_thaw_i64(FzMetal *m) {
    if (!m) fz_panic("thaw() was given no metal", "?", 0);
    if (m->elem != FZ_MT_I64)
        fz_panic("thaw() wants the int64[] form of this metal", "?", 0);
    FzI64Arr *a = fz_i64arr_new();
    for (size_t i = 0; i < m->n; i++) fz_i64arr_push(a, 0);
    if (m->n) {
        fz_cl_int e = fz_cl_EnqueueRead(fz_cl_q, (fz_cl_mem)m->mem, FZ_CL_TRUE, 0,
                                        sizeof(long long) * m->n, a->d, 0, NULL, NULL);
        if (e != FZ_CL_SUCCESS) fz_panic("read back from the GPU failed", "?", 0);
    }
    return a;
}
static FzFloatArr *fz_metal_thaw_float(FzMetal *m) {
    if (!m) fz_panic("thaw() was given no metal", "?", 0);
    if (m->elem != FZ_MT_FLOAT)
        fz_panic("thaw() wants the float[] form of this metal", "?", 0);
    FzFloatArr *a = fz_floatarr_new();
    for (size_t i = 0; i < m->n; i++) fz_floatarr_push(a, 0.0);
    if (m->n) {
        float *narrow = (float *)malloc(sizeof(float) * m->n);
        if (!narrow) fz_panic("out of memory", "?", 0);
        fz_cl_int e = fz_cl_EnqueueRead(fz_cl_q, (fz_cl_mem)m->mem, FZ_CL_TRUE, 0,
                                        sizeof(float) * m->n, narrow, 0, NULL, NULL);
        if (e != FZ_CL_SUCCESS) { free(narrow); fz_panic("read back from the GPU failed", "?", 0); }
        for (size_t i = 0; i < m->n; i++) a->d[i] = (double)narrow[i];
        free(narrow);
    }
    return a;
}

/* build (once per name) and cache the program */
static FzClProg *fz_cl_program_for(const char *name, const char *src,
                                  const char *file, int line) {
    for (FzClProg *p = fz_cl_progs; p; p = p->next)
        if (strcmp(p->name, name) == 0) return p;
    fz_cl_int e = 0;
    size_t len = strlen(src);
    const char *one = src;
    fz_cl_program prog = fz_cl_CreateProgramWithSource(fz_cl_ctx, 1, &one, &len, &e);
    if (!prog || e != FZ_CL_SUCCESS)
        fz_panic("the GPU refused the kernel source", file, line);
    e = fz_cl_BuildProgram(prog, 1, &fz_cl_dev, "-cl-std=CL1.2", NULL, NULL);
    if (e != FZ_CL_SUCCESS) {
        char log[4096];
        size_t got = 0;
        fz_cl_GetProgramBuildInfo(prog, fz_cl_dev, FZ_CL_PROGRAM_BUILD_LOG,
                                  sizeof log, log, &got);
        if (got >= sizeof log) got = sizeof log - 1;
        log[got] = 0;
        fprintf(stderr, "\n--- kernel %s failed to build ---\n%s\n", name, log);
        fz_panic("the GPU could not compile that kernel", file, line);
    }
    FzClProg *node = (FzClProg *)calloc(1, sizeof(FzClProg));
    snprintf(node->name, sizeof node->name, "%s", name);
    node->prog = prog;
    node->kern = fz_cl_CreateKernel(prog, name, &e);
    if (!node->kern || e != FZ_CL_SUCCESS)
        fz_panic("could not create that kernel", file, line);
    node->next = fz_cl_progs;
    fz_cl_progs = node;
    return node;
}

/* a scalar kernel argument: one number, the same for every element.
   kind 0 = int, 1 = int64, 2 = float - i holds the integer ones, d the float */
typedef struct { int kind; long long i; double d; } FzScalar;

/* forge: launch kname over n elements with the given metal arguments and
   scalars. Kernel arguments are laid out metals, scalars, out, n. */
static FzMetal *fz_metal_forge_s(const char *kname, const char *src, int elem,
                                 int nargs, FzMetal **args,
                                 int nscal, FzScalar *scal,
                                 const char *file, int line) {
    fz_cl_boot();
    if (fz_cl_ready != 1) fz_panic(fz_cl_why, file, line);
    if (nargs < 1) fz_panic("forge() needs at least one metal to work on", file, line);
    size_t n = args[0]->n;
    for (int i = 0; i < nargs; i++) {
        if (args[i]->elem != elem) {
            char why[160];
            snprintf(why, sizeof why,
                     "forge() was handed %s metal, but this kernel works on %s",
                     fz_metal_ename(args[i]->elem), fz_metal_ename(elem));
            fz_panic(why, file, line);
        }
        if (args[i]->n != n)
            fz_panic("forge() was given metals of different lengths", file, line);
    }
    fz_cl_program prog = fz_cl_program_for(kname, src, file, line);
    fz_cl_int e = 0;
    fz_cl_kernel k = fz_cl_CreateKernel(prog, kname, &e);
    if (!k || e != FZ_CL_SUCCESS) fz_panic("could not create that kernel", file, line);
    FzMetal *out = fz_metal_new(n, elem);
    for (int i = 0; i < nargs; i++)
        fz_cl_SetKernelArg(k, (fz_cl_uint)i, sizeof(fz_cl_mem), &args[i]->mem);
    for (int i = 0; i < nscal; i++) {
        fz_cl_uint ai = (fz_cl_uint)(nargs + i);
        if (scal[i].kind == 0) {
            int v = (int)scal[i].i;
            fz_cl_SetKernelArg(k, ai, sizeof(int), &v);
        } else if (scal[i].kind == 1) {
            long long v = (long long)scal[i].i;
            fz_cl_SetKernelArg(k, ai, sizeof(long long), &v);
        } else {
            float v = (float)scal[i].d;
            fz_cl_SetKernelArg(k, ai, sizeof(float), &v);
        }
    }
    fz_cl_mem om = (fz_cl_mem)out->mem;
    fz_cl_SetKernelArg(k, (fz_cl_uint)(nargs + nscal), sizeof(fz_cl_mem), &om);
    int ni = (int)n;
    fz_cl_SetKernelArg(k, (fz_cl_uint)(nargs + nscal + 1), sizeof(int), &ni);
    /* let the driver choose the work-group size: a fixed 64 makes a launch of
       16 elements invalid, and the kernel guards the tail anyway */
    size_t gsz = n ? n : 1;
    e = fz_cl_EnqueueNDRange(fz_cl_q, k, 1, NULL, &gsz, NULL, 0, NULL, NULL);
    if (e != FZ_CL_SUCCESS) fz_panic("the GPU rejected the launch", file, line);
    /* no clFinish: the queue is in-order, the GPU pipelines these */
    fz_cl_ReleaseKernel(k);
    return out;
}

/* ---- the general forge -------------------------------------------------

   One kernel argument, in the order the kernel signature declares them:

     kind 0   map metal     a cl_mem, one element handed to each work item
     kind 1   gather metal  a cl_mem, the whole array, indexed by the kernel
     kind 2   int scalar
     kind 3   int64 scalar
     kind 4   float scalar

   A gather metal is followed in the signature by its length, which the
   runtime fills in here - the kernel never has to be told.  That is what
   makes a per-pixel kernel possible: one thread can walk a whole triangle
   list, which an elementwise map can never do.

   nfixed is the work-item count when there is no map metal to take it from;
   0 means "take it from the first map metal".  into, when given, is an
   existing metal the result is written to instead of a fresh allocation -
   the per-frame path for a framebuffer. */
typedef struct FzKArg {
    int kind;
    FzMetal *m;
    double d;
    long long i;
} FzKArg;

static FzMetal *fz_metal_forge_x(const char *kname, const char *src, int elem,
                                 int nfixed, int nk, FzKArg *ka, FzMetal *into,
                                 const char *file, int line) {
    fz_cl_boot();
    if (fz_cl_ready != 1) fz_panic(fz_cl_why, file, line);
    size_t n = (size_t)(nfixed > 0 ? nfixed : 0);
    int have_n = nfixed > 0;
    for (int i = 0; i < nk; i++) {
        if (ka[i].kind != 0) continue;
        if (!ka[i].m) fz_panic("forge() was handed a null metal", file, line);
        if (ka[i].m->elem != elem) {
            char why[160];
            snprintf(why, sizeof why,
                     "forge() was handed %s metal, but this kernel works on %s",
                     fz_metal_ename(ka[i].m->elem), fz_metal_ename(elem));
            fz_panic(why, file, line);
        }
        if (!have_n) { n = ka[i].m->n; have_n = 1; }
        else if (ka[i].m->n != n)
            fz_panic("forge() was given metals of different lengths", file, line);
    }
    if (!have_n) fz_panic("forge() has no length to run over", file, line);
    for (int i = 0; i < nk; i++) {
        if (ka[i].kind != 1) continue;
        if (!ka[i].m) fz_panic("forge() was handed a null metal", file, line);
    }
    if (into) {
        if (into->elem != elem) fz_panic("forge_into() was given a metal of the "
                                         "wrong kind", file, line);
        if (into->n != n) fz_panic("forge_into() was given a metal of the wrong "
                                   "length", file, line);
    }
    FzClProg *pn = fz_cl_program_for(kname, src, file, line);
    fz_cl_kernel k = pn->kern;
    FzMetal *out = into ? into : fz_metal_new(n, elem);
    fz_cl_int e = 0;
    fz_cl_uint ai = 0;
    for (int i = 0; i < nk; i++) {
        if (ka[i].kind == 0) {
            fz_cl_SetKernelArg(k, ai++, sizeof(fz_cl_mem), &ka[i].m->mem);
        } else if (ka[i].kind == 1) {
            /* the buffer, then its length - the kernel signature declares
               the pair, so the order here is the order it reads them */
            int ln2 = (int)ka[i].m->n;
            fz_cl_SetKernelArg(k, ai++, sizeof(fz_cl_mem), &ka[i].m->mem);
            fz_cl_SetKernelArg(k, ai++, sizeof(int), &ln2);
        } else if (ka[i].kind == 2) {
            int v = (int)ka[i].i;
            fz_cl_SetKernelArg(k, ai++, sizeof(int), &v);
        } else if (ka[i].kind == 3) {
            long long v = (long long)ka[i].i;
            fz_cl_SetKernelArg(k, ai++, sizeof(long long), &v);
        } else {
            float v = (float)ka[i].d;
            fz_cl_SetKernelArg(k, ai++, sizeof(float), &v);
        }
    }
    fz_cl_mem om = (fz_cl_mem)out->mem;
    fz_cl_SetKernelArg(k, ai++, sizeof(fz_cl_mem), &om);
    int ni = (int)n;
    fz_cl_SetKernelArg(k, ai++, sizeof(int), &ni);
    size_t gsz = n ? n : 1;
    e = fz_cl_EnqueueNDRange(fz_cl_q, k, 1, NULL, &gsz, NULL, 0, NULL, NULL);
    if (e != FZ_CL_SUCCESS) fz_panic("the GPU rejected the launch", file, line);
    /* no clFinish: the queue is in-order, the GPU pipelines these */
    return out;
}

/* allocate a metal with no host array behind it: a framebuffer that lives on
   the GPU and is written by forge_into() every frame */
static FzMetal *fz_metal_alloc(int n, int elem) {
    return fz_metal_new((size_t)(n > 0 ? n : 0), elem);
}

/* ---- the tiled GPU rasteriser --------------------------------------------

   gpu_frame() is the fast path: one kernel launch per frame.

   Every triangle in the soup is projected to screen space on the CPU, flat
   shaded, and binned into 32x32 pixel tiles.  One work-item per pixel then
   tests only the triangles that overlap its own tile - typically a handful -
   with 2D edge functions and a 1/z depth test.  Cost per pixel is bounded by
   the local triangle density, not by the size of the scene.

   The strip list, the tile bin and the tile counts are heap arrays that grow
   on demand, so there is no ceiling on triangles, tiles or bin entries.

   Optional passes, all on the same metal, no readback anywhere:

     gpu_shadow(on, res, strength, bias)  a real shadow map: the soup is
                                          projected from the light into an
                                          ortho depth buffer and sampled with
                                          a 3x3 PCF in the raster kernel.
     gpu_ao(on, strength, radius, curve, r, g, b)
                                          screen-space ambient occlusion over
                                          the depth buffer the raster writes.
                                          curve reshapes the falloff (1 linear,
                                          >1 tight contact core, <1 wide skirt);
                                          (r, g, b) is where the occlusion goes
                                          - black darkens, a colour tints it.
     gpu_fog(on, r, g, b, density, start)
                                          exponential distance haze blended
                                          toward (r, g, b).  The sky is at
                                          infinity and becomes the fog colour
                                          itself, so the horizon has no seam.
     gpu_post(fb, w, h, vig, contrast, sat, bloom)
                                          the post_fx chain as a kernel, so a
                                          GPU frame keeps its vignette.

   cam[] layout, 24 floats:
     0..2   camera position        x y z
     3..5   camera right           x y z
     6..8   camera up              x y z
     9..11  camera forward         x y z
     12     tan(fov / 2)
     13     aspect (w / h)
     14..16 light direction        x y z  (pointing TOWARD the light)
     17     ambient
     18..20 sky colour             r g b
     21..23 ground colour          r g b
*/

#define FZ_TILE       16
#define FZ_TILE_SH    32   /* coarser tiles for the shadow map: 4x fewer tiles to bin */
#define FZ_GT_MAXW    4096
#define FZ_GT_MAXH    4096

/* Barycentric plane coefficients instead of raw screen vertices: the
   coverage test is then three plane evaluations w_i = a_i*x + b_i*y + c_i
   (inside when all three are >= 0, the sign folded into the coefficients),
   and the depth interpolation is iw = w0*p0 + w1*p1 + w2*p2 with
   p_i = iw_i / |area| already folded in.  That replaces two divisions and
   ~20 flops per triangle test in the kernel with nine FMAs. */
typedef struct {
    float a0, b0, c0;
    float a1, b1, c1;
    float a2, b2, c2;
    float p0, p1, p2;
    float r, g, b;
    float minx, miny, maxx, maxy;
    float pad0;                 /* keep the stride a multiple of 16 bytes */
} FzStri;

/* fill the coefficients from three screen points; 0 = degenerate, skip it */
static int fz_gt_fill_stri(FzStri *s, const float *px, const float *py,
                           const float *iw, float r, float g, float b) {
    float x0 = px[0], y0 = py[0], x1 = px[1], y1 = py[1], x2 = px[2], y2 = py[2];
    float area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
    float sg, inv;
    if (area > -1e-9f && area < 1e-9f) return 0;
    sg = area > 0.0f ? 1.0f : -1.0f;
    inv = 1.0f / (area * sg);
    s->a0 = (y1 - y2) * sg; s->b0 = (x2 - x1) * sg; s->c0 = (x1 * y2 - x2 * y1) * sg;
    s->a1 = (y2 - y0) * sg; s->b1 = (x0 - x2) * sg; s->c1 = (x2 * y0 - x0 * y2) * sg;
    s->a2 = (y0 - y1) * sg; s->b2 = (x1 - x0) * sg; s->c2 = (x0 * y1 - x1 * y0) * sg;
    s->p0 = iw[0] * inv; s->p1 = iw[1] * inv; s->p2 = iw[2] * inv;
    s->r = r; s->g = g; s->b = b;
    s->minx = px[0]; if (px[1] < s->minx) s->minx = px[1]; if (px[2] < s->minx) s->minx = px[2];
    s->maxx = px[0]; if (px[1] > s->maxx) s->maxx = px[1]; if (px[2] > s->maxx) s->maxx = px[2];
    s->miny = py[0]; if (py[1] < s->miny) s->miny = py[1]; if (py[2] < s->miny) s->miny = py[2];
    s->maxy = py[0]; if (py[1] > s->maxy) s->maxy = py[1]; if (py[2] > s->maxy) s->maxy = py[2];
    return 1;
}

typedef struct {
    FzStri *stri; int stri_cap, stri_n;
    int *off, *lst, *cnt, *cur;
    int tile_cap, ent_cap;
} FzBin;

static FzBin fz_gt_main, fz_gt_shad;

static int   fz_gt_sh_on = 0, fz_gt_sh_res = 1024, fz_gt_sh_soft = 2;
static float fz_gt_sh_str = 0.55f, fz_gt_sh_bias = 0.0025f;
static int   fz_gt_ao_on = 0;
static float fz_gt_ao_str = 0.30f, fz_gt_ao_rad = 1.0f;
static float fz_gt_ao_curve = 1.0f;
static float fz_gt_ao_r = 0.0f, fz_gt_ao_g = 0.0f, fz_gt_ao_b = 0.0f;
static int   fz_gt_fog_on = 0;
static float fz_gt_fog_r = 0.62f, fz_gt_fog_g = 0.70f, fz_gt_fog_b = 0.80f;
static float fz_gt_fog_den = 0.02f, fz_gt_fog_start = 8.0f;

static void *fz_gt_realloc(void *p, size_t bytes, const char *what) {
    void *q = realloc(p, bytes ? bytes : 1);
    if (!q) fz_panic("the GPU rasteriser is out of memory", what, 0);
    return q;
}

static void fz_gt_reserve(FzBin *b, int ntiles, int nstri, int nent) {
    if (nstri > b->stri_cap) {
        int cap = b->stri_cap ? b->stri_cap : 8192;
        while (cap < nstri) cap += cap / 2 + 1024;
        b->stri = (FzStri *)fz_gt_realloc(b->stri, sizeof(FzStri) * (size_t)cap,
                                          "strip list");
        b->stri_cap = cap;
    }
    if (ntiles > b->tile_cap) {
        int cap = b->tile_cap ? b->tile_cap : 4096;
        while (cap < ntiles) cap += cap / 2 + 256;
        b->off = (int *)fz_gt_realloc(b->off, sizeof(int) * (size_t)(cap + 1), "tile bin");
        b->cnt = (int *)fz_gt_realloc(b->cnt, sizeof(int) * (size_t)cap, "tile bin");
        b->cur = (int *)fz_gt_realloc(b->cur, sizeof(int) * (size_t)cap, "tile bin");
        b->tile_cap = cap;
    }
    if (nent > b->ent_cap) {
        int cap = b->ent_cap ? b->ent_cap : 65536;
        while (cap < nent) cap += cap / 2 + 4096;
        b->lst = (int *)fz_gt_realloc(b->lst, sizeof(int) * (size_t)cap, "tile list");
        b->ent_cap = cap;
    }
}
static const char *FZ_GT_SRC =
"typedef struct { float a0,b0,c0, a1,b1,c1, a2,b2,c2, p0,p1,p2, r,g,b, minx,miny,maxx,maxy, pad0; } Stri;\n"
"static inline int fz_edge(int si, __global const Stri *S, float fx, float fy, float *iw)\n"
"{\n"
"    float w0 = S[si].a0 * fx + S[si].b0 * fy + S[si].c0;\n"
"    if (w0 < 0.0f) return 0;\n"
"    float w1 = S[si].a1 * fx + S[si].b1 * fy + S[si].c1;\n"
"    if (w1 < 0.0f) return 0;\n"
"    float w2 = S[si].a2 * fx + S[si].b2 * fy + S[si].c2;\n"
"    if (w2 < 0.0f) return 0;\n"
"    *iw = w0 * S[si].p0 + w1 * S[si].p1 + w2 * S[si].p2;\n"
"    return 1;\n"
"}\n"
"static inline float fz_shadow_box(__global const float *B, int nb,\n"
"                                  float wx, float wy, float wz,\n"
"                                  float lx, float ly, float lz)\n"
"{\n"
"    /* the light ray is traced against every caster box.  t0 is the entry\n"
"       distance, so a hit needs t0 > eps: a surface never shadows itself,\n"
"       which is what removes the acne a depth bias only trades away. */\n"
"    for (int i = 0; i < nb; i++) {\n"
"        float t0 = 0.0f, t1 = 1e30f, ta, tb, iv, sw;\n"
"        float ax = B[i * 6], ay = B[i * 6 + 1], az = B[i * 6 + 2];\n"
"        float bx = B[i * 6 + 3], by = B[i * 6 + 4], bz = B[i * 6 + 5];\n"
"        if (lx > -1e-7f && lx < 1e-7f) {\n"
"            if (wx < ax || wx > bx) continue;\n"
"        } else {\n"
"            iv = 1.0f / lx;\n"
"            ta = (ax - wx) * iv; tb = (bx - wx) * iv;\n"
"            if (ta > tb) { sw = ta; ta = tb; tb = sw; }\n"
"            if (ta > t0) t0 = ta; if (tb < t1) t1 = tb;\n"
"            if (t0 > t1) continue;\n"
"        }\n"
"        if (ly > -1e-7f && ly < 1e-7f) {\n"
"            if (wy < ay || wy > by) continue;\n"
"        } else {\n"
"            iv = 1.0f / ly;\n"
"            ta = (ay - wy) * iv; tb = (by - wy) * iv;\n"
"            if (ta > tb) { sw = ta; ta = tb; tb = sw; }\n"
"            if (ta > t0) t0 = ta; if (tb < t1) t1 = tb;\n"
"            if (t0 > t1) continue;\n"
"        }\n"
"        if (lz > -1e-7f && lz < 1e-7f) {\n"
"            if (wz < az || wz > bz) continue;\n"
"        } else {\n"
"            iv = 1.0f / lz;\n"
"            ta = (az - wz) * iv; tb = (bz - wz) * iv;\n"
"            if (ta > tb) { sw = ta; ta = tb; tb = sw; }\n"
"            if (ta > t0) t0 = ta; if (tb < t1) t1 = tb;\n"
"            if (t0 > t1) continue;\n"
"        }\n"
"        if (t0 > 1e-3f && t1 > t0) return 0.0f;\n"
"    }\n"
"    return 1.0f;\n"
"}\n"
"\n"
"static inline float fz_shadow(__global const float *shd, int shres,\n"
"                            float wx, float wy, float wz,\n"
"                            __global const float *LM, float bias, int soft)\n"
"{\n"
"    float sx = LM[0] * wx + LM[1] * wy + LM[2] * wz + LM[3];\n"
"    float sy = LM[4] * wx + LM[5] * wy + LM[6] * wz + LM[7];\n"
"    float sd = LM[8] * wx + LM[9] * wy + LM[10] * wz + LM[11];\n"
"    if (sx <= 0.0f || sx >= 1.0f || sy <= 0.0f || sy >= 1.0f) return 1;\n"
"    if (soft <= 0) {\n"
"        int cx = (int)(sx * (float)shres);\n"
"        int cy = (int)(sy * (float)shres);\n"
"        if (cx < 0) cx = 0; if (cx >= shres) cx = shres - 1;\n"
"        if (cy < 0) cy = 0; if (cy >= shres) cy = shres - 1;\n"
"        return (sd - bias <= shd[cy * shres + cx]) ? 1.0f : 0.0f;\n"
"    }\n"
"    if (soft == 1) {\n"
"        float fx = sx * (float)shres - 0.5f;\n"
"        float fy = sy * (float)shres - 0.5f;\n"
"        int x0 = (int)floor(fx), y0 = (int)floor(fy);\n"
"        float tx = fx - (float)x0, ty = fy - (float)y0;\n"
"        float wx0 = 1.0f - tx, wy0 = 1.0f - ty;\n"
"        int x1 = x0 + 1, y1 = y0 + 1;\n"
"        if (x0 < 0) x0 = 0; if (x0 >= shres) x0 = shres - 1;\n"
"        if (x1 < 0) x1 = 0; if (x1 >= shres) x1 = shres - 1;\n"
"        if (y0 < 0) y0 = 0; if (y0 >= shres) y0 = shres - 1;\n"
"        if (y1 < 0) y1 = 0; if (y1 >= shres) y1 = shres - 1;\n"
"        float lit = 0.0f;\n"
"        if (sd - bias <= shd[y0 * shres + x0]) lit += wx0 * wy0;\n"
"        if (sd - bias <= shd[y0 * shres + x1]) lit += tx * wy0;\n"
"        if (sd - bias <= shd[y1 * shres + x0]) lit += wx0 * ty;\n"
"        if (sd - bias <= shd[y1 * shres + x1]) lit += tx * ty;\n"
"        return lit;\n"
"    }\n"
"    int rad = (soft > 3) ? 2 : soft - 1;\n"
"    int cx = (int)(sx * (float)shres);\n"
"    int cy = (int)(sy * (float)shres);\n"
"    float lit = 0.0f;\n"
"    float taps = 0.0f;\n"
"    for (int dy = -rad; dy <= rad; dy++) {\n"
"        int yy = cy + dy; if (yy < 0) yy = 0; if (yy >= shres) yy = shres - 1;\n"
"        for (int dx = -rad; dx <= rad; dx++) {\n"
"            int xx = cx + dx; if (xx < 0) xx = 0; if (xx >= shres) xx = shres - 1;\n"
"            if (sd - bias <= shd[yy * shres + xx]) lit += 1.0f;\n"
"            taps += 1.0f;\n"
"        }\n"
"    }\n"
"    return lit / taps;\n"
"}\n"
"__kernel void fz_tile_raster(__global const Stri *S,\n"
"                             __global const int *off,\n"
"                             __global const int *lst,\n"
"                             __global int *out,\n"
"                             __global float *dep,\n"
"                             int w, int h, int gt, int ts,\n"
"                             float camx, float camy, float camz,\n"
"                             float fwx, float fwy, float fwz,\n"
"                             float upx, float upy, float upz,\n"
"                             float rgx, float rgy, float rgz,\n"
"                             float th, float aspect,\n"
"                             float skyr, float skyg, float skyb,\n"
"                             float gndr, float gndg, float gndb,\n"
"                             __global const float *shd,\n"
"                             __global const float *LM,\n"
"                             int shres, float shstr, float shbias, int shon,\n"
"                             int shsoft,\n"
"                             __global const float *B, int nbox,\n"
"                             float ldx, float ldy, float ldz,\n"
"                             float fogden, float fogstart,\n"
"                             float fogr, float fogg, float fogb, int fogon)\n"
"{\n"
"    int px = (int)get_global_id(0), py = (int)get_global_id(1);\n"
"    if (px >= w || py >= h) return;\n"
"    int t = (py / ts) * gt + (px / ts);\n"
"    int lo = off[t], hi = off[t + 1];\n"
"    float fx = (float)px + 0.5f, fy = (float)py + 0.5f;\n"
"    float best = 0.0f, iw = 0.0f;\n"
"    int bi = -1;\n"
"    for (int i = lo; i < hi; i++) {\n"
"        int si = lst[i];\n"
"        if (fx < S[si].minx || fx > S[si].maxx ||\n"
"            fy < S[si].miny || fy > S[si].maxy) continue;\n"
"        if (!fz_edge(si, S, fx, fy, &iw)) continue;\n"
"        if (iw > best) { best = iw; bi = si; }\n"
"    }\n"
"    if (bi >= 0) {\n"
"        float r = S[bi].r, g = S[bi].g, b = S[bi].b;\n"
"        float z = 1.0f / best;\n"
"        dep[py * w + px] = z;\n"
"        float u = ((fx / (float)w) * 2.0f - 1.0f) * th * aspect;\n"
"        float v = (1.0f - (fy / (float)h) * 2.0f) * th;\n"
"        float wx = camx + rgx * (u * z) + upx * (v * z) + fwx * z;\n"
"        float wy = camy + rgy * (u * z) + upy * (v * z) + fwy * z;\n"
"        float wz = camz + rgz * (u * z) + upz * (v * z) + fwz * z;\n"
"        if (shon) {\n"
"            float lit = fz_shadow(shd, shres, wx, wy, wz, LM, shbias, shsoft);\n"
"            /* boxes are exact; the map is left with the props alone */\n"
"            if (nbox > 0) { lit *= fz_shadow_box(B, nbox, wx, wy, wz, ldx, ldy, ldz); }\n"
"            float k = 1.0f - shstr * (1.0f - lit);\n"
"            r *= k; g *= k; b *= k;\n"
"        }\n"
"        if (fogon && fogden > 0.0f) {\n"
"            /* distance to the eye is |ray dir| * z, not z: the ray is not\n"
"               axis-aligned off-centre, and z alone bends the fog by angle */\n"
"            float ddx = fwx + rgx * u + upx * v;\n"
"            float ddy = fwy + rgy * u + upy * v;\n"
"            float ddz = fwz + rgz * u + upz * v;\n"
"            float d = sqrt(ddx * ddx + ddy * ddy + ddz * ddz) * z;\n"
"            float f = 1.0f - exp(-fogden * (d > fogstart ? d - fogstart : 0.0f));\n"
"            if (f > 1.0f) f = 1.0f;\n"
"            r = r + (fogr - r) * f;\n"
"            g = g + (fogg - g) * f;\n"
"            b = b + (fogb - b) * f;\n"
"        }\n"
"        int ri = (int)(r * 255.0f + 0.5f);\n"
"        int gi = (int)(g * 255.0f + 0.5f);\n"
"        int bv = (int)(b * 255.0f + 0.5f);\n"
"        ri = ri > 255 ? 255 : (ri < 0 ? 0 : ri);\n"
"        gi = gi > 255 ? 255 : (gi < 0 ? 0 : gi);\n"
"        bv = bv > 255 ? 255 : (bv < 0 ? 0 : bv);\n"
"        out[py * w + px] = (int)(0xFF000000u | ((unsigned)ri << 16) |\n"
"                                 ((unsigned)gi << 8) | (unsigned)bv);\n"
"        return;\n"
"    }\n"
"    dep[py * w + px] = 0.0f;\n"
"    if (fogon && fogden > 0.0f) {\n"
"        /* sky is at infinity: it IS the fog, so the horizon has no seam */\n"
"        int sr = (int)(fogr * 255.0f + 0.5f);\n"
"        int sg = (int)(fogg * 255.0f + 0.5f);\n"
"        int sb = (int)(fogb * 255.0f + 0.5f);\n"
"        sr = sr > 255 ? 255 : (sr < 0 ? 0 : sr);\n"
"        sg = sg > 255 ? 255 : (sg < 0 ? 0 : sg);\n"
"        sb = sb > 255 ? 255 : (sb < 0 ? 0 : sb);\n"
"        out[py * w + px] = (int)(0xFF000000u | ((unsigned)sr << 16) |\n"
"                                 ((unsigned)sg << 8) | (unsigned)sb);\n"
"        return;\n"
"    }\n"
"    float u = ((fx / (float)w) * 2.0f - 1.0f) * th * aspect;\n"
"    float v = (1.0f - (fy / (float)h) * 2.0f) * th;\n"
"    float dx = fwx + rgx * u + upx * v;\n"
"    float dy = fwy + rgy * u + upy * v;\n"
"    float dz = fwz + rgz * u + upz * v;\n"
"    float dl = sqrt(dx * dx + dy * dy + dz * dz);\n"
"    float g = dl > 1e-6f ? dy / dl : 0.0f;\n"
"    g = g < 0.0f ? 0.0f : g;\n"
"    int ri = (int)((gndr + (skyr - gndr) * g) * 255.0f + 0.5f);\n"
"    int gi = (int)((gndg + (skyg - gndg) * g) * 255.0f + 0.5f);\n"
"    int bv = (int)((gndb + (skyb - gndb) * g) * 255.0f + 0.5f);\n"
"    ri = ri > 255 ? 255 : (ri < 0 ? 0 : ri);\n"
"    gi = gi > 255 ? 255 : (gi < 0 ? 0 : gi);\n"
"    bv = bv > 255 ? 255 : (bv < 0 ? 0 : bv);\n"
"    out[py * w + px] = (int)(0xFF000000u | ((unsigned)ri << 16) |\n"
"                             ((unsigned)gi << 8) | (unsigned)bv);\n"
"}\n"
"__kernel void fz_sh_raster(__global const Stri *S,\n"
"                           __global const int *off,\n"
"                           __global const int *lst,\n"
"                           __global float *shd,\n"
"                           int res, int gt, int ts)\n"
"{\n"
"    int px = (int)get_global_id(0), py = (int)get_global_id(1);\n"
"    if (px >= res || py >= res) return;\n"
"    int t = (py / ts) * gt + (px / ts);\n"
"    int lo = off[t], hi = off[t + 1];\n"
"    float fx = (float)px + 0.5f, fy = (float)py + 0.5f;\n"
"    float best = 2.0f, d = 0.0f;\n"
"    for (int i = lo; i < hi; i++) {\n"
"        int si = lst[i];\n"
"        if (!fz_edge(si, S, fx, fy, &d)) continue;\n"
"        if (d < best) best = d;\n"
"    }\n"
"    if (best < 2.0f) shd[py * res + px] = best;\n"
"}\n"
"__kernel void fz_ao_pass(__global int *img, __global const float *dep,\n"
"                         int w, int h, float th, float aspect,\n"
"                         float strength, float radius,\n"
"                         float curve, float aor, float aog, float aob)\n"
"{\n"
"    int px = (int)get_global_id(0), py = (int)get_global_id(1);\n"
"    if (px >= w || py >= h) return;\n"
"    int idx = py * w + px;\n"
"    float z = dep[idx];\n"
"    if (z <= 0.0f) return;\n"
"    float fx = (float)px + 0.5f, fy = (float)py + 0.5f;\n"
"    float rpx = radius * (0.5f * (float)h) / (th * z);\n"
"    if (rpx < 1.5f) rpx = 1.5f;\n"
"    if (rpx > 48.0f) rpx = 48.0f;\n"
"    float occ = 0.0f;\n"
"    float phase = (float)((px * 7 + py * 13) & 255) * 0.0245437f;\n"
"    for (int i = 0; i < 8; i++) {\n"
"        float a = (float)i * 0.7853982f + phase;\n"
"        int sx = (int)(fx + cos(a) * rpx);\n"
"        int sy = (int)(fy + sin(a) * rpx);\n"
"        if (sx < 0 || sy < 0 || sx >= w || sy >= h) continue;\n"
"        float z2 = dep[sy * w + sx];\n"
"        if (z2 <= 0.0f) continue;\n"
"        float dz = z - z2;\n"
"        if (dz > 0.02f * z && dz < radius) {\n"
"            float o = dz / radius;\n"
"            if (o > 1.0f) o = 1.0f;\n"
"            occ += o;\n"
"        }\n"
"    }\n"
"    occ = occ * 0.125f * strength;\n"
"    if (occ > 0.85f) occ = 0.85f;\n"
"    /* curve shapes the falloff: 1 is linear, >1 keeps the dark core\n"
"       tight to the contact and lets the skirt fade, <1 widens it */\n"
"    if (curve > 0.0f && curve != 1.0f) occ = pow(occ, curve);\n"
"    if (occ > 1.0f) occ = 1.0f;\n"
"    int c = img[idx];\n"
"    int r = (c >> 16) & 255, g = (c >> 8) & 255, b = c & 255;\n"
"    /* ao colour is where the shadow goes: black at (0,0,0), a tint\n"
"       otherwise.  occ = 1 lands exactly on the colour. */\n"
"    float kr = 1.0f - occ * (1.0f - aor);\n"
"    float kg = 1.0f - occ * (1.0f - aog);\n"
"    float kb = 1.0f - occ * (1.0f - aob);\n"
"    r = (int)(r * kr); g = (int)(g * kg); b = (int)(b * kb);\n"
"    img[idx] = (int)(0xFF000000u | ((unsigned)r << 16) | ((unsigned)g << 8) | (unsigned)b);\n"
"}\n"
"__kernel void fz_post_pass(__global int *img, int w, int h,\n"
"                           float vig, float contrast, float sat, float bloom)\n"
"{\n"
"    int px = (int)get_global_id(0), py = (int)get_global_id(1);\n"
"    if (px >= w || py >= h) return;\n"
"    int idx = py * w + px;\n"
"    int c = img[idx];\n"
"    float r = (float)((c >> 16) & 255);\n"
"    float g = (float)((c >> 8) & 255);\n"
"    float b = (float)(c & 255);\n"
"    if (bloom > 0.0f) {\n"
"        /* quarter-res bright pass, sampled bilinearly.  Each of the four\n"
"           neighbouring quarter-res cells is the box average of the bright\n"
"           pixels in its 4x4 block - the same downsample the CPU post_fx\n"
"           does, so both paths bloom identically. */\n"
"        float sx2 = ((float)px + 0.5f) * 0.25f - 0.5f;\n"
"        float sy2 = ((float)py + 0.5f) * 0.25f - 0.5f;\n"
"        int x0 = (int)floor(sx2), y0 = (int)floor(sy2);\n"
"        float tx = sx2 - (float)x0, ty = sy2 - (float)y0;\n"
"        float br = 0.0f, bg = 0.0f, bb = 0.0f;\n"
"        for (int j = 0; j < 2; j++) {\n"
"            int cy = y0 + j;\n"
"            float wy = j ? ty : (1.0f - ty);\n"
"            for (int i = 0; i < 2; i++) {\n"
"                int cx = x0 + i;\n"
"                float wgt = wy * (i ? tx : (1.0f - tx));\n"
"                float cr = 0.0f, cg = 0.0f, cb = 0.0f;\n"
"                int n = 0;\n"
"                for (int k = 0; k < 4; k++) {\n"
"                    int yy = cy * 4 + k;\n"
"                    if (yy < 0 || yy >= h) continue;\n"
"                    for (int m = 0; m < 4; m++) {\n"
"                        int xx = cx * 4 + m;\n"
"                        if (xx < 0 || xx >= w) continue;\n"
"                        int c2 = img[yy * w + xx];\n"
"                        float r2 = (float)((c2 >> 16) & 255);\n"
"                        float g2 = (float)((c2 >> 8) & 255);\n"
"                        float b2 = (float)(c2 & 255);\n"
"                        float l2 = r2 > g2 ? (r2 > b2 ? r2 : b2) : (g2 > b2 ? g2 : b2);\n"
"                        if (l2 > 183.0f) { cr += r2; cg += g2; cb += b2; n++; }\n"
"                    }\n"
"                }\n"
"                if (n > 0) {\n"
"                    br += wgt * cr / (float)n;\n"
"                    bg += wgt * cg / (float)n;\n"
"                    bb += wgt * cb / (float)n;\n"
"                }\n"
"            }\n"
"        }\n"
"        r += br * bloom; g += bg * bloom; b += bb * bloom;\n"
"    }\n"
"    if (vig > 0.0f) {\n"
"        float dx = ((float)px / (float)w) * 2.0f - 1.0f;\n"
"        float dy = ((float)py / (float)h) * 2.0f - 1.0f;\n"
"        float k = 1.0f - vig * (dx * dx + dy * dy) * 0.5f;\n"
"        if (k < 0.0f) k = 0.0f;\n"
"        r *= k; g *= k; b *= k;\n"
"    }\n"
"    r = (r - 128.0f) * contrast + 128.0f;\n"
"    g = (g - 128.0f) * contrast + 128.0f;\n"
"    b = (b - 128.0f) * contrast + 128.0f;\n"
"    float l = r * 0.299f + g * 0.587f + b * 0.114f;\n"
"    r = l + (r - l) * sat;\n"
"    g = l + (g - l) * sat;\n"
"    b = l + (b - l) * sat;\n"
"    if (r < 0.0f) r = 0.0f; if (r > 255.0f) r = 255.0f;\n"
"    if (g < 0.0f) g = 0.0f; if (g > 255.0f) g = 255.0f;\n"
"    if (b < 0.0f) b = 0.0f; if (b > 255.0f) b = 255.0f;\n"
"    img[idx] = (int)(0xFF000000u | ((unsigned)(int)(r + 0.5f) << 16) |\n"
"                     ((unsigned)(int)(g + 0.5f) << 8) |\n"
"                     (unsigned)(int)(b + 0.5f));\n"
"}\n"
"static inline float fzaa_lum(int c) {\n"
"    return 0.299f * (float)((c >> 16) & 255) + 0.587f * (float)((c >> 8) & 255)\n"
"         + 0.114f * (float)(c & 255);\n"
"}\n"
"static inline int fzaa_mix2(int a, int b, float wb) {\n"
"    float wa = 1.0f - wb;\n"
"    int r  = (int)((float)((a >> 16) & 255) * wa + (float)((b >> 16) & 255) * wb + 0.5f);\n"
"    int g  = (int)((float)((a >>  8) & 255) * wa + (float)((b >>  8) & 255) * wb + 0.5f);\n"
"    int bl = (int)((float)(a & 255) * wa + (float)(b & 255) * wb + 0.5f);\n"
"    return (int)(0xFF000000u | ((unsigned)r << 16) | ((unsigned)g << 8) | (unsigned)bl);\n"
"}\n"
"static inline int fzaa_tap(__global int *d, int w, int h, float x, float y) {\n"
"    int x0, y0, x1, y1, p00, p10, p01, p11;\n"
"    float fx, fy, w00, w10, w01, w11, r, g, b;\n"
"    if (x < 0.0f) x = 0.0f;\n"
"    if (y < 0.0f) y = 0.0f;\n"
"    if (x > (float)(w - 1)) x = (float)(w - 1);\n"
"    if (y > (float)(h - 1)) y = (float)(h - 1);\n"
"    x0 = (int)x; y0 = (int)y;\n"
"    x1 = x0 + 1 < w ? x0 + 1 : x0;\n"
"    y1 = y0 + 1 < h ? y0 + 1 : y0;\n"
"    fx = x - (float)x0; fy = y - (float)y0;\n"
"    w00 = (1.0f - fx) * (1.0f - fy); w10 = fx * (1.0f - fy);\n"
"    w01 = (1.0f - fx) * fy;          w11 = fx * fy;\n"
"    p00 = d[y0 * w + x0]; p10 = d[y0 * w + x1];\n"
"    p01 = d[y1 * w + x0]; p11 = d[y1 * w + x1];\n"
"    r = (float)((p00 >> 16) & 255) * w00 + (float)((p10 >> 16) & 255) * w10\n"
"      + (float)((p01 >> 16) & 255) * w01 + (float)((p11 >> 16) & 255) * w11;\n"
"    g = (float)((p00 >>  8) & 255) * w00 + (float)((p10 >>  8) & 255) * w10\n"
"      + (float)((p01 >>  8) & 255) * w01 + (float)((p11 >>  8) & 255) * w11;\n"
"    b = (float)(p00 & 255) * w00 + (float)(p10 & 255) * w10\n"
"      + (float)(p01 & 255) * w01 + (float)(p11 & 255) * w11;\n"
"    return (int)(0xFF000000u | ((unsigned)(int)(r + 0.5f) << 16)\n"
"                              | ((unsigned)(int)(g + 0.5f) << 8)\n"
"                              | (unsigned)(int)(b + 0.5f));\n"
"}\n"
"/* FXAA-lite: luminance edge detect + directional blend, src -> dst so the\n"
"   kernel never races with its own neighbourhood reads. */\n"
"__kernel void fz_aa_pass(__global int *src, __global int *dst, int w, int h, float k) {\n"
"    int px = (int)get_global_id(0), py = (int)get_global_id(1);\n"
"    int xm, xp, c, rgbA, rgbB, b1, b2, t, res;\n"
"    float lm, ln, ls, lw, le, lmin, lmax, range, thr, dirx, diry, reduce;\n"
"    float adx, ady, mn, rcp, fx, fy, lb;\n"
"    if (px >= w || py >= h) return;\n"
"    c = src[py * w + px];\n"
"    xm = px > 0 ? px - 1 : 0;\n"
"    xp = px < w - 1 ? px + 1 : w - 1;\n"
"    lm = fzaa_lum(c);\n"
"    ln = fzaa_lum(src[(py > 0 ? py - 1 : 0) * w + px]);\n"
"    ls = fzaa_lum(src[(py < h - 1 ? py + 1 : h - 1) * w + px]);\n"
"    lw = fzaa_lum(src[py * w + xm]);\n"
"    le = fzaa_lum(src[py * w + xp]);\n"
"    lmin = lm; lmax = lm;\n"
"    if (ln < lmin) lmin = ln; if (ln > lmax) lmax = ln;\n"
"    if (ls < lmin) lmin = ls; if (ls > lmax) lmax = ls;\n"
"    if (lw < lmin) lmin = lw; if (lw > lmax) lmax = lw;\n"
"    if (le < lmin) lmin = le; if (le > lmax) lmax = le;\n"
"    range = lmax - lmin;\n"
"    thr = lmax * 0.125f;\n"
"    if (thr < 0.0833f) thr = 0.0833f;\n"
"    if (range < thr) { dst[py * w + px] = c; return; }\n"
"    {\n"
"        float lnw = fzaa_lum(src[(py > 0 ? py - 1 : 0) * w + xm]);\n"
"        float lne = fzaa_lum(src[(py > 0 ? py - 1 : 0) * w + xp]);\n"
"        float lsw = fzaa_lum(src[(py < h - 1 ? py + 1 : h - 1) * w + xm]);\n"
"        float lse = fzaa_lum(src[(py < h - 1 ? py + 1 : h - 1) * w + xp]);\n"
"        dirx = -((lnw + lne) - (lsw + lse));\n"
"        diry =  ((lnw + lsw) - (lne + lse));\n"
"        reduce = (lnw + lne + lsw + lse) * 0.03125f;\n"
"        if (reduce < 0.0078125f) reduce = 0.0078125f;\n"
"        adx = dirx < 0.0f ? -dirx : dirx;\n"
"        ady = diry < 0.0f ? -diry : diry;\n"
"        mn = adx < ady ? adx : ady;\n"
"        rcp = 1.0f / (mn + reduce);\n"
"        dirx *= rcp; diry *= rcp;\n"
"        if (dirx >  8.0f) dirx =  8.0f;\n"
"        if (dirx < -8.0f) dirx = -8.0f;\n"
"        if (diry >  8.0f) diry =  8.0f;\n"
"        if (diry < -8.0f) diry = -8.0f;\n"
"        dirx *= 0.125f; diry *= 0.125f;\n"
"        fx = (float)px; fy = (float)py;\n"
"        rgbA = fzaa_mix2(\n"
"            fzaa_tap(src, w, h, fx + dirx * (1.0f / 3.0f - 0.5f), fy + diry * (1.0f / 3.0f - 0.5f)),\n"
"            fzaa_tap(src, w, h, fx + dirx * (2.0f / 3.0f - 0.5f), fy + diry * (2.0f / 3.0f - 0.5f)),\n"
"            0.5f);\n"
"        b1 = fzaa_tap(src, w, h, fx - dirx * 0.5f, fy - diry * 0.5f);\n"
"        b2 = fzaa_tap(src, w, h, fx + dirx * 0.5f, fy + diry * 0.5f);\n"
"        t = fzaa_mix2(b1, b2, 0.5f);\n"
"        rgbB = fzaa_mix2(rgbA, t, 0.5f);\n"
"        lb = fzaa_lum(rgbB);\n"
"        res = (lb < lmin || lb > lmax) ? rgbA : rgbB;\n"
"        dst[py * w + px] = (k < 1.0f) ? fzaa_mix2(c, res, k) : res;\n"
"    }\n"
"}\n"
"__kernel void fz_copy_pass(__global int *src, __global int *dst, int w, int h) {\n"
"    int px = (int)get_global_id(0), py = (int)get_global_id(1);\n"
"    if (px >= w || py >= h) return;\n"
"    dst[py * w + px] = src[py * w + px];\n"
"}\n";
typedef struct { fz_cl_mem m; size_t cap; } FzGtBuf;

static fz_cl_mem fz_gt_buf(FzGtBuf *b, size_t bytes, const char *what) {
    if (!b->m || b->cap < bytes) {
        fz_cl_int e = 0;
        size_t want = bytes < 4096 ? 4096 : bytes;
        fz_cl_mem m = fz_cl_CreateBuffer(fz_cl_ctx, FZ_CL_MEM_READ_WRITE, want, NULL, &e);
        if (!m || e != FZ_CL_SUCCESS) fz_panic(what, "?", 0);
        /* The old handle is replaced, so it has to go: clReleaseMemObject
           only drops the reference, any command still queued against it
           keeps it alive until it completes.  Without this every growth
           step orphans a buffer for the life of the process. */
        if (b->m && fz_cl_ReleaseMem) fz_cl_ReleaseMem(b->m);
        b->m = m; b->cap = want;
    }
    return b->m;
}

static FzGtBuf fz_gt_m_off, fz_gt_m_lst, fz_gt_m_stri, fz_gt_m_dep, fz_gt_m_shd;
static FzGtBuf fz_gt_m_aa;   /* AA scratch: the kernel reads src, writes here */
static FzGtBuf fz_gt_s_off, fz_gt_s_lst, fz_gt_s_stri, fz_gt_m_lm;

/* ---- the soup accumulator: world-space triangles built on the C side ---- */

static float *fz_soup = NULL;
static int    fz_soup_n = 0, fz_soup_cap = 0;   /* fz_soup_n counts triangles */
/* Shadow casters live in their own list: the shadow map must be built from
   every caster in the world, not just the ones inside the camera frustum, or
   shadows pop out of existence as their caster leaves the screen. */
static float *fz_shsoup = NULL;
static int    fz_shsoup_n = 0, fz_shsoup_cap = 0;

/* ---- analytic shadow casters ---------------------------------------------
   Boxes handed over as world AABBs (min xyz, max xyz, 6 floats each).  When
   this list is non-empty the kernel traces the light ray against them
   directly instead of sampling the shadow map: exact, so a shadow edge is a
   straight line at any angle, and a pure function of geometry + light
   direction, so it cannot shimmer between frames.  The map stays as the
   fallback for geometry that is not a box. */
static float *fz_shbox = NULL;
static int    fz_shbox_n = 0, fz_shbox_cap = 0;
static FzGtBuf fz_gt_m_shbox;
static float  fz_soup_cam[24];
static int    fz_soup_cam_ok = 0;
static int    fz_soup_nocull = 0;

/* push target: whichever soup gpu_soup_shadow() selected */
static float **fz_soup_tgt = &fz_soup;
static int    *fz_soup_ntgt = &fz_soup_n;
static int    *fz_soup_ctgt = &fz_soup_cap;

static void fz_soup_need(int ntris) {
    if (ntris > *fz_soup_ctgt) {
        int cap = *fz_soup_ctgt ? *fz_soup_ctgt : 65536;
        while (cap < ntris) cap += cap / 2 + 4096;
        *fz_soup_tgt = (float *)fz_gt_realloc(*fz_soup_tgt,
                                             sizeof(float) * 12 * (size_t)cap,
                                             "triangle soup");
        *fz_soup_ctgt = cap;
    }
}

/* gpu_soup_shadow(on): 1 = following soup_box/mesh pushes go to the shadow
   caster list and are NOT frustum-culled; 0 = back to the render soup. */
static void fz_gpu_soup_shadow(int on) {
    if (on) {
        fz_soup_tgt = &fz_shsoup; fz_soup_ntgt = &fz_shsoup_n;
        fz_soup_ctgt = &fz_shsoup_cap; fz_soup_nocull = 1;
    } else {
        fz_soup_tgt = &fz_soup; fz_soup_ntgt = &fz_soup_n;
        fz_soup_ctgt = &fz_soup_cap; fz_soup_nocull = 0;
    }
}

static void fz_gpu_soup_clear(void) { fz_soup_n = 0; fz_shsoup_n = 0; }

static void fz_gpu_soup_cam(FzFloatArr *cam) {
    int i;
    if (!cam || cam->len < 24) { fz_soup_cam_ok = 0; return; }
    for (i = 0; i < 24; i++) fz_soup_cam[i] = (float)cam->d[i];
    fz_soup_cam_ok = 1;
}

/* Reject a world AABB against the frustum implied by fz_soup_cam.
   This is a plane-vs-AABB test, not a corner test.  A corner test is wrong
   for any box that straddles the near plane: a 180-unit floor under your
   feet has its four far corners all projecting below the bottom of the
   screen, so "every corner is off the bottom" reads as "cull it" while the
   floor fills the frame.  That is what made the ground vanish (and its
   shadows with it) the moment you looked down. */
static int fz_soup_cull(float x0, float y0, float z0,
                        float x1, float y1, float z1) {
    float rx, ry, rz, ux, uy, uz, fx, fy, fz, th, tA;
    float mx, my, mz, ex, ey, ez, r;
    float pn[5][3], pd[5];
    int i;
    if (!fz_soup_cam_ok || fz_soup_nocull) return 0;
    rx = fz_soup_cam[3]; ry = fz_soup_cam[4]; rz = fz_soup_cam[5];
    ux = fz_soup_cam[6]; uy = fz_soup_cam[7]; uz = fz_soup_cam[8];
    fx = fz_soup_cam[9]; fy = fz_soup_cam[10]; fz = fz_soup_cam[11];
    th = fz_soup_cam[12]; tA = th * fz_soup_cam[13];
    /* inside = dot(p - cam, n) + d >= 0 */
    pn[0][0] = fx * tA - rx; pn[0][1] = fy * tA - ry; pn[0][2] = fz * tA - rz; pd[0] = 0.0f; /* right */
    pn[1][0] = fx * tA + rx; pn[1][1] = fy * tA + ry; pn[1][2] = fz * tA + rz; pd[1] = 0.0f; /* left  */
    pn[2][0] = fx * th - ux; pn[2][1] = fy * th - uy; pn[2][2] = fz * th - uz; pd[2] = 0.0f; /* top   */
    pn[3][0] = fx * th + ux; pn[3][1] = fy * th + uy; pn[3][2] = fz * th + uz; pd[3] = 0.0f; /* bot   */
    pn[4][0] = fx;           pn[4][1] = fy;           pn[4][2] = fz;           pd[4] = -0.05f; /* near */
    mx = (x0 + x1) * 0.5f - fz_soup_cam[0];
    my = (y0 + y1) * 0.5f - fz_soup_cam[1];
    mz = (z0 + z1) * 0.5f - fz_soup_cam[2];
    ex = (x1 - x0) * 0.5f; ey = (y1 - y0) * 0.5f; ez = (z1 - z0) * 0.5f;
    for (i = 0; i < 5; i++) {
        float nx = pn[i][0], ny = pn[i][1], nz = pn[i][2];
        r = mx * nx + my * ny + mz * nz + pd[i]
            + (nx < 0.0f ? -nx : nx) * ex
            + (ny < 0.0f ? -ny : ny) * ey
            + (nz < 0.0f ? -nz : nz) * ez;
        if (r < 0.0f) return 1;   /* the whole box is outside one plane */
    }
    return 0;
}

static void fz_soup_tri(float ax, float ay, float az,
                        float bx, float by, float bz,
                        float cx_, float cy_, float cz_,
                        float r, float g, float b) {
    float *t;
    fz_soup_need(*fz_soup_ntgt + 1);
    t = *fz_soup_tgt + (size_t)*fz_soup_ntgt * 12;
    t[0] = ax; t[1] = ay; t[2] = az;
    t[3] = bx; t[4] = by; t[5] = bz;
    t[6] = cx_; t[7] = cy_; t[8] = cz_;
    t[9] = r; t[10] = g; t[11] = b;
    (*fz_soup_ntgt)++;
}

/* gpu_soup_box(x, y, z, w, h, d, r, g, b) - centre + extents, axis aligned */
static void fz_gpu_soup_box_yaw(float x, float y, float z, float w, float h, float d,
                                float yaw, float r, float g, float b) {
    float hx = w * 0.5f, hy = h * 0.5f, hz = d * 0.5f;
    float c[8][3];
    float cy = 1.0f, sy = 0.0f;
    int i, k;
    if (yaw != 0.0f) { cy = (float)cos((double)yaw); sy = (float)sin((double)yaw); }
    for (i = 0; i < 8; i++) {
        float lx = (i & 1) ? hx : -hx;
        float ly = (i & 2) ? hy : -hy;
        float lz = (i & 4) ? hz : -hz;
        c[i][0] = lx * cy + lz * sy + x;
        c[i][1] = ly + y;
        c[i][2] = -lx * sy + lz * cy + z;
    }
    if (yaw == 0.0f) {
        if (fz_soup_cull(x - hx, y - hy, z - hz, x + hx, y + hy, z + hz)) return;
    }
    /* faces as quads over the corner index bits: bit0 x, bit1 y, bit2 z */
    {
        int quad[6][4] = {
            {0, 1, 3, 2},   /* -z */
            {4, 6, 7, 5},   /* +z */
            {0, 4, 5, 1},   /* -x */
            {2, 3, 7, 6},   /* +x */
            {0, 2, 6, 4},   /* -y */
            {1, 5, 7, 3}    /* +y */
        };
        for (k = 0; k < 6; k++) {
            int q0 = quad[k][0], q1 = quad[k][1], q2 = quad[k][2], q3 = quad[k][3];
            fz_soup_tri(c[q0][0], c[q0][1], c[q0][2], c[q1][0], c[q1][1], c[q1][2],
                        c[q2][0], c[q2][1], c[q2][2], r, g, b);
            fz_soup_tri(c[q0][0], c[q0][1], c[q0][2], c[q2][0], c[q2][1], c[q2][2],
                        c[q3][0], c[q3][1], c[q3][2], r, g, b);
        }
    }
}

static void fz_gpu_soup_box(float x, float y, float z, float w, float h, float d,
                            float r, float g, float b) {
    fz_gpu_soup_box_yaw(x, y, z, w, h, d, 0.0f, r, g, b);
}

static void fz_gpu_soup_box_old(float x, float y, float z, float w, float h, float d,
                            float r, float g, float b) {
    float x0 = x - w * 0.5f, x1 = x + w * 0.5f;
    float y0 = y - h * 0.5f, y1 = y + h * 0.5f;
    float z0 = z - d * 0.5f, z1 = z + d * 0.5f;
    if (fz_soup_cull(x0, y0, z0, x1, y1, z1)) return;
    fz_soup_tri(x0, y0, z0, x1, y0, z0, x1, y1, z0, r, g, b);
    fz_soup_tri(x0, y0, z0, x1, y1, z0, x0, y1, z0, r, g, b);
    fz_soup_tri(x0, y0, z1, x1, y1, z1, x1, y0, z1, r, g, b);
    fz_soup_tri(x0, y0, z1, x0, y1, z1, x1, y1, z1, r, g, b);
    fz_soup_tri(x0, y0, z0, x0, y1, z0, x0, y1, z1, r, g, b);
    fz_soup_tri(x0, y0, z0, x0, y1, z1, x0, y0, z1, r, g, b);
    fz_soup_tri(x1, y0, z0, x1, y1, z1, x1, y1, z0, r, g, b);
    fz_soup_tri(x1, y0, z0, x1, y0, z1, x1, y1, z1, r, g, b);
    fz_soup_tri(x0, y0, z0, x0, y0, z1, x1, y0, z1, r, g, b);
    fz_soup_tri(x0, y0, z0, x1, y0, z1, x1, y0, z0, r, g, b);
    fz_soup_tri(x0, y1, z0, x1, y1, z1, x0, y1, z1, r, g, b);
    fz_soup_tri(x0, y1, z0, x1, y1, z0, x1, y1, z1, r, g, b);
}

/* gpu_soup_mesh(verts, tris, colors, x, y, z, yaw, scale, r, g, b) */
/* ---- world-space mesh cache -------------------------------------------
   A static building mesh is the same 12 floats per triangle every frame.
   Transforming it again is pure waste, so the result of each (mesh,
   transform, tint) is kept and memcpy'd on a hit.  A moving prop misses,
   rebuilds its own entry and is correct; nothing about culling changes
   because the AABB is cached alongside the triangles. */
#define FZ_MC_N 1024
typedef struct {
    const void *verts, *tris, *colors;
    float ox, oy, oz, rx, ry, rz, scale, tr, tg, tb;
    float x0, y0, z0, x1, y1, z1;
    int nt;
    unsigned long long sig;
    float *buf;
    int cap;
    long long last;
} FzMeshCache;
static FzMeshCache fz_mc[FZ_MC_N];
static long long fz_mc_clock = 0;
static int fz_mc_used = 0;

static unsigned long long fz_mc_sig(FzFloatArr *verts, FzIntArr *tris, FzIntArr *colors) {
    unsigned long long h = 1469598103934665603ULL;
    int i, n = verts->len;
    h = (h ^ (unsigned long long)(unsigned)verts->len) * 1099511628211ULL;
    h = (h ^ (unsigned long long)(unsigned)tris->len) * 1099511628211ULL;
    h = (h ^ (unsigned long long)(unsigned)(colors ? colors->len : 0)) * 1099511628211ULL;
    for (i = 0; i < 8 && i < n; i++) {
        unsigned int b = 0; float f = (float)verts->d[i];
        memcpy(&b, &f, sizeof f);
        h = (h ^ (unsigned long long)b) * 1099511628211ULL;
    }
    for (i = n - 8; i < n; i++) {
        if (i < 0) continue;
        unsigned int b = 0; float f = (float)verts->d[i];
        memcpy(&b, &f, sizeof f);
        h = (h ^ (unsigned long long)b) * 1099511628211ULL;
    }
    return h;
}

static void fz_gpu_soup_mesh_ex(FzFloatArr *verts, FzIntArr *tris, FzIntArr *colors,
                                float ox, float oy, float oz,
                                float rx, float ry, float rz, float scale,
                                float tr, float tg, float tb) {
    int nt, nv, i, slot = -1, worst = 0;
    float cy, sy, cx, sx, cz, sz;
    float m00, m01, m02, m10, m11, m12, m20, m21, m22;
    float x0, y0, z0, x1, y1, z1;
    unsigned long long sig;
    FzMeshCache *e;
    if (!verts || !tris) return;
    nt = tris->len / 3;
    nv = verts->len / 3;
    if (nt <= 0 || nv <= 0) return;
    fz_mc_clock++;
    sig = fz_mc_sig(verts, tris, colors);

    for (i = 0; i < fz_mc_used; i++) {
        e = &fz_mc[i];
        if (e->verts == (const void *)verts && e->tris == (const void *)tris &&
            e->colors == (const void *)colors && e->sig == sig &&
            e->ox == ox && e->oy == oy && e->oz == oz &&
            e->rx == rx && e->ry == ry && e->rz == rz && e->scale == scale &&
            e->tr == tr && e->tg == tg && e->tb == tb && e->buf) {
            slot = i;
            break;
        }
    }
    if (slot >= 0) {
        e = &fz_mc[slot];
        e->last = fz_mc_clock;
        fz_mc_hits++;
        if (fz_soup_cull(e->x0, e->y0, e->z0, e->x1, e->y1, e->z1)) return;
        fz_soup_need(*fz_soup_ntgt + e->nt);
        memcpy(*fz_soup_tgt + (size_t)*fz_soup_ntgt * 12, e->buf,
               sizeof(float) * 12 * (size_t)e->nt);
        *fz_soup_ntgt += e->nt;
        return;
    }

    cy = (float)cos((double)ry); sy = (float)sin((double)ry);
    cx = (float)cos((double)rx); sx = (float)sin((double)rx);
    cz = (float)cos((double)rz); sz = (float)sin((double)rz);
    /* Rz * Ry * Rx - the same order Entity3D.model_matrix() builds, so a mesh
       drawn here lands exactly where the CPU path would put it. */
    m00 = cz * cy; m01 = cz * sy * sx - sz * cx; m02 = cz * sy * cx + sz * sx;
    m10 = sz * cy; m11 = sz * sy * sx + cz * cx; m12 = sz * sy * cx - cz * sx;
    m20 = -sy;     m21 = cy * sx;                m22 = cy * cx;
    x0 = y0 = z0 = 1e30f; x1 = y1 = z1 = -1e30f;
    for (i = 0; i < nv; i++) {
        float vx = (float)verts->d[i * 3] * scale;
        float vy = (float)verts->d[i * 3 + 1] * scale;
        float vz = (float)verts->d[i * 3 + 2] * scale;
        float wx = m00 * vx + m01 * vy + m02 * vz + ox;
        float wy = m10 * vx + m11 * vy + m12 * vz + oy;
        float wz = m20 * vx + m21 * vy + m22 * vz + oz;
        if (wx < x0) x0 = wx; if (wx > x1) x1 = wx;
        if (wy < y0) y0 = wy; if (wy > y1) y1 = wy;
        if (wz < z0) z0 = wz; if (wz > z1) z1 = wz;
    }
    if (fz_soup_cull(x0, y0, z0, x1, y1, z1)) return;

    fz_mc_miss++;
    if (getenv("FZ_MC_DBG") && fz_mc_miss < 12)
        fprintf(stderr, "MC miss %p %p %p nt=%d o=(%g,%g,%g) yaw=%g sc=%g tint=(%g,%g,%g)\n",
                (const void *)verts, (const void *)tris, (const void *)colors, nt,
                ox, oy, oz, ry, scale, tr, tg, tb);
    /* pick a cache slot: free one, or the least recently used */
    if (fz_mc_used < FZ_MC_N) slot = fz_mc_used++;
    else {
        slot = 0;
        for (i = 1; i < FZ_MC_N; i++)
            if (fz_mc[i].last < fz_mc[slot].last) slot = i;
    }
    e = &fz_mc[slot];
    if (e->cap < nt) {
        int cap = e->cap ? e->cap : 256;
        while (cap < nt) cap += cap / 2 + 128;
        e->buf = (float *)fz_gt_realloc(e->buf, sizeof(float) * 12 * (size_t)cap,
                                        "mesh cache");
        e->cap = cap;
    }

    fz_soup_need(*fz_soup_ntgt + nt);
    {
        int before = *fz_soup_ntgt;
        float *dst = *fz_soup_tgt + (size_t)before * 12;
        for (i = 0; i < nt; i++) {
            int a = tris->d[i * 3], b = tris->d[i * 3 + 1], c = tris->d[i * 3 + 2];
            float *t = dst + (size_t)i * 12;
            float cr = tr, cg = tg, cb = tb;
            if (a < 0 || b < 0 || c < 0 || a >= nv || b >= nv || c >= nv) {
                t[0] = t[1] = t[2] = 0.0f;
                t[3] = t[4] = t[5] = 0.0f;
                t[6] = t[7] = t[8] = 0.0f;
                t[9] = t[10] = t[11] = 0.0f;
                continue;
            }
            if (colors && colors->len >= (i + 1) * 3) {
                cr = tr * (float)colors->d[i * 3] / 255.0f;
                cg = tg * (float)colors->d[i * 3 + 1] / 255.0f;
                cb = tb * (float)colors->d[i * 3 + 2] / 255.0f;
            }
            {
                int q;
                for (q = 0; q < 3; q++) {
                    int vi = q == 0 ? a : (q == 1 ? b : c);
                    float vx = (float)verts->d[vi * 3] * scale;
                    float vy = (float)verts->d[vi * 3 + 1] * scale;
                    float vz = (float)verts->d[vi * 3 + 2] * scale;
                    t[q * 3]     = m00 * vx + m01 * vy + m02 * vz + ox;
                    t[q * 3 + 1] = m10 * vx + m11 * vy + m12 * vz + oy;
                    t[q * 3 + 2] = m20 * vx + m21 * vy + m22 * vz + oz;
                }
            }
            t[9] = cr; t[10] = cg; t[11] = cb;
        }
        *fz_soup_ntgt = before + nt;
        memcpy(e->buf, dst, sizeof(float) * 12 * (size_t)nt);
    }
    e->verts = verts; e->tris = tris; e->colors = colors;
    e->ox = ox; e->oy = oy; e->oz = oz;
    e->rx = rx; e->ry = ry; e->rz = rz; e->scale = scale;
    e->tr = tr; e->tg = tg; e->tb = tb;
    e->x0 = x0; e->y0 = y0; e->z0 = z0; e->x1 = x1; e->y1 = y1; e->z1 = z1;
    e->nt = nt; e->sig = sig; e->last = fz_mc_clock;
}

static void fz_gpu_soup_mesh(FzFloatArr *verts, FzIntArr *tris, FzIntArr *colors,
                             float ox, float oy, float oz,
                             float yaw, float scale,
                             float tr, float tg, float tb) {
    fz_gpu_soup_mesh_ex(verts, tris, colors, ox, oy, oz,
                        0.0f, yaw, 0.0f, scale, tr, tg, tb);
}

static int fz_gpu_soup_count(void) { return fz_soup_n; }

/* ---- project + bin ------------------------------------------------------ */

static void fz_gt_light_matrix(const float *cam, const float *soup,
                               int ntris, float *lm);

/* Same light basis, but the u/v window is fitted to what the CAMERA can see
   (the render soup) and the depth window to everything that can cast or
   receive.  Fitting u/v to the whole caster set spans the entire world, so a
   2048 map covers 100+ units and every shadow edge lands on a 5cm texel -
   that is the stair-stepping.  An orthographic light projects a caster onto
   the same u,v its shadow falls on, so a caster outside the visible window
   cannot shade anything visible: dropping it from the window costs nothing. */
static void fz_gt_light_matrix_vis(const float *cam,
                                   const float *vis, int nvis,
                                   const float *cast, int ncast, float *lm) {
    float lx = cam[14], ly = cam[15], lz = cam[16];
    float nl, flx, fly, flz, rlx, rly, rlz, ulx, uly, ulz;
    float umin = 1e30f, umax = -1e30f, vmin = 1e30f, vmax = -1e30f;
    float dmin = 1e30f, dmax = -1e30f;
    int i, q;
    if (nvis <= 0 && ncast <= 0) {
        fz_gt_light_matrix(cam, vis, 0, lm);
        return;
    }
    nl = sqrtf(lx * lx + ly * ly + lz * lz);
    if (nl < 1e-6f) { lx = 0.0f; ly = 1.0f; lz = 0.0f; nl = 1.0f; }
    lx /= nl; ly /= nl; lz /= nl;
    flx = -lx; fly = -ly; flz = -lz;
    rlx = flz; rly = 0.0f; rlz = -flx;
    nl = sqrtf(rlx * rlx + rly * rly + rlz * rlz);
    if (nl < 1e-6f) { rlx = 1.0f; rly = 0.0f; rlz = 0.0f; nl = 1.0f; }
    rlx /= nl; rly /= nl; rlz /= nl;
    ulx = fly * rlz - flz * rly;
    uly = flz * rlx - flx * rlz;
    ulz = flx * rly - fly * rlx;
    /* u/v from the casters when there are any.  The casters are the unculled
       set, so the window holds still while the camera turns; fitting it to the
       visible soup rescaled the map every frame, and every shadow edge slid by
       a fraction of a texel - that is the shimmer. */
    for (i = 0; i < (ncast > 0 ? ncast : nvis); i++) {
        const float *t = (ncast > 0 ? cast : vis) + (size_t)i * 12;
        for (q = 0; q < 3; q++) {
            float wx = t[q * 3], wy = t[q * 3 + 1], wz = t[q * 3 + 2];
            float u = wx * rlx + wy * rly + wz * rlz;
            float v = wx * ulx + wy * uly + wz * ulz;
            float d = wx * flx + wy * fly + wz * flz;
            if (u < umin) umin = u; if (u > umax) umax = u;
            if (v < vmin) vmin = v; if (v > vmax) vmax = v;
            if (d < dmin) dmin = d; if (d > dmax) dmax = d;
        }
    }
    /* depth also has to cover every caster, including the ones outside the
       window (their depth is written into texels that are inside it) */
    for (i = 0; i < ncast; i++) {
        const float *t = cast + (size_t)i * 12;
        for (q = 0; q < 3; q++) {
            float wx = t[q * 3], wy = t[q * 3 + 1], wz = t[q * 3 + 2];
            float d = wx * flx + wy * fly + wz * flz;
            if (d < dmin) dmin = d; if (d > dmax) dmax = d;
        }
    }
    if (nvis <= 0) {   /* no visible soup: fall back to the casters for u/v */
        for (i = 0; i < ncast; i++) {
            const float *t = cast + (size_t)i * 12;
            for (q = 0; q < 3; q++) {
                float wx = t[q * 3], wy = t[q * 3 + 1], wz = t[q * 3 + 2];
                float u = wx * rlx + wy * rly + wz * rlz;
                float v = wx * ulx + wy * uly + wz * ulz;
                if (u < umin) umin = u; if (u > umax) umax = u;
                if (v < vmin) vmin = v; if (v > vmax) vmax = v;
            }
        }
    }
    if (umax - umin < 1e-4f) { umin -= 0.5f; umax += 0.5f; }
    if (vmax - vmin < 1e-4f) { vmin -= 0.5f; vmax += 0.5f; }
    if (dmax - dmin < 1e-4f) { dmin -= 0.5f; dmax += 0.5f; }
    /* one texel of slack all round so a caster sitting exactly on the window
       edge still lands inside the map */
    {
        float mu = (umax - umin) * 0.02f, mv = (vmax - vmin) * 0.02f;
        float md = (dmax - dmin) * 0.02f;
        umin -= mu; umax += mu; vmin -= mv; vmax += mv;
        dmin -= md; dmax += md;
    }
    {
        float su = 1.0f / (umax - umin), sv = 1.0f / (vmax - vmin);
        float sd = 1.0f / (dmax - dmin);
        lm[0] = rlx * su; lm[1] = rly * su; lm[2] = rlz * su; lm[3] = -umin * su;
        lm[4] = ulx * sv; lm[5] = uly * sv; lm[6] = ulz * sv; lm[7] = -vmin * sv;
        lm[8] = flx * sd; lm[9] = fly * sd; lm[10] = flz * sd; lm[11] = -dmin * sd;
    }
}

/* ---- projection + tiling job, shared by the band workers --------------- */
typedef struct {
    FzBin *b;
    const float *soup;
    int ntris, w, h, tw, th_, ortho, res, gt, gr, tile;
    const float *lm;
    float cx, cy, cz, rx, ry, rz, ux, uy, uz, fx_, fy_, fz_;
    float lx, ly, lz, amb, kx, ky, hw, hh;
    int nstri;                     /* atomic in the parallel build */
    int bands, nt;
    int *bcnt;                     /* bands * nt tile counts */
    int *bcur;                     /* bands * nt fill cursors */
} FzProjJob;

static FzProjJob fz_prj;
static int fz_prj_alloc = 0;

/* Project one world-space triangle into 0, 1 or 2 screen-space strips.
   `out` must hold 2.  Returns how many were written. */
static int fz_gt_project_tri(FzStri *out, const float *t, const FzProjJob *j) {
    float ex[3] = {t[0], t[3], t[6]};
    float ey[3] = {t[1], t[4], t[7]};
    float ez[3] = {t[2], t[5], t[8]};
    float cxx[4], cyy[4], czz[4];
    float nx, ny, nz, nl, nd, sh;
    int k, nv = 0, n = 0;

    if (j->ortho) {
        float px[3], py[3], pd[3];
        for (k = 0; k < 3; k++) {
            px[k] = (j->lm[0] * ex[k] + j->lm[1] * ey[k] + j->lm[2] * ez[k] + j->lm[3]) * (float)j->tw;
            py[k] = (j->lm[4] * ex[k] + j->lm[5] * ey[k] + j->lm[6] * ez[k] + j->lm[7]) * (float)j->th_;
            pd[k] = j->lm[8] * ex[k] + j->lm[9] * ey[k] + j->lm[10] * ez[k] + j->lm[11];
        }
        if (!fz_gt_fill_stri(out, px, py, pd, 1.0f, 1.0f, 1.0f)) return 0;
        if (out->maxx < 0.0f || out->maxy < 0.0f ||
            out->minx > (float)j->tw || out->miny > (float)j->th_) return 0;
        return 1;
    }

    {
        float vx[3], vy[3], vz[3];
        for (k = 0; k < 3; k++) {
            float dx = ex[k] - j->cx, dy = ey[k] - j->cy, dz = ez[k] - j->cz;
            vx[k] = dx * j->rx + dy * j->ry + dz * j->rz;
            vy[k] = dx * j->ux + dy * j->uy + dz * j->uz;
            vz[k] = dx * j->fx_ + dy * j->fy_ + dz * j->fz_;
        }
        for (k = 0; k < 3; k++) {
            int k2 = (k + 1) % 3;
            int in0 = vz[k] >= 0.05f, in1 = vz[k2] >= 0.05f;
            if (in0) { cxx[nv] = vx[k]; cyy[nv] = vy[k]; czz[nv] = vz[k]; nv++; }
            if (in0 != in1) {
                float tt = (0.05f - vz[k]) / (vz[k2] - vz[k]);
                cxx[nv] = vx[k] + (vx[k2] - vx[k]) * tt;
                cyy[nv] = vy[k] + (vy[k2] - vy[k]) * tt;
                czz[nv] = 0.05f;
                nv++;
            }
        }
    }
    if (nv < 3) return 0;

    nx = (ex[1] - ex[0]) * (ez[2] - ez[0]) - (ez[1] - ez[0]) * (ey[2] - ey[0]);
    ny = (ez[1] - ez[0]) * (ex[2] - ex[0]) - (ex[1] - ex[0]) * (ez[2] - ez[0]);
    nz = (ex[1] - ex[0]) * (ey[2] - ey[0]) - (ey[1] - ey[0]) * (ex[2] - ex[0]);
    nl = sqrtf(nx * nx + ny * ny + nz * nz);
    if (nl > 1e-12f) { nl = 1.0f / nl; nx *= nl; ny *= nl; nz *= nl; }
    nd = nx * j->lx + ny * j->ly + nz * j->lz;
    if (nd < 0.0f) nd = -nd;
    sh = j->amb + nd * (1.0f - j->amb);

    for (k = 1; k + 1 < nv && n < 2; k++) {
        float px[3], py[3], iw[3];
        int q[3], m;
        q[0] = 0; q[1] = k; q[2] = k + 1;
        /* one divide per vertex: iw = 1/z, and x/y are a single multiply
           by the precomputed viewport scale (the old form divided by
           z*th*aspect and z*th separately, i.e. three divides each) */
        for (m = 0; m < 3; m++) {
            int vi = q[m];
            iw[m] = 1.0f / czz[vi];
            px[m] = cxx[vi] * iw[m] * j->kx + j->hw;
            py[m] = j->hh - cyy[vi] * iw[m] * j->ky;
        }
        if (!fz_gt_fill_stri(&out[n], px, py, iw,
                             t[9] * sh, t[10] * sh, t[11] * sh)) continue;
        if (out[n].maxx < 0.0f || out[n].maxy < 0.0f ||
            out[n].minx > (float)j->w || out[n].miny > (float)j->h) continue;
        n++;
    }
    return n;
}

/* Per-band strip output, merged in band order afterwards.  The strip order
   must stay the triangle order: the tile lists then walk the strip array
   coherently and the GPU's caches are happy.  A chunk-interleaved order (one
   atomic grab per chunk, no merge) was tried and cost ~4x in the kernel. */
typedef struct { FzStri *v; int n, cap; } FzBandOut;
static FzBandOut fz_prj_out[FZ_BAND_MAX];
static int fz_prj_off[FZ_BAND_MAX + 1];

static void fz_gt_proj_band(int band, int bands) {
    int i, k;
    int i0 = (int)((long long)fz_prj.ntris * band / bands);
    int i1 = (int)((long long)fz_prj.ntris * (band + 1) / bands);
    FzBandOut *o = &fz_prj_out[band];
    FzStri tmp[2];
    o->n = 0;
    for (i = i0; i < i1; i++) {
        k = fz_gt_project_tri(tmp, fz_prj.soup + (size_t)i * 12, &fz_prj);
        if (k > 0) {
            if (o->n + k > o->cap) {
                int cap = o->cap ? o->cap : 1024;
                while (cap < o->n + k) cap += cap / 2 + 512;
                o->v = (FzStri *)fz_gt_realloc(o->v, sizeof(FzStri) * (size_t)cap,
                                               "strip list");
                o->cap = cap;
            }
            memcpy(&o->v[o->n], tmp, sizeof(FzStri) * (size_t)k);
            o->n += k;
        }
    }
}

/* band worker: copy band `band`'s strips into its slot of the shared array */
static void fz_gt_proj_merge_band(int band, int bands) {
    (void)bands;
    if (fz_prj_out[band].n)
        memcpy(&fz_prj.b->stri[fz_prj_off[band]], fz_prj_out[band].v,
               sizeof(FzStri) * (size_t)fz_prj_out[band].n);
}

/* band worker: count this band's tile hits */
static void fz_gt_bin_count_band(int band, int bands) {
    int i, x, y;
    int i0 = (int)((long long)fz_prj.nstri * band / bands);
    int i1 = (int)((long long)fz_prj.nstri * (band + 1) / bands);
    int *cnt = fz_prj.bcnt + (size_t)band * (size_t)fz_prj.nt;
    for (i = i0; i < i1; i++) {
        FzStri *s = &fz_prj.b->stri[i];
        int tx0 = (int)s->minx / fz_prj.tile, tx1 = (int)s->maxx / fz_prj.tile;
        int ty0 = (int)s->miny / fz_prj.tile, ty1 = (int)s->maxy / fz_prj.tile;
        if (tx0 < 0) tx0 = 0;
        if (ty0 < 0) ty0 = 0;
        if (tx1 >= fz_prj.gt) tx1 = fz_prj.gt - 1;
        if (ty1 >= fz_prj.gr) ty1 = fz_prj.gr - 1;
        for (y = ty0; y <= ty1; y++)
            for (x = tx0; x <= tx1; x++) cnt[y * fz_prj.gt + x]++;
    }
}

/* band worker: fill this band's share of each tile list */
static void fz_gt_bin_fill_band(int band, int bands) {
    int i, x, y;
    int i0 = (int)((long long)fz_prj.nstri * band / bands);
    int i1 = (int)((long long)fz_prj.nstri * (band + 1) / bands);
    int *cur = fz_prj.bcur + (size_t)band * (size_t)fz_prj.nt;
    for (i = i0; i < i1; i++) {
        FzStri *s = &fz_prj.b->stri[i];
        int tx0 = (int)s->minx / fz_prj.tile, tx1 = (int)s->maxx / fz_prj.tile;
        int ty0 = (int)s->miny / fz_prj.tile, ty1 = (int)s->maxy / fz_prj.tile;
        if (tx0 < 0) tx0 = 0;
        if (ty0 < 0) ty0 = 0;
        if (tx1 >= fz_prj.gt) tx1 = fz_prj.gt - 1;
        if (ty1 >= fz_prj.gr) ty1 = fz_prj.gr - 1;
        for (y = ty0; y <= ty1; y++)
            for (x = tx0; x <= tx1; x++) {
                int ti = y * fz_prj.gt + x;
                fz_prj.b->lst[cur[ti]++] = i;
            }
    }
}

/* ---- tear watch ------------------------------------------------------
   Per-tile bin counts, every frame, into a 4096-deep ring.  The signature
   of a binning miss is a tile that had strips last frame and none this
   frame while the camera barely moved.  On a hit the whole repro bundle
   (soup, camera, strips, bin lists) is written to /dev/shm and the game
   freezes on that frame. */
#include <sys/stat.h>
#define FZ_TW_RING 4096
typedef struct {
    int frame, nstri, nn, lost, gained, hit;
    float yaw, pitch, x, z;
} FzTwRec;

static FzTwRec fz_tw_ring[FZ_TW_RING];
static int fz_tw_wr = 0, fz_tw_frame = 0, fz_tw_hit = 0, fz_tw_events = 0;
static int fz_tw_on = -1;   /* -1 = not probed yet, 0 = off, 1 = FZ_TEARWATCH set */
static int fz_tw_lost = 0, fz_tw_gained = 0, fz_tw_nstri = 0, fz_tw_nn = 0;
static int fz_tw_ready = 0, fz_tw_ticked = 0, fz_tw_cap = 0;
static int *fz_tw_prev = NULL, *fz_tw_now = NULL;
static int *fz_tw_expect = NULL;
static int fz_tw_bad = 0;
static float fz_tw_yaw = 0.0f, fz_tw_pitch = 0.0f, fz_tw_px = 0.0f, fz_tw_pz = 0.0f;
static float fz_tw_pyaw = 0.0f, fz_tw_ppitch = 0.0f, fz_tw_ppx = 0.0f, fz_tw_ppz = 0.0f;

static void fz_tear_tick(double yaw, double pitch, double x, double z) {
    if (fz_tw_ticked) {
        fz_tw_pyaw = fz_tw_yaw; fz_tw_ppitch = fz_tw_pitch;
        fz_tw_ppx = fz_tw_px; fz_tw_ppz = fz_tw_pz;
    }
    fz_tw_yaw = (float)yaw; fz_tw_pitch = (float)pitch;
    fz_tw_px = (float)x; fz_tw_pz = (float)z;
    fz_tw_ticked = 1;
}
static int  fz_tear_hit(void)    { return fz_tw_hit; }
static int  fz_tear_lost(void)   { return fz_tw_lost; }
static int  fz_tear_events(void) { return fz_tw_events; }
static void fz_tear_reset(void)  { fz_tw_hit = 0; }
static int fz_tw_armed = 1;
static void fz_tw_img_reset(void);
/* user says: that frame was NOT a tear. drop the freeze, disarm until the
   camera actually moves again (otherwise a still camera re-fires instantly),
   and file the bundle under reject_N so it is not mistaken for a catch. */
static void fz_tear_skip(void) {
    char a[256], b[256];
    fz_tw_hit = 0;
    fz_tw_armed = 0;
    fz_tw_img_reset();
    snprintf(a, sizeof a, "/dev/shm/fzring/event_%d", fz_tw_events);
    snprintf(b, sizeof b, "/dev/shm/fzring/reject_%d", fz_tw_events);
    rename(a, b);
}

/* ---- show the captured frame as a still ------------------------------- */
static unsigned char *fz_tw_img = NULL;
static int fz_tw_img_w = 0, fz_tw_img_h = 0;

static void fz_tw_img_reset(void) {
    free(fz_tw_img); fz_tw_img = NULL; fz_tw_img_w = fz_tw_img_h = 0;
}

/* read /dev/shm/fzring/event_<n>/frame.bmp into ARGB8888, top-down */
static int fz_tw_img_load(void) {
    char p[300]; FILE *f; unsigned char *d; long n; int w, h, off, y, stride;
    fz_tw_img_reset();
    snprintf(p, sizeof p, "/dev/shm/fzring/event_%d/frame.bmp", fz_tw_events);
    f = fopen(p, "rb"); if (!f) return 0;
    fseek(f, 0, SEEK_END); n = ftell(f); rewind(f);
    if (n < 138) { fclose(f); return 0; }
    d = (unsigned char *)malloc((size_t)n);
    if (!d || fread(d, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(d); return 0; }
    fclose(f);
    memcpy(&off, d + 10, 4); memcpy(&w, d + 18, 4); memcpy(&h, d + 22, 4);
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192 ||
        (long)off + (long)w * (long)h * 4 > n) { free(d); return 0; }
    stride = w * 4;
    fz_tw_img = (unsigned char *)malloc((size_t)stride * (size_t)h);
    if (!fz_tw_img) { free(d); return 0; }
    for (y = 0; y < h; y++)
        memcpy(fz_tw_img + (size_t)y * stride, d + off + (size_t)(h - 1 - y) * stride, (size_t)stride);
    free(d);
    { size_t k; for (k = 3; k < (size_t)stride * (size_t)h; k += 4) fz_tw_img[k] = 255; }
    fz_tw_img_w = w; fz_tw_img_h = h;
    return 1;
}

/* blit it over the whole window, scaled */
static void fz_tw_img_show(void) {
#ifdef FZ_GFX
    FzIntArr a;
    if (!fz_tw_img && !fz_tw_img_load()) return;
    a.rc = 0; a.d = (int *)fz_tw_img; a.len = fz_tw_img_w * fz_tw_img_h; a.cap = a.len;
    fz_gfx_blit(&a, fz_tw_img_w, fz_tw_img_h);
#endif
}

static void fz_tw_blob(const char *dir, const char *name, const void *p, size_t n) {
    char path[512]; FILE *f;
    snprintf(path, sizeof path, "%s/%s", dir, name);
    f = fopen(path, "wb");
    if (!f) return;
    if (n) fwrite(p, 1, n, f);
    fclose(f);
}

static void fz_tw_dump(const FzBin *b, const float *soup, int ntris,
                       const float *cam, int w, int h, int gt, int gr, int nt)
{
    char dir[256], path[512]; FILE *f; int i, nn;
    snprintf(dir, sizeof dir, "/dev/shm/fzring/event_%d", fz_tw_events);
    mkdir("/dev/shm/fzring", 0755);
    mkdir(dir, 0755);
    fz_tw_blob(dir, "soup.bin", soup, sizeof(float) * 9 * (size_t)ntris);
    fz_tw_blob(dir, "cam.bin", cam, sizeof(float) * 32);
    fz_tw_blob(dir, "stri.bin", b->stri, sizeof(FzStri) * (size_t)(b->stri_n > 0 ? b->stri_n : 0));
    fz_tw_blob(dir, "off.bin", b->off, sizeof(int) * (size_t)(nt + 1));
    nn = b->off ? b->off[nt] : 0;
    if (nn > 0) fz_tw_blob(dir, "lst.bin", b->lst, sizeof(int) * (size_t)nn);
    fz_tw_blob(dir, "cnt_now.bin", fz_tw_now, sizeof(int) * (size_t)nt);
    fz_tw_blob(dir, "cnt_prev.bin", fz_tw_prev, sizeof(int) * (size_t)nt);
    snprintf(path, sizeof path, "%s/ring.txt", dir);
    f = fopen(path, "w");
    if (f) {
        for (i = 0; i < FZ_TW_RING; i++) {
            FzTwRec *r = &fz_tw_ring[(fz_tw_wr + i) % FZ_TW_RING];
            if (!r->frame) continue;
            fprintf(f, "%d nstri=%d nn=%d lost=%d gained=%d hit=%d yaw=%.5f pitch=%.5f x=%.3f z=%.3f\n",
                    r->frame, r->nstri, r->nn, r->lost, r->gained, r->hit,
                    r->yaw, r->pitch, r->x, r->z);
        }
        fclose(f);
    }
    snprintf(path, sizeof path, "%s/meta.txt", dir);
    f = fopen(path, "w");
    if (f) {
        fprintf(f, "frame=%d w=%d h=%d gt=%d gr=%d nt=%d ntris=%d nstri=%d nn=%d lost=%d gained=%d\n",
                fz_tw_frame, w, h, gt, gr, nt, ntris, b->stri_n, nn, fz_tw_lost, fz_tw_gained);
        fclose(f);
    }
    fprintf(stderr, "TEARWATCH hit event=%d frame=%d lost=%d gained=%d bad=%d nstri=%d yaw=%.5f\n",
            fz_tw_events, fz_tw_frame, fz_tw_lost, fz_tw_gained, fz_tw_bad, b->stri_n, fz_tw_yaw);
}

/* Hard invariant: recompute every tile's expected strip count straight from
   the strip bounds and compare it with what the bin actually produced.  This
   is camera-independent - it fires on a binning bug even while you are
   turning, which the old "camera barely moved" gate could never do. */
static int fz_tw_verify(const FzBin *b, int gt, int gr, int nt, int tile)
{
    int i, x, y, bad = 0;
    if (!fz_tw_expect || !b->off || !b->stri) return 0;
    memset(fz_tw_expect, 0, sizeof(int) * (size_t)nt);
    for (i = 0; i < b->stri_n; i++) {
        const FzStri *s = &b->stri[i];
        int tx0 = (int)s->minx / tile, tx1 = (int)s->maxx / tile;
        int ty0 = (int)s->miny / tile, ty1 = (int)s->maxy / tile;
        if (tx0 < 0) tx0 = 0;
        if (ty0 < 0) ty0 = 0;
        if (tx1 >= gt) tx1 = gt - 1;
        if (ty1 >= gr) ty1 = gr - 1;
        if (tx1 < tx0 || ty1 < ty0) continue;
        for (y = ty0; y <= ty1; y++)
            for (x = tx0; x <= tx1; x++) fz_tw_expect[y * gt + x]++;
    }
    for (i = 0; i < nt; i++)
        if (b->off[i + 1] - b->off[i] != fz_tw_expect[i]) bad++;
    /* and check the lists themselves: every entry in tile i must be a strip
       whose bounds actually cover tile i */
    if (b->lst && bad == 0) {
        for (i = 0; i < nt && bad < 64; i++) {
            int a = b->off[i], e = b->off[i + 1];
            int tx = i % gt, ty = i / gt;
            for (x = a; x < e; x++) {
                int si = b->lst[x];
                const FzStri *s;
                if (si < 0 || si >= b->stri_n) { bad++; break; }
                s = &b->stri[si];
                if (tx * tile > (int)s->maxx || (tx + 1) * tile - 1 < (int)s->minx ||
                    ty * tile > (int)s->maxy || (ty + 1) * tile - 1 < (int)s->miny) {
                    bad++; break;
                }
            }
        }
    }
    return bad;
}

static void fz_tw_sample(const FzBin *b, const float *soup, int ntris,
                        const float *cam, int w, int h, int gt, int gr)
{
    int nt = gt * gr, i, lost = 0, gained = 0, nn = 0;
    double dyaw, dpitch, dpos;
    /* OFF by default. The tearwatch detector is a debugging harness: it
       snapshots the bin every frame, and its heuristics (lost/gained tile
       deltas) fire on ordinary fast camera motion. The binning bug it was
       built to catch is fixed, so the detector now costs frames and freezes
       on false positives. Set FZ_TEARWATCH=1 to bring it back. */
    if (fz_tw_on < 0) fz_tw_on = getenv("FZ_TEARWATCH") ? 1 : 0;
    if (!fz_tw_on) return;
    fz_tw_frame++;
    if (nt <= 0) return;
    if (nt > fz_tw_cap) {
        int *pv = (int *)realloc(fz_tw_prev, sizeof(int) * (size_t)nt);
        int *nw = (int *)realloc(fz_tw_now, sizeof(int) * (size_t)nt);
        if (!pv || !nw) { fz_tw_cap = 0; fz_tw_ready = 0; return; }
        fz_tw_expect = (int *)realloc(fz_tw_expect, sizeof(int) * (size_t)nt);
        if (!fz_tw_expect) { fz_tw_cap = 0; fz_tw_ready = 0; return; }
        fz_tw_prev = pv; fz_tw_now = nw;
        memset(fz_tw_prev, 0, sizeof(int) * (size_t)nt);
        memset(fz_tw_now, 0, sizeof(int) * (size_t)nt);
        fz_tw_cap = nt; fz_tw_ready = 0;
    }
    nn = (b->stri_n > 0 && b->off) ? b->off[nt] : 0;
    for (i = 0; i < nt; i++) {
        int c = (b->stri_n > 0 && b->off) ? (b->off[i + 1] - b->off[i]) : 0;
        fz_tw_now[i] = c;
        if (fz_tw_ready) {
            if (fz_tw_prev[i] > 0 && c == 0) lost++;
            else if (fz_tw_prev[i] == 0 && c > 0) gained++;
        }
    }
    fz_tw_lost = lost; fz_tw_gained = gained;
    fz_tw_nstri = b->stri_n; fz_tw_nn = nn;
    dyaw = fabs((double)fz_tw_yaw - (double)fz_tw_pyaw);
    if (dyaw > 3.14159265) dyaw = 6.28318531 - dyaw;
    dpitch = fabs((double)fz_tw_pitch - (double)fz_tw_ppitch);
    dpos = sqrt(((double)fz_tw_px - fz_tw_ppx) * ((double)fz_tw_px - fz_tw_ppx) +
                ((double)fz_tw_pz - fz_tw_ppz) * ((double)fz_tw_pz - fz_tw_ppz));
    {   FzTwRec *r = &fz_tw_ring[fz_tw_wr % FZ_TW_RING];
        r->frame = fz_tw_frame; r->nstri = b->stri_n; r->nn = nn;
        r->lost = lost; r->gained = gained; r->hit = 0;
        r->yaw = fz_tw_yaw; r->pitch = fz_tw_pitch;
        r->x = fz_tw_px; r->z = fz_tw_pz;
        fz_tw_wr++; }
    {   int tile = (gt > 0) ? ((w + gt - 1) / gt) : 16;
        fz_tw_bad = fz_tw_verify(b, gt, gr, nt, tile); }
    if (!fz_tw_armed && (dyaw > 0.05 || dpitch > 0.05 || dpos > 0.5)) fz_tw_armed = 1;
    /* two ways in now:
       - fz_tw_bad > 0  : the bin contradicts its own strip list (a real bug,
                          no matter where the camera is pointing)
       - mass collapse  : the frame lost far more tiles than it gained, which
                          is a pan tearing geometry away, not a camera pan    */
    if (fz_tw_ready && fz_tw_armed && !fz_tw_hit && fz_tw_ticked &&
        (fz_tw_bad > 0 ||
         (lost >= 64 && gained * 4 < lost) ||
         (lost >= 6 && dyaw < 0.0122 && dpitch < 0.0122 && dpos < 0.35))) {
        fz_tw_events++;
        fz_tw_hit = 1;
        fz_tw_ring[(fz_tw_wr - 1) % FZ_TW_RING].hit = 1;
        fz_tw_dump(b, soup, ntris, cam, w, h, gt, gr, nt);
    }
    if (getenv("FZ_TEARWATCH") && (fz_tw_frame % 120) == 0)
        fprintf(stderr, "tw frame=%d nt=%d nstri=%d nn=%d lost=%d gained=%d dyaw=%.4f\n",
                fz_tw_frame, nt, b->stri_n, nn, lost, gained, dyaw);
    memcpy(fz_tw_prev, fz_tw_now, sizeof(int) * (size_t)nt);
    fz_tw_ready = 1;
}

static int fz_gt_project(FzBin *b, const float *soup, int ntris,
                         const float *cam, int w, int h,
                         const float *lm, int ortho, int res) {
    int tw = ortho ? res : w;
    int th_ = ortho ? res : h;
    int tile = ortho ? FZ_TILE_SH : FZ_TILE;
    int gt = (tw + tile - 1) / tile;
    int gr = (th_ + tile - 1) / tile;
    int nt = gt * gr;
    int i, acc, nstri = 0, bands;
    FzProjJob *j = &fz_prj;

    j->b = b; j->soup = soup; j->ntris = ntris; j->w = w; j->h = h;
    j->tw = tw; j->th_ = th_; j->ortho = ortho; j->res = res;
    j->gt = gt; j->gr = gr; j->lm = lm; j->nt = nt; j->nstri = 0; j->tile = tile;
    j->cx = cam[0]; j->cy = cam[1]; j->cz = cam[2];
    j->rx = cam[3]; j->ry = cam[4]; j->rz = cam[5];
    j->ux = cam[6]; j->uy = cam[7]; j->uz = cam[8];
    j->fx_ = cam[9]; j->fy_ = cam[10]; j->fz_ = cam[11];
    j->lx = cam[14]; j->ly = cam[15]; j->lz = cam[16];
    j->amb = cam[17];
    j->kx = 0.5f * (float)w / (cam[12] * cam[13]);
    j->ky = 0.5f * (float)h / cam[12];
    j->hw = 0.5f * (float)w; j->hh = 0.5f * (float)h;

    bands = fz_band_cpu();
    if (bands > FZ_BAND_MAX) bands = FZ_BAND_MAX;
    { const char *eb = getenv("FZ_BANDS"); if (eb) bands = atoi(eb); }
    if (ntris < 512) bands = 1;
    j->bands = bands;

    /* a clipped triangle can produce two strips */
    fz_gt_reserve(b, nt, ntris * 2 + 8, 1);

    if (bands > 1) {
        int bnd, total = 0;
        double _t0 = fz_us_now();
        fz_band_run(fz_gt_proj_band, bands);
        for (bnd = 0; bnd < bands; bnd++) {
            fz_prj_off[bnd] = total;
            total += fz_prj_out[bnd].n;
        }
        fz_prj_off[bands] = total;
        if (total > b->stri_cap) fz_gt_reserve(b, nt, total, 1);
        fz_band_run(fz_gt_proj_merge_band, bands);
        nstri = total;
        /* the bin bands split on this: it must be the merged strip count,
           not the per-band counter */
        fz_prj.nstri = nstri;
        fz_gt_t[7] = fz_us_now() - _t0;
    } else {
        FzStri tmp[2];
        for (i = 0; i < ntris; i++) {
            int k = fz_gt_project_tri(tmp, soup + (size_t)i * 12, j);
            if (k > 0) {
                memcpy(&b->stri[nstri], tmp, sizeof(FzStri) * (size_t)k);
                nstri += k;
            }
        }
    }

    b->stri_n = nstri;
    if (nstri == 0) { if (b == &fz_gt_main) fz_tw_sample(b, soup, ntris, cam, w, h, j->gt, j->gr); return 0; }

    { double _tb = fz_us_now(); fz_gt_t[6] = 0.0;

    /* per-band tile counts, then a deterministic merge: band b's strips land
       in each tile in strip order, after every lower band's. */
    if (bands > 1) {
        size_t need = (size_t)bands * (size_t)nt;
        if (need > (size_t)fz_prj_alloc) {
            fz_prj_alloc = (int)need;
            fz_prj.bcnt = (int *)fz_gt_realloc(fz_prj.bcnt, sizeof(int) * need, "tile bin");
            fz_prj.bcur = (int *)fz_gt_realloc(fz_prj.bcur, sizeof(int) * need, "tile bin");
        }
        memset(fz_prj.bcnt, 0, sizeof(int) * need);
        fz_band_run(fz_gt_bin_count_band, bands);
        acc = 0;
        for (i = 0; i < nt; i++) {
            int bnd, t = 0;
            for (bnd = 0; bnd < bands; bnd++) {
                int c = fz_prj.bcnt[(size_t)bnd * (size_t)nt + i];
                fz_prj.bcur[(size_t)bnd * (size_t)nt + i] = acc + t;
                t += c;
            }
            b->off[i] = acc;
            acc += t;
        }
        b->off[nt] = acc;
        fz_gt_reserve(b, nt, nstri, acc);
        fz_band_run(fz_gt_bin_fill_band, bands);
    } else {
        for (i = 0; i < nt; i++) b->cnt[i] = 0;
        for (i = 0; i < nstri; i++) {
            FzStri *s2 = &b->stri[i];
            int tx0 = (int)s2->minx / tile, tx1 = (int)s2->maxx / tile;
            int ty0 = (int)s2->miny / tile, ty1 = (int)s2->maxy / tile;
            int x, y;
            if (tx0 < 0) tx0 = 0;
            if (ty0 < 0) ty0 = 0;
            if (tx1 >= gt) tx1 = gt - 1;
            if (ty1 >= gr) ty1 = gr - 1;
            for (y = ty0; y <= ty1; y++)
                for (x = tx0; x <= tx1; x++) b->cnt[y * gt + x]++;
        }
        acc = 0;
        for (i = 0; i < nt; i++) { b->off[i] = acc; b->cur[i] = acc; acc += b->cnt[i]; }
        b->off[nt] = acc;
        fz_gt_reserve(b, nt, nstri, acc);
        for (i = 0; i < nstri; i++) {
            FzStri *s2 = &b->stri[i];
            int tx0 = (int)s2->minx / tile, tx1 = (int)s2->maxx / tile;
            int ty0 = (int)s2->miny / tile, ty1 = (int)s2->maxy / tile;
            int x, y;
            if (tx0 < 0) tx0 = 0;
            if (ty0 < 0) ty0 = 0;
            if (tx1 >= gt) tx1 = gt - 1;
            if (ty1 >= gr) ty1 = gr - 1;
            for (y = ty0; y <= ty1; y++)
                for (x = tx0; x <= tx1; x++) {
                    int ti = y * gt + x;
                    b->lst[b->cur[ti]++] = i;
                }
        }
    }
    fz_gt_t[6] = fz_us_now() - _tb; }
    if (b == &fz_gt_main) fz_tw_sample(b, soup, ntris, cam, w, h, j->gt, j->gr);
    return nstri;
}

static const char *FZ_GT_FILL_SRC =
"__kernel void fz_fill_pass(__global float *a, int n, float v)\n"
"{\n"
"    int i = (int)get_global_id(0);\n"
"    if (i < n) a[i] = v;\n"
"}\n";

/* the light matrix: world -> an ortho box covering the whole soup, with the
   light looking along -L.  lm maps world to (u, v, depth) in 0..1. */
static void fz_gt_light_matrix(const float *cam, const float *soup, int ntris,
                               float *lm) {
    float lx = cam[14], ly = cam[15], lz = cam[16];
    float nl = sqrtf(lx * lx + ly * ly + lz * lz);
    float flx, fly, flz, rlx, rly, rlz, ulx, uly, ulz;
    float bx0 = 1e30f, by0 = 1e30f, bz0 = 1e30f;
    float bx1 = -1e30f, by1 = -1e30f, bz1 = -1e30f;
    float umin = 1e30f, umax = -1e30f, vmin = 1e30f, vmax = -1e30f;
    float dmin = 1e30f, dmax = -1e30f;
    int i;
    if (nl < 1e-6f) { lx = 0.0f; ly = 1.0f; lz = 0.0f; nl = 1.0f; }
    lx /= nl; ly /= nl; lz /= nl;
    flx = -lx; fly = -ly; flz = -lz;
    /* right = normalize(cross(up0, fwd)), up0 = (0,1,0) */
    rlx = 1.0f * flz - 0.0f * fly;
    rly = 0.0f * flx - 0.0f * flz;
    rlz = 0.0f * fly - 1.0f * flx;
    nl = sqrtf(rlx * rlx + rly * rly + rlz * rlz);
    if (nl < 1e-6f) { rlx = 1.0f; rly = 0.0f; rlz = 0.0f; nl = 1.0f; }
    rlx /= nl; rly /= nl; rlz /= nl;
    ulx = fly * rlz - flz * rly;
    uly = flz * rlx - flx * rlz;
    ulz = flx * rly - fly * rlx;

    for (i = 0; i < ntris; i++) {
        const float *t = soup + (size_t)i * 12;
        int q;
        for (q = 0; q < 3; q++) {
            float wx = t[q * 3], wy = t[q * 3 + 1], wz = t[q * 3 + 2];
            if (wx < bx0) bx0 = wx; if (wx > bx1) bx1 = wx;
            if (wy < by0) by0 = wy; if (wy > by1) by1 = wy;
            if (wz < bz0) bz0 = wz; if (wz > bz1) bz1 = wz;
        }
    }
    if (ntris == 0) { bx0 = by0 = bz0 = -1.0f; bx1 = by1 = bz1 = 1.0f; }
    {
        int c;
        for (c = 0; c < 8; c++) {
            float wx = (c & 1) ? bx1 : bx0;
            float wy = (c & 2) ? by1 : by0;
            float wz = (c & 4) ? bz1 : bz0;
            float u = wx * rlx + wy * rly + wz * rlz;
            float v = wx * ulx + wy * uly + wz * ulz;
            float d = wx * flx + wy * fly + wz * flz;
            if (u < umin) umin = u; if (u > umax) umax = u;
            if (v < vmin) vmin = v; if (v > vmax) vmax = v;
            if (d < dmin) dmin = d; if (d > dmax) dmax = d;
        }
    }
    if (umax - umin < 1e-4f) { umin -= 0.5f; umax += 0.5f; }
    if (vmax - vmin < 1e-4f) { vmin -= 0.5f; vmax += 0.5f; }
    if (dmax - dmin < 1e-4f) { dmin -= 0.5f; dmax += 0.5f; }
    {
        float su = 1.0f / (umax - umin), sv = 1.0f / (vmax - vmin);
        float sd = 1.0f / (dmax - dmin);
        lm[0] = rlx * su; lm[1] = rly * su; lm[2] = rlz * su; lm[3] = -umin * su;
        lm[4] = ulx * sv; lm[5] = uly * sv; lm[6] = ulz * sv; lm[7] = -vmin * sv;
        lm[8] = flx * sd; lm[9] = fly * sd; lm[10] = flz * sd; lm[11] = -dmin * sd;
    }
}

static void fz_gt_render(FzMetal *fb, int w, int h, const float *cam,
                         const float *soup, int ntris,
                         const char *file, int line) {
    int gt = (w + FZ_TILE - 1) / FZ_TILE;
    int gr = (h + FZ_TILE - 1) / FZ_TILE;
    int nt = gt * gr;
    /* static, not stack: the light matrix is uploaded with a non-blocking
       clEnqueueWrite, and the driver copies the host pointer at flush time.
       A stack array here is dead by then and the kernel reads zeros. */
    static float lm[16];
    int ai, i;
    size_t gsz[2];

    fz_cl_boot();
    if (fz_cl_ready != 1) fz_panic(fz_cl_why, file, line);

    /* ---- 1. shadow map ---------------------------------------------- */
    fz_gt_t[10] = 0.0;
    if (fz_gt_sh_on) {
        double _tsh = fz_us_now();
        int sres = fz_gt_sh_res;
        int sgt = (sres + FZ_TILE_SH - 1) / FZ_TILE_SH;
        int ns;
        fz_cl_int e = 0;
        fz_cl_mem mShd = fz_gt_buf(&fz_gt_m_shd, sizeof(float) * (size_t)sres * (size_t)sres,
                                   "the GPU would not allocate the shadow map");
        /* Analytic shadow casters own the box shadows outright.  If any
           exist, the map must carry the prop soup alone - never fall back to
           the full soup, or the same box is shadowed twice (once exactly,
           once through a texel grid) and the edge zigzags. */
        const float *shsoup = fz_shsoup_n ? fz_shsoup : (fz_shbox_n ? NULL : soup);
        int shntris = fz_shsoup_n ? fz_shsoup_n : (fz_shbox_n ? 0 : ntris);
        fz_gt_light_matrix_vis(cam, soup, ntris, shsoup, shntris, lm);
        { double _tsp = fz_us_now();
        ns = fz_gt_project(&fz_gt_shad, shsoup, shntris, cam, sres, sres, lm, 1, sres);
        fz_gt_t[11] = fz_us_now() - _tsp; }
        /* clear to 2.0 */
        {
            FzClProg *pf = fz_cl_program_for("fz_fill_pass", FZ_GT_FILL_SRC, file, line);
            fz_cl_kernel kf = pf->kern;
            int nn = sres * sres;
            float two = 2.0f;
            if (!kf || e != FZ_CL_SUCCESS) fz_panic("no fill kernel", file, line);
            fz_cl_SetKernelArg(kf, 0, sizeof(fz_cl_mem), &mShd);
            fz_cl_SetKernelArg(kf, 1, sizeof(int), &nn);
            fz_cl_SetKernelArg(kf, 2, sizeof(float), &two);
            gsz[0] = (size_t)nn; gsz[1] = 1;
            fz_cl_nd("sh_fill", kf, 1, gsz);
        }
        if (ns > 0) {
            FzClProg *ps = fz_cl_program_for("fz_sh_raster", FZ_GT_SRC, file, line);
            fz_cl_kernel ks = ps->kern;
            fz_cl_mem mS = fz_gt_buf(&fz_gt_s_stri, sizeof(FzStri) * (size_t)ns, "shadow strip buffer");
            fz_cl_mem mO = fz_gt_buf(&fz_gt_s_off, sizeof(int) * (size_t)(sgt * sgt + 1), "shadow bin");
            fz_cl_mem mL = fz_gt_buf(&fz_gt_s_lst, sizeof(int) * (size_t)(fz_gt_shad.off[sgt * sgt] + 1), "shadow list");
            int nn = fz_gt_shad.off[sgt * sgt];
            if (!ks || e != FZ_CL_SUCCESS) fz_panic("no shadow kernel", file, line);
            fz_cl_wr("sh_upload", mS, sizeof(FzStri) * (size_t)ns, fz_gt_shad.stri);
            fz_cl_wr("sh_upload", mO, sizeof(int) * (size_t)(sgt * sgt + 1), fz_gt_shad.off);
            if (nn > 0)
                fz_cl_wr("sh_upload", mL, sizeof(int) * (size_t)nn, fz_gt_shad.lst);
            ai = 0;
            fz_cl_SetKernelArg(ks, (fz_cl_uint)ai++, sizeof(fz_cl_mem), &mS);
            fz_cl_SetKernelArg(ks, (fz_cl_uint)ai++, sizeof(fz_cl_mem), &mO);
            fz_cl_SetKernelArg(ks, (fz_cl_uint)ai++, sizeof(fz_cl_mem), &mL);
            fz_cl_SetKernelArg(ks, (fz_cl_uint)ai++, sizeof(fz_cl_mem), &mShd);
            fz_cl_SetKernelArg(ks, (fz_cl_uint)ai++, sizeof(int), &sres);
            fz_cl_SetKernelArg(ks, (fz_cl_uint)ai++, sizeof(int), &sgt);
            { int ts = FZ_TILE_SH; fz_cl_SetKernelArg(ks, (fz_cl_uint)ai++, sizeof(int), &ts); }
            gsz[0] = (size_t)sres; gsz[1] = (size_t)sres;
            e = fz_cl_nd("sh_raster", ks, 2, gsz);
            if (e != FZ_CL_SUCCESS) fz_panic("the GPU refused the shadow launch", file, line);
        }
        fz_gt_t[10] = fz_us_now() - _tsh;
    }

    /* ---- 2. the main pass ------------------------------------------- */
    {
        double _tp0 = fz_us_now();
        int ns = fz_gt_project(&fz_gt_main, soup, ntris, cam, w, h, lm, 0, 0);
        fz_gt_t[3] = (double)ntris; fz_gt_t[4] = (double)ns;
        fz_gt_t[5] = (double)(ns > 0 ? fz_gt_main.off[nt] : 0);
        fz_gt_t[0] = fz_us_now() - _tp0;
        fz_cl_int e = 0;
        FzClProg *pg = fz_cl_program_for("fz_tile_raster", FZ_GT_SRC, file, line);
        fz_cl_kernel k = pg->kern;
        fz_cl_mem mS, mO, mL, mDep, mShd, mLm;
        float skyr = cam[18], skyg = cam[19], skyb = cam[20];
        float gndr = cam[21], gndg = cam[22], gndb = cam[23];
        int ts = FZ_TILE;
        int shon = fz_gt_sh_on ? 1 : 0;
        float shstr = fz_gt_sh_str, shbias = fz_gt_sh_bias;
        /* shadow_bias is documented in WORLD units - that is what the CPU
           map (fz3d.fz) compares against, because its depth is world-space.
           The GPU map is normalised to the light frustum, so the same
           constant would be ~1 world unit of slack there and would erase
           every shadow.  Convert: depth per world unit is |grad sd|. */
        {
            float g = sqrtf(lm[8] * lm[8] + lm[9] * lm[9] + lm[10] * lm[10]);
            if (fz_gt_sh_on && g > 0.0f) {
                /* plus one shadow texel of world-space slack, the same term
                   the CPU map adds (fz3d.fz: sh_texel * slope). */
                float su = sqrtf(lm[0] * lm[0] + lm[1] * lm[1] + lm[2] * lm[2]);
                float sv = sqrtf(lm[4] * lm[4] + lm[5] * lm[5] + lm[6] * lm[6]);
                float smin = su < sv ? su : sv;
                float texel = smin > 0.0f ? 1.0f / (smin * (float)fz_gt_sh_res) : 0.0f;
                shbias = (shbias + texel) * g;
            }
        }
        int sres = fz_gt_sh_res;
        int nn = ns > 0 ? fz_gt_main.off[nt] : 0;

        if (!k || e != FZ_CL_SUCCESS) fz_panic("could not create the raster kernel", file, line);
        mS = fz_gt_buf(&fz_gt_m_stri, sizeof(FzStri) * (size_t)(ns > 0 ? ns : 1), "strip buffer");
        mO = fz_gt_buf(&fz_gt_m_off, sizeof(int) * (size_t)(nt + 1), "tile bin");
        mL = fz_gt_buf(&fz_gt_m_lst, sizeof(int) * (size_t)(nn > 0 ? nn : 1), "tile list");
        mDep = fz_gt_buf(&fz_gt_m_dep, sizeof(float) * (size_t)w * (size_t)h, "depth buffer");
        mShd = fz_gt_buf(&fz_gt_m_shd, sizeof(float) * (size_t)sres * (size_t)sres, "shadow map");
        mLm = fz_gt_buf(&fz_gt_m_lm, sizeof(float) * 16, "light matrix");

        { const char *dbg = getenv("FZ_GT_DBG");
          if (dbg) fprintf(stderr, "GTLINE ns=%d nn=%d nt=%d\n", ns, nn, nt); }
        double _tu0 = fz_us_now();
        if (ns > 0) {
            fz_cl_wr("main_upload", mS, sizeof(FzStri) * (size_t)ns, fz_gt_main.stri);
            fz_cl_wr("main_upload", mO, sizeof(int) * (size_t)(nt + 1), fz_gt_main.off);
            if (nn > 0)
                fz_cl_wr("main_upload", mL, sizeof(int) * (size_t)nn, fz_gt_main.lst);
        }
        fz_cl_wr("main_upload", mLm, sizeof(float) * 16, lm);
        fz_gt_t[1] = fz_us_now() - _tu0;
        double _tl0 = fz_us_now();

        ai = 0;
        fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(fz_cl_mem), &mS);
        fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(fz_cl_mem), &mO);
        fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(fz_cl_mem), &mL);
        fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(fz_cl_mem), &fb->mem);
        fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(fz_cl_mem), &mDep);
        fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(int), &w);
        fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(int), &h);
        fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(int), &gt);
        fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(int), &ts);
        for (i = 0; i <= 2; i++) {
            float v = cam[i];
            fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(float), &v);
        }
        for (i = 9; i <= 11; i++) {
            float v = cam[i];
            fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(float), &v);
        }
        for (i = 6; i <= 8; i++) {
            float v = cam[i];
            fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(float), &v);
        }
        for (i = 3; i <= 5; i++) {
            float v = cam[i];
            fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(float), &v);
        }
        {
            float th = cam[12], aspect = cam[13];
            fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(float), &th);
            fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(float), &aspect);
        }
        fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(float), &skyr);
        fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(float), &skyg);
        fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(float), &skyb);
        fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(float), &gndr);
        fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(float), &gndg);
        fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(float), &gndb);
        fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(fz_cl_mem), &mShd);
        fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(fz_cl_mem), &mLm);
        fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(int), &sres);
        fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(float), &shstr);
        fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(float), &shbias);
        fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(int), &shon);
        { int shsoft = fz_gt_sh_soft;
          fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(int), &shsoft); }
        {
            int nbox = fz_shbox_n;
            fz_cl_mem mBox = mShd;
            float bdx = 0.0f, bdy = 1.0f, bdz = 0.0f;
            if (nbox > 0) {
                double bl = sqrt(cam[14] * cam[14] + cam[15] * cam[15] +
                                 cam[16] * cam[16]);
                if (bl < 1e-9) bl = 1.0;
                bdx = (float)(cam[14] / bl);
                bdy = (float)(cam[15] / bl);
                bdz = (float)(cam[16] / bl);
                mBox = fz_gt_buf(&fz_gt_m_shbox, sizeof(float) * 6 * (size_t)nbox,
                                 "shadow boxes");
                fz_cl_wr("shadow_boxes", mBox, sizeof(float) * 6 * (size_t)nbox,
                         fz_shbox);
            }
            fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(fz_cl_mem), &mBox);
            fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(int), &nbox);
            fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(float), &bdx);
            fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(float), &bdy);
            fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(float), &bdz);
        }
        {
            float fden = fz_gt_fog_den, fstart = fz_gt_fog_start;
            float fr = fz_gt_fog_r, fg = fz_gt_fog_g, fb2 = fz_gt_fog_b;
            int fon = fz_gt_fog_on;
            fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(float), &fden);
            fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(float), &fstart);
            fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(float), &fr);
            fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(float), &fg);
            fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(float), &fb2);
            fz_cl_SetKernelArg(k, (fz_cl_uint)ai++, sizeof(int), &fon);
        }

        gsz[0] = (size_t)w; gsz[1] = (size_t)h;
        e = fz_cl_nd("tile_raster", k, 2, gsz);
        fz_gt_t[2] = fz_us_now() - _tl0;
        if (e != FZ_CL_SUCCESS) fz_panic("the GPU refused the raster launch", file, line);

        /* ---- 3. ambient occlusion over the depth buffer ---------------- */
        if (fz_gt_ao_on) {
            FzClProg *pa = fz_cl_program_for("fz_ao_pass", FZ_GT_SRC, file, line);
            fz_cl_kernel ka = pa->kern;
            float th = cam[12], aspect = cam[13];
            float str = fz_gt_ao_str, rad = fz_gt_ao_rad;
            if (!ka || e != FZ_CL_SUCCESS) fz_panic("no AO kernel", file, line);
            ai = 0;
            fz_cl_SetKernelArg(ka, (fz_cl_uint)ai++, sizeof(fz_cl_mem), &fb->mem);
            fz_cl_SetKernelArg(ka, (fz_cl_uint)ai++, sizeof(fz_cl_mem), &mDep);
            fz_cl_SetKernelArg(ka, (fz_cl_uint)ai++, sizeof(int), &w);
            fz_cl_SetKernelArg(ka, (fz_cl_uint)ai++, sizeof(int), &h);
            fz_cl_SetKernelArg(ka, (fz_cl_uint)ai++, sizeof(float), &th);
            fz_cl_SetKernelArg(ka, (fz_cl_uint)ai++, sizeof(float), &aspect);
            fz_cl_SetKernelArg(ka, (fz_cl_uint)ai++, sizeof(float), &str);
            fz_cl_SetKernelArg(ka, (fz_cl_uint)ai++, sizeof(float), &rad);
            float acur = fz_gt_ao_curve;
            float ar = fz_gt_ao_r, ag = fz_gt_ao_g, ab = fz_gt_ao_b;
            fz_cl_SetKernelArg(ka, (fz_cl_uint)ai++, sizeof(float), &acur);
            fz_cl_SetKernelArg(ka, (fz_cl_uint)ai++, sizeof(float), &ar);
            fz_cl_SetKernelArg(ka, (fz_cl_uint)ai++, sizeof(float), &ag);
            fz_cl_SetKernelArg(ka, (fz_cl_uint)ai++, sizeof(float), &ab);
            gsz[0] = (size_t)w; gsz[1] = (size_t)h;
            e = fz_cl_nd("ao", ka, 2, gsz);
            if (e != FZ_CL_SUCCESS) fz_panic("the GPU refused the AO launch", file, line);
        }
    }
}

static void fz_gpu_shadow(int on, int res, double strength, double bias,
                         double soft) {
    fz_gt_sh_on = on ? 1 : 0;
    if (res < 64) res = 64;
    if (res > 4096) res = 4096;
    fz_gt_sh_res = res;
    fz_gt_sh_str = (float)strength;
    fz_gt_sh_bias = (float)bias;
    fz_gt_sh_soft = soft < 0.0 ? 0 : (soft > 2.0 ? 2 : (int)soft);
}

static int fz_gpu_available(void) {
    fz_cl_boot();
    return fz_cl_ready == 1 ? 1 : 0;
}

static void fz_gpu_shadow_box(double x, double y, double z,
                              double w, double h, double d) {
    if (fz_shbox_n == fz_shbox_cap) {
        int nc = fz_shbox_cap ? fz_shbox_cap * 2 : 64;
        fz_shbox = (float *)realloc(fz_shbox, sizeof(float) * 6 * (size_t)nc);
        if (!fz_shbox) fz_panic("out of memory", "?", 0);
        fz_shbox_cap = nc;
    }
    {
        float *q = fz_shbox + 6 * (size_t)fz_shbox_n++;
        q[0] = (float)(x - w * 0.5); q[1] = (float)(y - h * 0.5); q[2] = (float)(z - d * 0.5);
        q[3] = (float)(x + w * 0.5); q[4] = (float)(y + h * 0.5); q[5] = (float)(z + d * 0.5);
    }
}

static void fz_gpu_shadow_box_clear(void) { fz_shbox_n = 0; }

static void fz_gpu_ao(int on, double strength, double radius,
                      double curve, double ar, double ag, double ab) {
    fz_gt_ao_on = on ? 1 : 0;
    fz_gt_ao_str = (float)strength;
    fz_gt_ao_rad = (float)radius;
    fz_gt_ao_curve = curve > 0.0 ? (float)curve : 1.0f;
    fz_gt_ao_r = (float)ar;
    fz_gt_ao_g = (float)ag;
    fz_gt_ao_b = (float)ab;
}

static void fz_gpu_fog(int on, double r, double g, double b,
                       double density, double start) {
    fz_gt_fog_on = on ? 1 : 0;
    fz_gt_fog_r = (float)r;
    fz_gt_fog_g = (float)g;
    fz_gt_fog_b = (float)b;
    fz_gt_fog_den = (float)density;
    fz_gt_fog_start = (float)start;
}

static void fz_gpu_post(FzMetal *fb, int w, int h, double vig, double contrast,
                        double sat, double bloom, const char *file, int line) {
    fz_cl_int e = 0;
    FzClProg *pp;
    fz_cl_kernel kp;
    float fv = (float)vig, fc = (float)contrast, fs = (float)sat, fbl = (float)bloom;
    size_t gsz[2];
    int ai = 0;
    if (!fb) fz_panic("gpu_post() was given no framebuffer", file, line);
    if ((int)fb->n != w * h)
        fz_panic("gpu_post() framebuffer metal is the wrong size for w * h", file, line);
    fz_cl_boot();
    if (fz_cl_ready != 1) fz_panic(fz_cl_why, file, line);
    pp = fz_cl_program_for("fz_post_pass", FZ_GT_SRC, file, line);
    kp = pp->kern;
    if (!kp || e != FZ_CL_SUCCESS) fz_panic("no post kernel", file, line);
    fz_cl_SetKernelArg(kp, (fz_cl_uint)ai++, sizeof(fz_cl_mem), &fb->mem);
    fz_cl_SetKernelArg(kp, (fz_cl_uint)ai++, sizeof(int), &w);
    fz_cl_SetKernelArg(kp, (fz_cl_uint)ai++, sizeof(int), &h);
    fz_cl_SetKernelArg(kp, (fz_cl_uint)ai++, sizeof(float), &fv);
    fz_cl_SetKernelArg(kp, (fz_cl_uint)ai++, sizeof(float), &fc);
    fz_cl_SetKernelArg(kp, (fz_cl_uint)ai++, sizeof(float), &fs);
    fz_cl_SetKernelArg(kp, (fz_cl_uint)ai++, sizeof(float), &fbl);
    gsz[0] = (size_t)w; gsz[1] = (size_t)h;
    e = fz_cl_nd("post", kp, 2, gsz);
    if (e != FZ_CL_SUCCESS) fz_panic("the GPU refused the post launch", file, line);
    /* anti-aliasing: FXAA on the graded frame.  src -> scratch -> back, so the
       kernel never reads a pixel its neighbours are still writing. */
    if (fz_aa_amt > 0.0f) {
        FzClProg *ap;
        fz_cl_kernel ak;
        fz_cl_mem scratch;
        int ai2 = 0;
        float fk = fz_aa_amt;
        ap = fz_cl_program_for("fz_aa_pass", FZ_GT_SRC, file, line);
        ak = ap ? ap->kern : NULL;
        scratch = fz_gt_buf(&fz_gt_m_aa, sizeof(int) * (size_t)w * (size_t)h, "AA scratch");
        if (ak && scratch) {
            fz_cl_SetKernelArg(ak, (fz_cl_uint)ai2++, sizeof(fz_cl_mem), &fb->mem);
            fz_cl_SetKernelArg(ak, (fz_cl_uint)ai2++, sizeof(fz_cl_mem), &scratch);
            fz_cl_SetKernelArg(ak, (fz_cl_uint)ai2++, sizeof(int), &w);
            fz_cl_SetKernelArg(ak, (fz_cl_uint)ai2++, sizeof(int), &h);
            fz_cl_SetKernelArg(ak, (fz_cl_uint)ai2++, sizeof(float), &fk);
            e = fz_cl_nd("aa", ak, 2, gsz);
            if (e != FZ_CL_SUCCESS) fz_panic("the GPU refused the AA launch", file, line);
            {
                FzClProg *cp = fz_cl_program_for("fz_copy_pass", FZ_GT_SRC, file, line);
                fz_cl_kernel ck = cp ? cp->kern : NULL;
                int ci = 0;
                if (ck) {
                    fz_cl_SetKernelArg(ck, (fz_cl_uint)ci++, sizeof(fz_cl_mem), &scratch);
                    fz_cl_SetKernelArg(ck, (fz_cl_uint)ci++, sizeof(fz_cl_mem), &fb->mem);
                    fz_cl_SetKernelArg(ck, (fz_cl_uint)ci++, sizeof(int), &w);
                    fz_cl_SetKernelArg(ck, (fz_cl_uint)ci++, sizeof(int), &h);
                    e = fz_cl_nd("aa_copy", ck, 2, gsz);
                    if (e != FZ_CL_SUCCESS) fz_panic("the GPU refused the AA copy", file, line);
                }
            }
        }
    }
    /* no clFinish: the queue is in-order, the GPU pipelines these */
}

static void fz_gpu_frame(FzMetal *fb, FzFloatArr *tris, int ntris, int w, int h,
                         FzFloatArr *cam, const char *file, int line) {
    float *narrow;
    size_t nf;
    float c[24];
    int i;
    if (!fb) fz_panic("gpu_frame() was given no framebuffer", file, line);
    if (fb->elem != FZ_MT_INT)
        fz_panic("gpu_frame() wants the int[] metal of the framebuffer", file, line);
    if ((int)fb->n != w * h)
        fz_panic("gpu_frame() framebuffer metal is the wrong size for w * h", file, line);
    if (!tris) fz_panic("gpu_frame() was given no triangle soup", file, line);
    if (!cam || cam->len < 24)
        fz_panic("gpu_frame() wants a cam[] of at least 24 floats", file, line);
    if (ntris < 0) ntris = 0;
    if (ntris > tris->len / 12) ntris = tris->len / 12;
    if (w < 1 || h < 1 || w > FZ_GT_MAXW || h > FZ_GT_MAXH)
        fz_panic("gpu_frame() size is out of range", file, line);
    nf = (size_t)ntris * 12;
    narrow = (float *)malloc(sizeof(float) * (nf ? nf : 1));
    if (!narrow) fz_panic("out of memory", file, line);
    for (i = 0; i < 24; i++) c[i] = (float)cam->d[i];
    for (i = 0; i < (int)nf; i++) narrow[i] = (float)tris->d[i];
    fz_gt_render(fb, w, h, c, narrow, ntris, file, line);
    free(narrow);
    /* no clFinish: the queue is in-order, the GPU pipelines these */
}

static void fz_gpu_frame_soup(FzMetal *fb, int w, int h, FzFloatArr *cam,
                              const char *file, int line) {
    float c[24];
    int i;
    if (!fb) fz_panic("gpu_frame_soup() was given no framebuffer", file, line);
    if (fb->elem != FZ_MT_INT)
        fz_panic("gpu_frame_soup() wants the int[] metal of the framebuffer", file, line);
    if ((int)fb->n != w * h)
        fz_panic("gpu_frame_soup() framebuffer metal is the wrong size for w * h", file, line);
    if (!cam || cam->len < 24)
        fz_panic("gpu_frame_soup() wants a cam[] of at least 24 floats", file, line);
    if (w < 1 || h < 1 || w > FZ_GT_MAXW || h > FZ_GT_MAXH)
        fz_panic("gpu_frame_soup() size is out of range", file, line);
    for (i = 0; i < 24; i++) c[i] = (float)cam->d[i];
    fz_gt_render(fb, w, h, c, fz_soup, fz_soup_n, file, line);
    /* no clFinish: the queue is in-order, the GPU pipelines these */
}

#ifdef FZ_GFX
/* push a metal of packed ARGB ints straight to the window, skipping the
   thaw() copy: the device buffer is read into the SDL staging texture and
   presented in one go.  Zero pixels stay transparent, as gfx_blit() does. */
/* dump the render target to a BMP (debug only) */
static void fz_gfx_rt_dump(FzString *path) {
    Uint32 *px; size_t n; SDL_Surface *surf;
    if (!fz_gfx_ren || !path || fz_gfx_w <= 0 || fz_gfx_h <= 0) return;
    n = (size_t)fz_gfx_w * (size_t)fz_gfx_h;
    px = (Uint32 *)malloc(n * 4);
    if (!px) {
        fprintf(stderr, "fz: gfx_rt_dump: out of memory for %zu bytes\n", n * 4);
        return;
    }
    if (SDL_RenderReadPixels(fz_gfx_ren, NULL, SDL_PIXELFORMAT_ARGB8888, px,
                             fz_gfx_w * 4) != 0) {
        fprintf(stderr, "fz: gfx_rt_dump: read pixels failed: %s\n", SDL_GetError());
        free(px);
        return;
    }
    surf = SDL_CreateRGBSurfaceWithFormatFrom(px, fz_gfx_w, fz_gfx_h, 32, fz_gfx_w * 4,
                                              SDL_PIXELFORMAT_ARGB8888);
    if (!surf) {
        fprintf(stderr, "fz: gfx_rt_dump: surface failed: %s\n", SDL_GetError());
        free(px);
        return;
    }
    if (SDL_SaveBMP(surf, path->data) != 0)
        fprintf(stderr, "fz: gfx_rt_dump: save failed: %s\n", SDL_GetError());
    SDL_FreeSurface(surf);   /* wraps px, does not own it - px is freed below */
    free(px);
}
/* checksum of what is actually on the render target (debug/verification) */
static double fz_gfx_rt_hash(void) {
    Uint32 *px;
    size_t i, n;
    unsigned long long h = 1469598103934665603ULL;
    if (!fz_gfx_ren || fz_gfx_w <= 0 || fz_gfx_h <= 0) return 0.0;
    n = (size_t)fz_gfx_w * (size_t)fz_gfx_h;
    px = (Uint32 *)malloc(n * 4);
    if (!px) return 0.0;
    if (SDL_RenderReadPixels(fz_gfx_ren, NULL, SDL_PIXELFORMAT_ARGB8888, px,
                             fz_gfx_w * 4) != 0) { free(px); return 0.0; }
    for (i = 0; i < n; i++) h = (h ^ (unsigned long long)px[i]) * 1099511628211ULL;
    free(px);
    return (double)(h & 0x1FFFFFFFFFFFFFULL);
}
/* ---- staged presentation ------------------------------------------------
   FZ_BLIT_STAGE=1: instead of one blocking clEnqueueReadBuffer straight into
   the texture (measured 5.3 GB/s, ~1.5 ms for 1080p), copy device->device
   into a persistent host-visible cl_mem and memcpy from its mapping.
   Measured 425 us for the same 8 MB.  The copy lands in pinned host memory at
   51 GB/s and the CPU then reads ordinary RAM at 25 GB/s, where a direct
   readback is throttled by the read path itself.
   Off by default until a benchmark says otherwise. */
static fz_cl_mem fz_stg_mem = NULL;
static void    *fz_stg_map = NULL;
static int      fz_stg_w = 0, fz_stg_h = 0;
static long     fz_stg_allocs = 0;
static int fz_blit_stage = -1;
static int fz_blit_stage_on(void) {
    if (fz_blit_stage < 0) {
        const char *v = getenv("FZ_BLIT_STAGE");
        fz_blit_stage = (v && atoi(v) != 0) ? 1 : 0;
    }
    return fz_blit_stage;
}
/* Release the staging buffer.  Called from fz_gfx_end(); with FZ_BLIT_STAGE
   unset neither fz_stg_mem nor fz_stg_map is ever created, so this is a
   no-op that touches nothing. */
static void fz_blit_stage_free(void) {
    if (!fz_stg_mem && !fz_stg_map) return;
    if (fz_cl_q) fz_cl_Finish(fz_cl_q);
    if (fz_stg_map && fz_cl_UnmapBuffer)
        fz_cl_UnmapBuffer(fz_cl_q, fz_stg_mem, fz_stg_map, 0, NULL, NULL);
    if (getenv("FZ_BLIT_STAGE_DEBUG"))
        fprintf(stderr, "fz: staged blit release (mem=%p map=%p %dx%d, %ld alloc)\n",
                (void *)fz_stg_mem, fz_stg_map, fz_stg_w, fz_stg_h, fz_stg_allocs);
    if (fz_stg_mem && fz_cl_ReleaseMem) fz_cl_ReleaseMem(fz_stg_mem);
    fz_stg_mem = NULL; fz_stg_map = NULL;
    fz_stg_w = 0; fz_stg_h = 0;
}
/* ---- exit teardown ------------------------------------------------------
   The tile buffers are cached across frames on purpose - growing one is a
   clCreateBuffer and a re-upload, so they are allocated once and kept.  That
   makes them reachable for the whole run and then still alive when main
   returns, which is what LeakSanitizer reports as a direct leak: the cl_mem
   handle sits in a static and the driver's own object is never unreffed.
   Drop every reference here, once, at exit. */
static void fz_gt_buf_free(FzGtBuf *b) {
    if (b->m && fz_cl_ReleaseMem) fz_cl_ReleaseMem(b->m);
    b->m = NULL; b->cap = 0;
}
static void fz_gt_teardown(void) {
    if (fz_cl_q) fz_cl_Finish(fz_cl_q);
    fz_gt_buf_free(&fz_gt_m_off);  fz_gt_buf_free(&fz_gt_m_lst);
    fz_gt_buf_free(&fz_gt_m_stri); fz_gt_buf_free(&fz_gt_m_dep);
    fz_gt_buf_free(&fz_gt_m_shd);  fz_gt_buf_free(&fz_gt_m_aa);
    fz_gt_buf_free(&fz_gt_s_off);  fz_gt_buf_free(&fz_gt_s_lst);
    fz_gt_buf_free(&fz_gt_s_stri); fz_gt_buf_free(&fz_gt_m_lm);
    fz_gt_buf_free(&fz_gt_m_shbox);
    fz_blit_stage_free();
    /* The buffers above are only half of it: igdrcl keeps its own
       allocation bookkeeping alive until the context is destroyed, so
       without this the driver's blocks are still on the heap at exit and
       LeakSanitizer counts every one of them.  Drop the kernels and
       programs, then the queue, then the context - that is the only order
       the driver is happy with. */
    for (FzClProg *p = fz_cl_progs; p; p = p->next) {
        if (p->kern && fz_cl_ReleaseKernel) fz_cl_ReleaseKernel(p->kern);
        if (p->prog && fz_cl_ReleaseProgram) fz_cl_ReleaseProgram(p->prog);
        p->kern = NULL; p->prog = NULL;
    }
    if (fz_cl_q && fz_cl_ReleaseQueue) { fz_cl_ReleaseQueue(fz_cl_q); fz_cl_q = NULL; }
    if (fz_cl_ctx && fz_cl_ReleaseContext) { fz_cl_ReleaseContext(fz_cl_ctx); fz_cl_ctx = NULL; }
    fz_cl_ready = 0;
    /* the soup arrays are plain malloc and are freed with the process, but
       releasing them here keeps the teardown honest under a sanitizer */
    free(fz_soup);    fz_soup = NULL;    fz_soup_n = fz_soup_cap = 0;
    free(fz_shsoup);  fz_shsoup = NULL;  fz_shsoup_n = fz_shsoup_cap = 0;
    free(fz_shbox);   fz_shbox = NULL;   fz_shbox_n = fz_shbox_cap = 0;
}
/* returns the host pointer to read the frame from, or NULL to fall back */
static void *fz_blit_stage_frame(FzMetal *m, int w, int h, size_t bytes) {
    fz_cl_int e = 0;
    if (!fz_blit_stage_on() || !fz_cl_CopyBuffer || !fz_cl_MapBuffer) return NULL;
    if (!fz_stg_mem) fz_stg_allocs++;
    if (!fz_stg_mem || fz_stg_w != w || fz_stg_h != h) {
        if (fz_stg_map) { fz_cl_Finish(fz_cl_q); fz_stg_map = NULL; }
        if (fz_stg_mem) { fz_cl_ReleaseMem(fz_stg_mem); fz_stg_mem = NULL; }
        fz_stg_mem = fz_cl_CreateBuffer(fz_cl_ctx, FZ_CL_MEM_READ_WRITE | 16 /* ALLOC_HOST_PTR */,
                                        bytes, NULL, &e);
        if (!fz_stg_mem) return NULL;
        fz_stg_map = fz_cl_MapBuffer(fz_cl_q, fz_stg_mem, FZ_CL_TRUE, 1 /* CL_MAP_READ */,
                                     0, bytes, 0, NULL, NULL, &e);
        if (!fz_stg_map) { fz_cl_ReleaseMem(fz_stg_mem); fz_stg_mem = NULL; return NULL; }
        fz_stg_w = w; fz_stg_h = h;
    }
    /* The persistent mapping is not coherent with a device->device copy: the
       CPU keeps seeing the buffer's initial contents until it is remapped. */
    if (fz_cl_UnmapBuffer && fz_stg_map) {
        fz_cl_UnmapBuffer(fz_cl_q, fz_stg_mem, fz_stg_map, 0, NULL, NULL);
        fz_stg_map = NULL;
    }
    /* clEnqueueCopyBuffer takes src_buffer BEFORE dst_buffer. */
    if (fz_cl_CopyBuffer(fz_cl_q, (fz_cl_mem)m->mem, fz_stg_mem, 0, 0, bytes,
                         0, NULL, NULL) != FZ_CL_SUCCESS) return NULL;
    if (fz_cl_Finish(fz_cl_q) != FZ_CL_SUCCESS) return NULL;
    if (!fz_stg_map) {
        fz_stg_map = fz_cl_MapBuffer(fz_cl_q, fz_stg_mem, FZ_CL_TRUE, 1 /* CL_MAP_READ */,
                                     0, bytes, 0, NULL, NULL, &e);
        if (!fz_stg_map) return NULL;
    }
    return fz_stg_map;
}

static int fz_blit_probe = -1;
static int fz_blit_probe_on(void) {
    if (fz_blit_probe < 0) {
        const char *v = getenv("FZ_BLIT_PROBE");
        fz_blit_probe = (v && atoi(v) != 0) ? 1 : 0;
    }
    return fz_blit_probe;
}

static void fz_gfx_blit_metal(FzMetal *m, int w, int h) {
    SDL_Rect dst;
    size_t n, i;
    if (!fz_gfx_ren || !m || w <= 0 || h <= 0) return;
    if (m->elem != FZ_MT_INT) return;
    if (m->n < (size_t)w * (size_t)h) return;
    if (!fz_fb_tex || fz_fb_w != w || fz_fb_h != h) {
        if (fz_fb_tex) { SDL_DestroyTexture(fz_fb_tex); fz_fb_tex = NULL; }
        free(fz_fb_tmp); fz_fb_tmp = NULL;
        fz_fb_tex = SDL_CreateTexture(fz_gfx_ren, SDL_PIXELFORMAT_ARGB8888,
                                      SDL_TEXTUREACCESS_STREAMING, w, h);
        fz_fb_tmp = (Uint32 *)malloc((size_t)w * (size_t)h * 4);
        fz_fb_w = w; fz_fb_h = h;
        if (!fz_fb_tex || !fz_fb_tmp) return;
        SDL_SetTextureBlendMode(fz_fb_tex, SDL_BLENDMODE_BLEND);
    }
    n = (size_t)w * (size_t)h;
    /* read straight into the texture's pixels: lock, one blocking read, unlock.
       The old path read into fz_fb_tmp and then SDL_UpdateTexture copied the
       whole frame a second time. */
    {
        void *px = NULL;
        int pitch = 0;
        double _t0 = fz_us_now(), _t1, _t2, _t3;
        if (SDL_LockTexture(fz_fb_tex, NULL, &px, &pitch) != 0 || !px) return;
        _t1 = fz_us_now();
        /* the read goes through fz_cl_rd, not a bare EnqueueRead: it keeps the
           event and drains the profiling slots once the queue has gone idle.
           On this in-order queue a blocking read means every kernel before it
           has finished, which is the only moment their profiling info exists.
           With FZ_GPU_PROF unset fz_cl_rd is exactly the call it replaces. */
        /* FZ_BLIT_PROBE=1 splits "GPU still busy" from "bytes on the wire":
           a 4-byte blocking read drains the queue and costs almost nothing in
           transfer, so its time is the GPU wait; the full read that follows
           then measures the transfer alone.  Diagnostic only. */
        if (fz_blit_probe_on()) {
            fz_cl_int pv = 0;
            double _p0 = fz_us_now();
            fz_cl_EnqueueRead(fz_cl_q, (fz_cl_mem)m->mem, FZ_CL_TRUE, 0, 4, &pv, 0, NULL, NULL);
            fz_gt_t[15] = fz_us_now() - _p0;
            _t1 = fz_us_now();
        }
        {
            void *stg = fz_blit_stage_frame(m, w, h, sizeof(int) * n);
            if (stg) {
                _t2 = fz_us_now();
                SDL_UnlockTexture(fz_fb_tex);
                dst.x = 0; dst.y = 0; dst.w = fz_gfx_w; dst.h = fz_gfx_h;
                SDL_RenderCopy(fz_gfx_ren, fz_fb_tex, NULL, &dst);
                _t3 = fz_us_now();
                fz_gt_t[12] = _t1 - _t0;
                fz_gt_t[13] = _t2 - _t1;
                fz_gt_t[14] = _t3 - _t2;
                return;
            }
        }
        if (pitch == w * 4) {
            fz_cl_int e = fz_cl_rd("present_read", (fz_cl_mem)m->mem, sizeof(int) * n, px);
            if (e != FZ_CL_SUCCESS) { SDL_UnlockTexture(fz_fb_tex); return; }
        } else {
            fz_cl_int e = fz_cl_rd("present_read", (fz_cl_mem)m->mem, sizeof(int) * n, fz_fb_tmp);
            int y;
            if (e != FZ_CL_SUCCESS) { SDL_UnlockTexture(fz_fb_tex); return; }
            for (y = 0; y < h; y++)
                memcpy((char *)px + (size_t)y * (size_t)pitch,
                       fz_fb_tmp + (size_t)y * (size_t)w, (size_t)w * 4);
        }
        _t2 = fz_us_now();
        SDL_UnlockTexture(fz_fb_tex);
        dst.x = 0; dst.y = 0; dst.w = fz_gfx_w; dst.h = fz_gfx_h;
        SDL_RenderCopy(fz_gfx_ren, fz_fb_tex, NULL, &dst);
        _t3 = fz_us_now();
        /* host-clock split of the presentation, for gt_prof(12..14):
           12 = SDL_LockTexture, 13 = CL read (GPU wait + transfer),
           14 = unlock + RenderCopy.  The queue is already drained by the read,
           so these need no extra synchronisation. */
        fz_gt_t[12] = _t1 - _t0;
        fz_gt_t[13] = _t2 - _t1;
        fz_gt_t[14] = _t3 - _t2;
    }
    (void)i;
}
#endif /* FZ_GFX */

static FzMetal *fz_metal_forge(const char *kname, const char *src, int elem, int nargs,
                               FzMetal **args, const char *file, int line) {
    return fz_metal_forge_s(kname, src, elem, nargs, args, 0, NULL, file, line);
}


/* ---------------- network (optional, -DFZ_NET) ----------------
   POSIX sockets only. Plain flowerzzz programs never see this: the block is
   behind FZ_NET, which the compiler defines only when --net is passed.

   Design rule, and it is the whole reason these are builtins rather than
   something bolted onto a library: nothing here panics. A refused connection,
   a reset peer, a timeout, a write of zero bytes - all of them come back as
   -1 or "" and the program decides. `fz_panic` exits the process, so a server
   that called it on a bad request would be a server that dies on bad input.
   net_last_error() says what went wrong without having to guess.

   SIGPIPE is ignored: writing to a socket the peer closed raises SIGPIPE,
   whose default action is to kill the process silently. Ignoring it turns
   that into an EPIPE return from send(), which is something you can handle. */
#ifdef FZ_NET

#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/time.h>
#include <signal.h>

static char fz_net_err[256] = "";

static void fz_net_set_err(const char *what) {
    snprintf(fz_net_err, sizeof fz_net_err, "%s: %s", what, strerror(errno));
}

static FzString *fz_net_last_error(void) {
    if (!fz_net_err[0]) return fz_str_new("", 0);
    return fz_str_new(fz_net_err, (int)strlen(fz_net_err));
}

static void fz_net_init(void) {
    static int done = 0;
    if (done) return;
    done = 1;
    signal(SIGPIPE, SIG_IGN);
}

/* 1 = ok, 0 = failed (and fz_net_err is set) */
static int fz_net_listen(int port, int backlog) {
    fz_net_init();
    if (port < 0 || port > 65535) {
        snprintf(fz_net_err, sizeof fz_net_err, "listen: port %d out of range", port);
        return -1;
    }
    int fd = socket(AF_INET6, SOCK_STREAM, 0);
    int v6 = (fd >= 0);
    if (fd < 0) fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { fz_net_set_err("socket"); return -1; }
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (v6) {
        int off = 0;
        /* dual-stack: accept v4-mapped addresses on the v6 socket */
        setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &off, sizeof off);
        struct sockaddr_in6 a6;
        memset(&a6, 0, sizeof a6);
        a6.sin6_family = AF_INET6;
        a6.sin6_addr = in6addr_any;
        a6.sin6_port = htons((unsigned short)port);
        if (bind(fd, (struct sockaddr *)&a6, sizeof a6) != 0) {
            fz_net_set_err("bind");
            close(fd);
            return -1;
        }
    } else {
        struct sockaddr_in a4;
        memset(&a4, 0, sizeof a4);
        a4.sin_family = AF_INET;
        a4.sin_addr.s_addr = htonl(INADDR_ANY);
        a4.sin_port = htons((unsigned short)port);
        if (bind(fd, (struct sockaddr *)&a4, sizeof a4) != 0) {
            fz_net_set_err("bind");
            close(fd);
            return -1;
        }
    }
    if (listen(fd, backlog > 0 ? backlog : 16) != 0) {
        fz_net_set_err("listen");
        close(fd);
        return -1;
    }
    return fd;
}

static int fz_net_connect(FzString *host, int port) {
    fz_net_init();
    if (!host) { snprintf(fz_net_err, sizeof fz_net_err, "connect: no host"); return -1; }
    char hbuf[512];
    int hn = host->len < (int)sizeof hbuf - 1 ? host->len : (int)sizeof hbuf - 1;
    memcpy(hbuf, host->data, (size_t)hn);
    hbuf[hn] = 0;
    char pbuf[16];
    snprintf(pbuf, sizeof pbuf, "%d", port);
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    int g = getaddrinfo(hbuf, pbuf, &hints, &res);
    if (g != 0) {
        snprintf(fz_net_err, sizeof fz_net_err, "connect: %s", gai_strerror(g));
        return -1;
    }
    int fd = -1;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) continue;
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) break;
        close(fd);
        fd = -1;
    }
    if (fd < 0) fz_net_set_err("connect");
    freeaddrinfo(res);
    return fd;
}

static int fz_net_accept(int fd) {
    fz_net_init();
    struct sockaddr_storage ss;
    socklen_t sl = sizeof ss;
    int c;
    do {
        c = accept(fd, (struct sockaddr *)&ss, &sl);
    } while (c < 0 && errno == EINTR);
    if (c < 0) { fz_net_set_err("accept"); return -1; }
    int one = 1;
    /* the request/response pattern: do not wait for Nagle to fill a segment */
    setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    return c;
}

/* Up to maxbytes, one read. Returns "" at end of stream or on error; call
   net_last_error() to tell those apart (an empty error means a clean EOF). */
static FzString *fz_net_recv(int fd, int maxbytes) {
    fz_net_init();
    if (maxbytes <= 0) return fz_str_new("", 0);
    if (maxbytes > 1 << 20) maxbytes = 1 << 20;
    char *buf = (char *)fz_alloc((size_t)maxbytes, "net.buf");
    ssize_t n;
    do {
        n = read(fd, buf, (size_t)maxbytes);
    } while (n < 0 && errno == EINTR);
    if (n < 0) {
        fz_net_set_err("recv");
        fz_untrack(buf); free(buf);
        return fz_str_new("", 0);
    }
    if (n == 0) { fz_net_err[0] = 0; fz_untrack(buf); free(buf); return fz_str_new("", 0); }
    fz_net_err[0] = 0;
    FzString *r = fz_str_new(buf, (int)n);
    fz_untrack(buf); free(buf);
    return r;
}

/* Writes the whole string, looping over partial writes. Returns the number of
   bytes written, or -1 if the peer went away before all of them landed. */
static int fz_net_send(int fd, FzString *s) {
    fz_net_init();
    if (!s) return 0;
    int sent = 0;
    while (sent < s->len) {
        ssize_t n = write(fd, s->data + sent, (size_t)(s->len - sent));
        if (n < 0) {
            if (errno == EINTR) continue;
            fz_net_set_err("send");
            return -1;
        }
        if (n == 0) {
            snprintf(fz_net_err, sizeof fz_net_err, "send: peer closed");
            return -1;
        }
        sent += (int)n;
    }
    fz_net_err[0] = 0;
    return sent;
}

static void fz_net_close(int fd) {
    if (fd >= 0) close(fd);
}

/* A timeout on any blocking call on this socket, in milliseconds. 0 = block
   forever. This is what stops one silent client from parking a whole server. */
static void fz_net_timeout(int fd, int ms) {
    if (fd < 0) return;
    struct timeval tv;
    tv.tv_sec = ms / 1000;
    tv.tv_usec = (ms % 1000) * 1000;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
}

static FzString *fz_net_peer(int fd) {
    struct sockaddr_storage ss;
    socklen_t sl = sizeof ss;
    if (getpeername(fd, (struct sockaddr *)&ss, &sl) != 0) return fz_str_new("", 0);
    char host[INET6_ADDRSTRLEN] = "";
    int port = 0;
    if (ss.ss_family == AF_INET) {
        struct sockaddr_in *a = (struct sockaddr_in *)&ss;
        inet_ntop(AF_INET, &a->sin_addr, host, sizeof host);
        port = ntohs(a->sin_port);
    } else if (ss.ss_family == AF_INET6) {
        struct sockaddr_in6 *a = (struct sockaddr_in6 *)&ss;
        inet_ntop(AF_INET6, &a->sin6_addr, host, sizeof host);
        port = ntohs(a->sin6_port);
    }
    char out[INET6_ADDRSTRLEN + 12];
    int n = snprintf(out, sizeof out, "%s:%d", host, port);
    return fz_str_new(out, n);
}

#endif /* FZ_NET */

/* a metal[] array frees its elements with fz_freeelem_metal, which needs the
   same shape as every other ptr array element */


/* ---------------- int128 ----------------
   128-bit integers. GCC and Clang have __int128 on every 64-bit target we
   build for. TinyCC does not, so it falls back to 64 bits here and the
   compiler refuses to emit int128 code when the backend is tcc. */
#if defined(__TINYC__)
typedef long long fz_i128;
typedef unsigned long long fz_u128;
#define FZ_NO_I128 1
#else
typedef __int128 fz_i128;
typedef unsigned __int128 fz_u128;
#endif
/* ---------------- bitwise ----------------
   A shift never stops the program. Bits that leave the width are simply
   dropped: a count at or above the width of the type gives 0 for `<<` and a
   full sign fill for `>>` (0 when the value is non-negative, -1 when it is
   negative, which is what an arithmetic shift of the whole word gives). A
   negative count is treated as 0, so nothing moves. The left shift goes
   through the unsigned type so a signed overflow is not undefined behaviour
   either. `>>` on a signed type is arithmetic (it keeps the sign), which is
   what C does on every compiler we target. */
static inline int fz_shl(int a, long long b, const char *file, int line) {
    (void)file; (void)line;
    if (b < 0) b = 0;
    if (b >= 32) return 0;
    return (int)((unsigned int)a << (int)b);
}
static inline int fz_shr(int a, long long b, const char *file, int line) {
    (void)file; (void)line;
    if (b < 0) b = 0;
    if (b >= 32) return a < 0 ? -1 : 0;
    return a >> (int)b;
}
static inline long long fz_shl64(long long a, long long b, const char *file, int line) {
    (void)file; (void)line;
    if (b < 0) b = 0;
    if (b >= 64) return 0;
    return (long long)((unsigned long long)a << (int)b);
}
static inline long long fz_shr64(long long a, long long b, const char *file, int line) {
    (void)file; (void)line;
    if (b < 0) b = 0;
    if (b >= 64) return a < 0 ? -1 : 0;
    return a >> (int)b;
}
static inline fz_i128 fz_shl128(fz_i128 a, long long b, const char *file, int line) {
    (void)file; (void)line;
    if (b < 0) b = 0;
    if (b >= 128) return 0;
    return (fz_i128)((fz_u128)a << (int)b);
}
static inline fz_i128 fz_shr128(fz_i128 a, long long b, const char *file, int line) {
    (void)file; (void)line;
    if (b < 0) b = 0;
    if (b >= 128) return a < 0 ? (fz_i128)-1 : (fz_i128)0;
    return a >> (int)b;
}
static int fz_i128_digits(fz_i128 v, char *out) {
    char tmp[48]; int n = 0;
    int neg = v < 0;
    fz_u128 u = neg ? (fz_u128)(-(v + 1)) + 1 : (fz_u128)v;
    if (u == 0) { out[0] = '0'; return 1; }
    while (u > 0) { tmp[n++] = (char)('0' + (int)(u % 10)); u /= 10; }
    int k = 0;
    if (neg) out[k++] = '-';
    for (int i = n - 1; i >= 0; i--) out[k++] = tmp[i];
    return k;
}
static FzString *fz_str_of_i128(fz_i128 v) {
    char b[48]; int n = fz_i128_digits(v, b);
    return fz_str_new(b, n);
}
static void fz_print_i128(fz_i128 v) {
    char b[48]; int n = fz_i128_digits(v, b);
    fwrite(b, 1, (size_t)n, stdout);
}
static void fz_println_i128(fz_i128 v) { fz_print_i128(v); fputc('\n', stdout); }
static fz_i128 fz_str_to_i128(FzString *s, const char *f, int ln) {
    if (!s || s->len == 0) fz_panic("cannot read an int128 from an empty string", f, ln);
    int i = 0, neg = 0;
    while (i < s->len && (s->data[i] == ' ' || s->data[i] == '\t')) i++;
    if (i < s->len && (s->data[i] == '-' || s->data[i] == '+')) { neg = s->data[i] == '-'; i++; }
    fz_u128 acc = 0; int any = 0;
    for (; i < s->len; i++) {
        char c = s->data[i];
        if (c < '0' || c > '9') break;
        acc = acc * 10 + (fz_u128)(c - '0'); any = 1;
    }
    if (!any) fz_panic("that string is not a number", f, ln);
    return neg ? -(fz_i128)acc : (fz_i128)acc;
}
static fz_i128 fz_i128pow(fz_i128 b, fz_i128 e, const char *f, int ln) {
    if (e < 0) fz_panic("a negative exponent on int128 is not whole - cast to float", f, ln);
    fz_i128 r = 1;
    while (e-- > 0) r *= b;
    return r;
}
static fz_i128 fz_i128_abs(fz_i128 v) { return v < 0 ? -v : v; }
static fz_i128 fz_i128_min(fz_i128 a, fz_i128 b) { return a < b ? a : b; }
static fz_i128 fz_i128_max(fz_i128 a, fz_i128 b) { return a > b ? a : b; }
static fz_i128 fz_i128_clamp(fz_i128 v, fz_i128 lo, fz_i128 hi) { return v < lo ? lo : (v > hi ? hi : v); }
static fz_i128 fz_i128_sign(fz_i128 v) { return v < 0 ? -1 : (v > 0 ? 1 : 0); }
static FzString *fz_concat_s128(FzString *a, fz_i128 b) { FzString *x = fz_str_of_i128(b); FzString *r = fz_concat_ss(a, x); fz_str_free(x); return r; }
static FzString *fz_concat_128s(fz_i128 a, FzString *b) { FzString *x = fz_str_of_i128(a); FzString *r = fz_concat_ss(x, b); fz_str_free(x); return r; }

/* ---------------- bit intrinsics ----------------
   The b_* builtins: operations that look at the whole width of a register at
   once. Everything here is either a single instruction the compiler emits from
   a builtin (lzcnt/tzcnt/popcnt/bswap) or a hardware instruction reached
   through a target-attributed helper (pdep/pext, pclmul) with a portable
   fallback for CPUs that do not have it.

   The instruction is chosen at COMPILE time when the build named a CPU
   (-march=native sets __BMI2__ and __PCLMUL__): the intrinsic is called
   directly, the fallback loop is unreachable and the compiler deletes it.
   Only a build that named no CPU falls back to the cached __builtin_cpu_supports
   probe, and even that runs once per process, never per call.

   Every count takes an unsigned view of the value, so a negative int is
   measured over its two's-complement bits. A zero input returns the width for
   clz/ctz and 0 for ffs/bitwidth - the answers a shift loop would give, never
   undefined behaviour. */

#if defined(__GNUC__) && !defined(__TINYC__)
#define FZ_BUILTIN_BITS 1
#endif

#if (defined(__x86_64__) || defined(__i386__)) && defined(FZ_BUILTIN_BITS)
#include <immintrin.h>
#define FZ_X86_BITS 1
#endif

/* --- hardware-feature probes: cached, one __builtin_cpu_supports per call ---
   These are the RUNTIME path: built without -march=, so the compiler cannot
   know what the CPU has and the answer has to be looked up once and cached.
   When the build DOES name the CPU (-march=native, -march=haswell, ...) the
   __BMI2__ / __PCLMUL__ macros are set and the probes below are not used at
   all - the intrinsic is emitted directly and the fallback loop is dead code
   the compiler deletes. */
#if defined(FZ_X86_BITS)
static int fz_cpu_has_bmi2(void) {
    static int v = -1;
    if (v < 0) { __builtin_cpu_init(); v = __builtin_cpu_supports("bmi2") ? 1 : 0; }
    return v;
}
static int fz_cpu_has_pclmul(void) {
    static int v = -1;
    if (v < 0) { __builtin_cpu_init(); v = __builtin_cpu_supports("pclmul") ? 1 : 0; }
    return v;
}
#endif

/* --- count leading zeros --- */
static int fz_b_clz32(unsigned int x) {
#ifdef FZ_BUILTIN_BITS
    return x ? __builtin_clz(x) : 32;
#else
    if (!x) return 32;
    int n = 0;
    for (int i = 31; i >= 0 && !(x & (1u << i)); i--) n++;
    return n;
#endif
}
static int fz_b_clz64(unsigned long long x) {
#ifdef FZ_BUILTIN_BITS
    return x ? __builtin_clzll(x) : 64;
#else
    if (!x) return 64;
    int n = 0;
    for (int i = 63; i >= 0 && !(x & (1ULL << i)); i--) n++;
    return n;
#endif
}
static int fz_b_clz128(fz_u128 x) {
#ifdef FZ_NO_I128
    return fz_b_clz64((unsigned long long)x);
#else
    unsigned long long hi = (unsigned long long)(x >> 64);
    if (hi) return fz_b_clz64(hi);
    return 64 + fz_b_clz64((unsigned long long)x);
#endif
}

/* --- count trailing zeros --- */
static int fz_b_ctz32(unsigned int x) {
#ifdef FZ_BUILTIN_BITS
    return x ? __builtin_ctz(x) : 32;
#else
    if (!x) return 32;
    int n = 0;
    while (!(x & 1u)) { x >>= 1; n++; }
    return n;
#endif
}
static int fz_b_ctz64(unsigned long long x) {
#ifdef FZ_BUILTIN_BITS
    return x ? __builtin_ctzll(x) : 64;
#else
    if (!x) return 64;
    int n = 0;
    while (!(x & 1ULL)) { x >>= 1; n++; }
    return n;
#endif
}
static int fz_b_ctz128(fz_u128 x) {
#ifdef FZ_NO_I128
    return fz_b_ctz64((unsigned long long)x);
#else
    unsigned long long lo = (unsigned long long)x;
    if (lo) return fz_b_ctz64(lo);
    return 64 + fz_b_ctz64((unsigned long long)(x >> 64));
#endif
}

/* --- population count --- */
static int fz_b_popcount32(unsigned int x) {
#ifdef FZ_BUILTIN_BITS
    return __builtin_popcount(x);
#else
    int n = 0;
    while (x) { x &= x - 1u; n++; }
    return n;
#endif
}
static int fz_b_popcount64(unsigned long long x) {
#ifdef FZ_BUILTIN_BITS
    return __builtin_popcountll(x);
#else
    int n = 0;
    while (x) { x &= x - 1ULL; n++; }
    return n;
#endif
}
static int fz_b_popcount128(fz_u128 x) {
#ifdef FZ_NO_I128
    return fz_b_popcount64((unsigned long long)x);
#else
    return fz_b_popcount64((unsigned long long)x)
         + fz_b_popcount64((unsigned long long)(x >> 64));
#endif
}

/* --- find first set: 1-based index of the lowest set bit, 0 when zero --- */
static int fz_b_ffs32(unsigned int x) { return x ? fz_b_ctz32(x) + 1 : 0; }
static int fz_b_ffs64(unsigned long long x) { return x ? fz_b_ctz64(x) + 1 : 0; }
static int fz_b_ffs128(fz_u128 x) { return x ? fz_b_ctz128(x) + 1 : 0; }

/* --- bit width: how many bits it takes to write the value, 0 for zero --- */
static int fz_b_bitwidth32(unsigned int x) { return x ? 32 - fz_b_clz32(x) : 0; }
static int fz_b_bitwidth64(unsigned long long x) { return x ? 64 - fz_b_clz64(x) : 0; }
static int fz_b_bitwidth128(fz_u128 x) { return x ? 128 - fz_b_clz128(x) : 0; }

/* --- byte swap --- */
static unsigned int fz_b_bswap32(unsigned int x) {
#ifdef FZ_BUILTIN_BITS
    return __builtin_bswap32(x);
#else
    return ((x & 0x000000ffu) << 24) | ((x & 0x0000ff00u) << 8)
         | ((x & 0x00ff0000u) >> 8)  | ((x & 0xff000000u) >> 24);
#endif
}
static unsigned long long fz_b_bswap64(unsigned long long x) {
#ifdef FZ_BUILTIN_BITS
    return __builtin_bswap64(x);
#else
    return ((unsigned long long)fz_b_bswap32((unsigned int)(x & 0xffffffffu)) << 32)
         | (unsigned long long)fz_b_bswap32((unsigned int)(x >> 32));
#endif
}
static fz_u128 fz_b_bswap128(fz_u128 x) {
#ifdef FZ_NO_I128
    return (fz_u128)fz_b_bswap64((unsigned long long)x);
#else
    return ((fz_u128)fz_b_bswap64((unsigned long long)x) << 64)
         | (fz_u128)fz_b_bswap64((unsigned long long)(x >> 64));
#endif
}

/* --- bit reverse --- */
static unsigned int fz_b_bitreverse32(unsigned int x) {
#if defined(FZ_BUILTIN_BITS) && defined(__has_builtin)
#if __has_builtin(__builtin_bitreverse32)
    return __builtin_bitreverse32(x);
#endif
#endif
    x = ((x & 0x55555555u) << 1) | ((x >> 1) & 0x55555555u);
    x = ((x & 0x33333333u) << 2) | ((x >> 2) & 0x33333333u);
    x = ((x & 0x0f0f0f0fu) << 4) | ((x >> 4) & 0x0f0f0f0fu);
    return fz_b_bswap32(x);
}
static unsigned long long fz_b_bitreverse64(unsigned long long x) {
#if defined(FZ_BUILTIN_BITS) && defined(__has_builtin)
#if __has_builtin(__builtin_bitreverse64)
    return __builtin_bitreverse64(x);
#endif
#endif
    unsigned long long r = ((unsigned long long)fz_b_bitreverse32((unsigned int)(x & 0xffffffffu)) << 32)
                         | (unsigned long long)fz_b_bitreverse32((unsigned int)(x >> 32));
    return r;
}
static fz_u128 fz_b_bitreverse128(fz_u128 x) {
#ifdef FZ_NO_I128
    return (fz_u128)fz_b_bitreverse64((unsigned long long)x);
#else
    return ((fz_u128)fz_b_bitreverse64((unsigned long long)x) << 64)
         | (fz_u128)fz_b_bitreverse64((unsigned long long)(x >> 64));
#endif
}

/* --- rotate --- */
static unsigned int fz_b_rotl32(unsigned int x, int n) {
    n &= 31;
    return n ? (x << n) | (x >> (32 - n)) : x;
}
static unsigned int fz_b_rotr32(unsigned int x, int n) {
    n &= 31;
    return n ? (x >> n) | (x << (32 - n)) : x;
}
static unsigned long long fz_b_rotl64(unsigned long long x, int n) {
    n &= 63;
    return n ? (x << n) | (x >> (64 - n)) : x;
}
static unsigned long long fz_b_rotr64(unsigned long long x, int n) {
    n &= 63;
    return n ? (x >> n) | (x << (64 - n)) : x;
}
static fz_u128 fz_b_rotl128(fz_u128 x, int n) {
#ifdef FZ_NO_I128
    return (fz_u128)fz_b_rotl64((unsigned long long)x, n);
#else
    n &= 127;
    return n ? (fz_u128)((x << n) | (x >> (128 - n))) : x;
#endif
}
static fz_u128 fz_b_rotr128(fz_u128 x, int n) {
#ifdef FZ_NO_I128
    return (fz_u128)fz_b_rotr64((unsigned long long)x, n);
#else
    n &= 127;
    return n ? (fz_u128)((x >> n) | (x << (128 - n))) : x;
#endif
}

/* --- parallel bit deposit (BMI2 PDEP), with a software fallback --- */
#if defined(FZ_X86_BITS)
__attribute__((target("bmi2")))
static unsigned int fz_pdep_hw32(unsigned int x, unsigned int m) { return _pdep_u32(x, m); }
__attribute__((target("bmi2")))
static unsigned long long fz_pdep_hw64(unsigned long long x, unsigned long long m) { return _pdep_u64(x, m); }
__attribute__((target("bmi2")))
static unsigned int fz_pext_hw32(unsigned int x, unsigned int m) { return _pext_u32(x, m); }
__attribute__((target("bmi2")))
static unsigned long long fz_pext_hw64(unsigned long long x, unsigned long long m) { return _pext_u64(x, m); }
#endif

static unsigned int fz_b_pdep_sw32(unsigned int x, unsigned int m) {
    unsigned int r = 0, bit = 1;
    for (int i = 0; i < 32; i++) {
        unsigned int mb = 1u << i;
        if (m & mb) { if (x & bit) r |= mb; bit <<= 1; }
    }
    return r;
}
static unsigned long long fz_b_pdep_sw64(unsigned long long x, unsigned long long m) {
    unsigned long long r = 0, bit = 1;
    for (int i = 0; i < 64; i++) {
        unsigned long long mb = 1ULL << i;
        if (m & mb) { if (x & bit) r |= mb; bit <<= 1; }
    }
    return r;
}
static unsigned int fz_b_pext_sw32(unsigned int x, unsigned int m) {
    unsigned int r = 0, bit = 1;
    for (int i = 0; i < 32; i++) {
        unsigned int mb = 1u << i;
        if (m & mb) { if (x & mb) r |= bit; bit <<= 1; }
    }
    return r;
}
static unsigned long long fz_b_pext_sw64(unsigned long long x, unsigned long long m) {
    unsigned long long r = 0, bit = 1;
    for (int i = 0; i < 64; i++) {
        unsigned long long mb = 1ULL << i;
        if (m & mb) { if (x & mb) r |= bit; bit <<= 1; }
    }
    return r;
}

static unsigned int fz_b_pdep32(unsigned int x, unsigned int m) {
#if defined(__BMI2__)
    return _pdep_u32(x, m);          /* compile-time: -march= said so */
#elif defined(FZ_X86_BITS)
    if (fz_cpu_has_bmi2()) return fz_pdep_hw32(x, m);
    return fz_b_pdep_sw32(x, m);
#else
    return fz_b_pdep_sw32(x, m);
#endif
}
static unsigned long long fz_b_pdep64(unsigned long long x, unsigned long long m) {
#if defined(__BMI2__)
    return _pdep_u64(x, m);          /* compile-time: -march= said so */
#elif defined(FZ_X86_BITS)
    if (fz_cpu_has_bmi2()) return fz_pdep_hw64(x, m);
    return fz_b_pdep_sw64(x, m);
#else
    return fz_b_pdep_sw64(x, m);
#endif
}
static unsigned int fz_b_pext32(unsigned int x, unsigned int m) {
#if defined(__BMI2__)
    return _pext_u32(x, m);          /* compile-time: -march= said so */
#elif defined(FZ_X86_BITS)
    if (fz_cpu_has_bmi2()) return fz_pext_hw32(x, m);
    return fz_b_pext_sw32(x, m);
#else
    return fz_b_pext_sw32(x, m);
#endif
}
static unsigned long long fz_b_pext64(unsigned long long x, unsigned long long m) {
#if defined(__BMI2__)
    return _pext_u64(x, m);          /* compile-time: -march= said so */
#elif defined(FZ_X86_BITS)
    if (fz_cpu_has_bmi2()) return fz_pext_hw64(x, m);
    return fz_b_pext_sw64(x, m);
#else
    return fz_b_pext_sw64(x, m);
#endif
}
static fz_u128 fz_b_pdep128(fz_u128 x, fz_u128 m) {
#ifdef FZ_NO_I128
    return (fz_u128)fz_b_pdep64((unsigned long long)x, (unsigned long long)m);
#else
    unsigned long long mlo = (unsigned long long)m, mhi = (unsigned long long)(m >> 64);
    int nlo = fz_b_popcount64(mlo);
    unsigned long long xlo = (unsigned long long)x;
    unsigned long long xhi = nlo >= 64 ? (unsigned long long)(x >> 64)
                                       : (unsigned long long)(x >> nlo);
    unsigned long long rlo = fz_b_pdep64(xlo, mlo);
    unsigned long long rhi = fz_b_pdep64(xhi, mhi);
    return ((fz_u128)rhi << 64) | (fz_u128)rlo;
#endif
}
static fz_u128 fz_b_pext128(fz_u128 x, fz_u128 m) {
#ifdef FZ_NO_I128
    return (fz_u128)fz_b_pext64((unsigned long long)x, (unsigned long long)m);
#else
    unsigned long long mlo = (unsigned long long)m, mhi = (unsigned long long)(m >> 64);
    int nlo = fz_b_popcount64(mlo);
    unsigned long long rlo = fz_b_pext64((unsigned long long)x, mlo);
    unsigned long long rhi = fz_b_pext64((unsigned long long)(x >> 64), mhi);
    fz_u128 r = (fz_u128)rlo;
    if (nlo < 128) r |= (fz_u128)rhi << nlo;
    return r;
#endif
}

/* --- carry-less multiply (PCLMULQDQ), 64x64 -> 128, with a fallback --- */
#if defined(FZ_X86_BITS)
__attribute__((target("pclmul,sse4.1")))
static void fz_clmul_hw64(unsigned long long a, unsigned long long b,
                          unsigned long long *lo, unsigned long long *hi) {
    __m128i x = _mm_set_epi64x(0, (long long)a);
    __m128i y = _mm_set_epi64x(0, (long long)b);
    __m128i z = _mm_clmulepi64_si128(x, y, 0x00);
    *lo = (unsigned long long)_mm_extract_epi64(z, 0);
    *hi = (unsigned long long)_mm_extract_epi64(z, 1);
}
#endif

static void fz_b_clmul_sw64(unsigned long long a, unsigned long long b,
                            unsigned long long *lo, unsigned long long *hi) {
    unsigned long long l = 0, h = 0;
    for (int i = 0; i < 64; i++) {
        if ((b >> i) & 1ULL) {
            if (i == 0) { l ^= a; }
            else { l ^= a << i; h ^= a >> (64 - i); }
        }
    }
    *lo = l; *hi = h;
}

static unsigned long long fz_b_clmul64(unsigned long long a, unsigned long long b) {
    unsigned long long lo, hi;
#if defined(__PCLMUL__)
    fz_clmul_hw64(a, b, &lo, &hi);   /* compile-time: -march= said so */
    return lo;
#elif defined(FZ_X86_BITS)
    if (fz_cpu_has_pclmul()) { fz_clmul_hw64(a, b, &lo, &hi); return lo; }
    fz_b_clmul_sw64(a, b, &lo, &hi);
    return lo;
#else
    fz_b_clmul_sw64(a, b, &lo, &hi);
    return lo;
#endif
}
static unsigned long long fz_b_clmul_hi64(unsigned long long a, unsigned long long b) {
    unsigned long long lo, hi;
#if defined(__PCLMUL__)
    fz_clmul_hw64(a, b, &lo, &hi);   /* compile-time: -march= said so */
    return hi;
#elif defined(FZ_X86_BITS)
    if (fz_cpu_has_pclmul()) { fz_clmul_hw64(a, b, &lo, &hi); return hi; }
    fz_b_clmul_sw64(a, b, &lo, &hi);
    return hi;
#else
    fz_b_clmul_sw64(a, b, &lo, &hi);
    return hi;
#endif
}

/* ---------------- float128 ----------------
   `long double` is the widest float the platform gives us for free: 80-bit
   extended on x86-64, 128-bit quad on aarch64. Not IEEE binary128 everywhere,
   but more precision than double on every target we build for. */
static FzString *fz_str_of_f128(long double v) {
    char b[64];
    int n = snprintf(b, sizeof b, "%.21Lg", v);
    if (n < 0) n = 0;
    if (n > (int)sizeof b - 1) n = (int)sizeof b - 1;
    return fz_str_new(b, n);
}
static void fz_print_f128(long double v) {
    char b[64];
    int n = snprintf(b, sizeof b, "%.21Lg", v);
    if (n > 0) fwrite(b, 1, (size_t)n, stdout);
}
static void fz_println_f128(long double v) { fz_print_f128(v); fputc('\n', stdout); }
static long double fz_str_to_f128(FzString *s, const char *f, int ln) {
    if (!s || s->len == 0) fz_panic("cannot read a float128 from an empty string", f, ln);
    char b[128]; int n = s->len < 127 ? s->len : 127;
    memcpy(b, s->data, (size_t)n); b[n] = 0;
    char *end = NULL;
    errno = 0;
    long double v = strtold(b, &end);
    if (end == b || (end && *end != 0))
        fz_panic("that string is not a number", f, ln);
    return v;
}
static long double fz_f128_abs(long double v) { return v < 0 ? -v : v; }
static long double fz_f128_min(long double a, long double b) { return a < b ? a : b; }
static long double fz_f128_max(long double a, long double b) { return a > b ? a : b; }
static long double fz_f128_clamp(long double v, long double lo, long double hi) { return v < lo ? lo : (v > hi ? hi : v); }
static long double fz_f128_sqrt(long double v, const char *f, int ln) {
    if (v < 0) fz_panic("sqrt() of a negative number", f, ln);
    return sqrtl(v);
}
static long double fz_f128_pow(long double a, long double b) { return powl(a, b); }
static fz_i128 fz_f128_to_i128(long double v, const char *f, int ln) {
    (void)f; (void)ln;
    if (v != v) return 0;
    return (fz_i128)v;
}
static long double fz_i128_to_f128(fz_i128 v) { return (long double)v; }
static FzString *fz_concat_sf128(FzString *a, long double b) { FzString *x = fz_str_of_f128(b); FzString *r = fz_concat_ss(a, x); fz_str_free(x); return r; }
static FzString *fz_concat_f128s(long double a, FzString *b) { FzString *x = fz_str_of_f128(a); FzString *r = fz_concat_ss(x, b); fz_str_free(x); return r; }


/* ---------------- int128[] ---------------- */
typedef struct FzI128Arr { int rc; fz_i128 *d; int len; int cap; } FzI128Arr;

static FzI128Arr *fz_i128arr_new(void) {
    FzI128Arr *a = (FzI128Arr *)fz_alloc(sizeof(FzI128Arr), "int128[]");
    a->cap = 4; a->len = 0;
    a->d = (fz_i128 *)fz_alloc(sizeof(fz_i128) * 4, "int128[].body");
        a->rc = 1;
    return a;
}
static void fz_i128arr_push(FzI128Arr *a, fz_i128 v) {
    if (a->len == a->cap) { a->cap *= 2; a->d = (fz_i128 *)fz_realloc(a->d, sizeof(fz_i128) * (size_t)a->cap); }
    a->d[a->len++] = v;
}
static fz_i128 fz_i128arr_pop(FzI128Arr *a) {
    if (a->len == 0) fz_panic("pop() from an empty int128[]", "?", 0);
    return a->d[--a->len];
}
static void fz_i128arr_free(FzI128Arr *a) {
    if (!a) return;   /* refcounted: only the last owner frees */
    if (__atomic_sub_fetch(&a->rc, 1, __ATOMIC_ACQ_REL) > 0) return;
    fz_i128 *d = a->d;
    if (!fz_release(a)) return;   /* already freed: a no-op */
    fz_release(d);
}
static void fz_i128arr_insert(FzI128Arr *a, int i, fz_i128 v, const char *f, int ln) {
    if (i < 0 || i > a->len) {
        char b[128]; snprintf(b, sizeof b, "insert index %d out of bounds for length %d", i, a->len);
        fz_panic(b, f, ln);
    }
    if (a->len == a->cap) { a->cap *= 2; a->d = (fz_i128 *)fz_realloc(a->d, sizeof(fz_i128) * (size_t)a->cap); }
    for (int j = a->len; j > i; j--) a->d[j] = a->d[j - 1];
    a->d[i] = v; a->len++;
}
static fz_i128 fz_i128arr_remove(FzI128Arr *a, int i, const char *f, int ln) {
    if (i < 0 || i >= a->len) {
        char b[128]; snprintf(b, sizeof b, "remove index %d out of bounds for length %d", i, a->len);
        fz_panic(b, f, ln);
    }
    fz_i128 v = a->d[i];
    for (int j = i; j + 1 < a->len; j++) a->d[j] = a->d[j + 1];
    a->len--; return v;
}
static void fz_i128arr_clear(FzI128Arr *a) { a->len = 0; }
static void fz_i128arr_reverse(FzI128Arr *a) {
    for (int i = 0, j = a->len - 1; i < j; i++, j--) { fz_i128 t = a->d[i]; a->d[i] = a->d[j]; a->d[j] = t; }
}
static int fz_i128arr_has(FzI128Arr *a, fz_i128 v) {
    for (int i = 0; i < a->len; i++) if (a->d[i] == v) return 1;
    return 0;
}
static int fz_i128arr_find(FzI128Arr *a, fz_i128 v) {
    for (int i = 0; i < a->len; i++) if (a->d[i] == v) return i;
    return -1;
}

static void fz_i128arr_sort(FzI128Arr *a) {
    for (int i = 1; i < a->len; i++) {
        fz_i128 v = a->d[i]; int j = i - 1;
        while (j >= 0 && a->d[j] > v) { a->d[j + 1] = a->d[j]; j--; }
        a->d[j + 1] = v;
    }
}
static fz_i128 fz_i128arr_sum(FzI128Arr *a) {
    fz_i128 s = 0;
    for (int i = 0; i < a->len; i++) s += a->d[i];
    return s;
}
static fz_i128 fz_i128arr_avg(FzI128Arr *a) {
    if (a->len == 0) return 0;
    return fz_i128arr_sum(a) / a->len;
}
static fz_i128 fz_i128arr_min(FzI128Arr *a, const char *f, int ln) {
    if (a->len == 0) fz_panic("min() of an empty int128[]", f, ln);
    fz_i128 m = a->d[0];
    for (int i = 1; i < a->len; i++) if (a->d[i] < m) m = a->d[i];
    return m;
}
static fz_i128 fz_i128arr_max(FzI128Arr *a, const char *f, int ln) {
    if (a->len == 0) fz_panic("max() of an empty int128[]", f, ln);
    fz_i128 m = a->d[0];
    for (int i = 1; i < a->len; i++) if (a->d[i] > m) m = a->d[i];
    return m;
}
static fz_i128 fz_i128arr_first(FzI128Arr *a, const char *f, int ln) { return a->d[fz_check_index(0, a->len, f, ln)]; }
static fz_i128 fz_i128arr_last(FzI128Arr *a, const char *f, int ln) { return a->d[fz_check_index(a->len - 1, a->len, f, ln)]; }
static int fz_i128arr_count(FzI128Arr *a, fz_i128 v) { int c = 0; for (int i = 0; i < a->len; i++) if (a->d[i] == v) c++; return c; }
static FzI128Arr *fz_i128arr_slice(FzI128Arr *a, int lo, int hi, const char *f, int ln) {
    if (lo < 0 || hi > a->len || lo > hi) fz_panic("slice() out of bounds", f, ln);
    FzI128Arr *r = fz_i128arr_new();
    for (int i = lo; i < hi; i++) fz_i128arr_push(r, a->d[i]);
    return r;
}
static FzI128Arr *fz_i128arr_concat(FzI128Arr *a, FzI128Arr *b) {
    FzI128Arr *r = fz_i128arr_new();
    for (int i = 0; i < a->len; i++) fz_i128arr_push(r, a->d[i]);
    for (int i = 0; i < b->len; i++) fz_i128arr_push(r, b->d[i]);
    return r;
}
static FzI128Arr *fz_i128arr_copy(FzI128Arr *a) {
    FzI128Arr *r = fz_i128arr_new();
    for (int i = 0; i < a->len; i++) fz_i128arr_push(r, a->d[i]);
    return r;
}
static void fz_i128arr_fill(FzI128Arr *a, fz_i128 v) { for (int i = 0; i < a->len; i++) a->d[i] = v; }
static FzI128Arr *fz_i128arr_unique(FzI128Arr *a) {
    FzI128Arr *r = fz_i128arr_new();
    for (int i = 0; i < a->len; i++) if (!fz_i128arr_has(r, a->d[i])) fz_i128arr_push(r, a->d[i]);
    return r;
}
static int fz_i128arr_bsearch(FzI128Arr *a, fz_i128 v) {
    int lo = 0, hi = a->len - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (a->d[mid] == v) return mid;
        if (a->d[mid] < v) lo = mid + 1; else hi = mid - 1;
    }
    return -1;
}
static void fz_i128arr_freeelem(void *p) { fz_i128arr_free((FzI128Arr *)p); }

/* ---------------- float128[] ---------------- */
typedef struct FzF128Arr { int rc; long double *d; int len; int cap; } FzF128Arr;

static FzF128Arr *fz_f128arr_new(void) {
    FzF128Arr *a = (FzF128Arr *)fz_alloc(sizeof(FzF128Arr), "float128[]");
    a->cap = 4; a->len = 0;
    a->d = (long double *)fz_alloc(sizeof(long double) * 4, "float128[].body");
        a->rc = 1;
    return a;
}
static void fz_f128arr_push(FzF128Arr *a, long double v) {
    if (a->len == a->cap) { a->cap *= 2; a->d = (long double *)fz_realloc(a->d, sizeof(long double) * (size_t)a->cap); }
    a->d[a->len++] = v;
}
static long double fz_f128arr_pop(FzF128Arr *a) {
    if (a->len == 0) fz_panic("pop() from an empty float128[]", "?", 0);
    return a->d[--a->len];
}
static void fz_f128arr_free(FzF128Arr *a) {
    if (!a) return;   /* refcounted: only the last owner frees */
    if (__atomic_sub_fetch(&a->rc, 1, __ATOMIC_ACQ_REL) > 0) return;
    long double *d = a->d;
    if (!fz_release(a)) return;   /* already freed: a no-op */
    fz_release(d);
}
static void fz_f128arr_insert(FzF128Arr *a, int i, long double v, const char *f, int ln) {
    if (i < 0 || i > a->len) {
        char b[128]; snprintf(b, sizeof b, "insert index %d out of bounds for length %d", i, a->len);
        fz_panic(b, f, ln);
    }
    if (a->len == a->cap) { a->cap *= 2; a->d = (long double *)fz_realloc(a->d, sizeof(long double) * (size_t)a->cap); }
    for (int j = a->len; j > i; j--) a->d[j] = a->d[j - 1];
    a->d[i] = v; a->len++;
}
static long double fz_f128arr_remove(FzF128Arr *a, int i, const char *f, int ln) {
    if (i < 0 || i >= a->len) {
        char b[128]; snprintf(b, sizeof b, "remove index %d out of bounds for length %d", i, a->len);
        fz_panic(b, f, ln);
    }
    long double v = a->d[i];
    for (int j = i; j + 1 < a->len; j++) a->d[j] = a->d[j + 1];
    a->len--; return v;
}
static void fz_f128arr_clear(FzF128Arr *a) { a->len = 0; }
static void fz_f128arr_reverse(FzF128Arr *a) {
    for (int i = 0, j = a->len - 1; i < j; i++, j--) { long double t = a->d[i]; a->d[i] = a->d[j]; a->d[j] = t; }
}
static int fz_f128arr_has(FzF128Arr *a, long double v) {
    for (int i = 0; i < a->len; i++) if (a->d[i] == v) return 1;
    return 0;
}
static int fz_f128arr_find(FzF128Arr *a, long double v) {
    for (int i = 0; i < a->len; i++) if (a->d[i] == v) return i;
    return -1;
}

static void fz_f128arr_sort(FzF128Arr *a) {
    for (int i = 1; i < a->len; i++) {
        long double v = a->d[i]; int j = i - 1;
        while (j >= 0 && a->d[j] > v) { a->d[j + 1] = a->d[j]; j--; }
        a->d[j + 1] = v;
    }
}
static long double fz_f128arr_sum(FzF128Arr *a) {
    long double s = 0;
    for (int i = 0; i < a->len; i++) s += a->d[i];
    return s;
}
static long double fz_f128arr_avg(FzF128Arr *a) {
    if (a->len == 0) return 0;
    return fz_f128arr_sum(a) / a->len;
}
static long double fz_f128arr_min(FzF128Arr *a, const char *f, int ln) {
    if (a->len == 0) fz_panic("min() of an empty float128[]", f, ln);
    long double m = a->d[0];
    for (int i = 1; i < a->len; i++) if (a->d[i] < m) m = a->d[i];
    return m;
}
static long double fz_f128arr_max(FzF128Arr *a, const char *f, int ln) {
    if (a->len == 0) fz_panic("max() of an empty float128[]", f, ln);
    long double m = a->d[0];
    for (int i = 1; i < a->len; i++) if (a->d[i] > m) m = a->d[i];
    return m;
}
static long double fz_f128arr_first(FzF128Arr *a, const char *f, int ln) { return a->d[fz_check_index(0, a->len, f, ln)]; }
static long double fz_f128arr_last(FzF128Arr *a, const char *f, int ln) { return a->d[fz_check_index(a->len - 1, a->len, f, ln)]; }
static int fz_f128arr_count(FzF128Arr *a, long double v) { int c = 0; for (int i = 0; i < a->len; i++) if (a->d[i] == v) c++; return c; }
static FzF128Arr *fz_f128arr_slice(FzF128Arr *a, int lo, int hi, const char *f, int ln) {
    if (lo < 0 || hi > a->len || lo > hi) fz_panic("slice() out of bounds", f, ln);
    FzF128Arr *r = fz_f128arr_new();
    for (int i = lo; i < hi; i++) fz_f128arr_push(r, a->d[i]);
    return r;
}
static FzF128Arr *fz_f128arr_concat(FzF128Arr *a, FzF128Arr *b) {
    FzF128Arr *r = fz_f128arr_new();
    for (int i = 0; i < a->len; i++) fz_f128arr_push(r, a->d[i]);
    for (int i = 0; i < b->len; i++) fz_f128arr_push(r, b->d[i]);
    return r;
}
static FzF128Arr *fz_f128arr_copy(FzF128Arr *a) {
    FzF128Arr *r = fz_f128arr_new();
    for (int i = 0; i < a->len; i++) fz_f128arr_push(r, a->d[i]);
    return r;
}
static void fz_f128arr_fill(FzF128Arr *a, long double v) { for (int i = 0; i < a->len; i++) a->d[i] = v; }
static FzF128Arr *fz_f128arr_unique(FzF128Arr *a) {
    FzF128Arr *r = fz_f128arr_new();
    for (int i = 0; i < a->len; i++) if (!fz_f128arr_has(r, a->d[i])) fz_f128arr_push(r, a->d[i]);
    return r;
}
static int fz_f128arr_bsearch(FzF128Arr *a, long double v) {
    int lo = 0, hi = a->len - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (a->d[mid] == v) return mid;
        if (a->d[mid] < v) lo = mid + 1; else hi = mid - 1;
    }
    return -1;
}
static void fz_f128arr_freeelem(void *p) { fz_f128arr_free((FzF128Arr *)p); }

/* fail(s) with an FzString: copy out len bytes so a string with no trailing
   NUL cannot run past the end of the message buffer. */
static void fz_throw_str(FzString *s, const char *file, int line) {
    char b[512];
    int n = s ? s->len : 0;
    if (n > (int)sizeof b - 1) n = (int)sizeof b - 1;
    if (n > 0) memcpy(b, s->data, (size_t)n);
    b[n < 0 ? 0 : n] = 0;
    fz_throw(b, file, line);
}


static fz_i128 fz_i128div(fz_i128 a, fz_i128 b, const char *f, int ln) {
    if (b == 0) fz_panic("division by zero", f, ln);
    return a / b;
}
static fz_i128 fz_i128mod(fz_i128 a, fz_i128 b, const char *f, int ln) {
    if (b == 0) fz_panic("modulo by zero", f, ln);
    return a % b;
}
static long double fz_f128div(long double a, long double b, const char *f, int ln) {
    if (b == 0.0L) fz_panic("division by zero", f, ln);
    return a / b;
}

static double fz_str_to_float(FzString *s, const char *f, int ln) {
    if (!s || s->len == 0) fz_panic("cannot read a float from an empty string", f, ln);
    char b[128]; int n = s->len < 127 ? s->len : 127;
    memcpy(b, s->data, (size_t)n); b[n] = 0;
    char *end = NULL;
    double v = strtod(b, &end);
    if (end == b || (end && *end != 0))
        fz_panic("that string is not a number", f, ln);
    return v;
}


/* ---------------- unsigned arrays ----------------
   uint[], uint64[] and uint128[]: the same shape as int64[] above,
   with an unsigned element. Generated from it by hand, so keep the
   three in step if you touch the int64 one. */
typedef struct FzU32Arr { int rc; unsigned int *d; int len; int cap; } FzU32Arr;

static FzU32Arr *fz_u32arr_new(void) {
    FzU32Arr *a = (FzU32Arr *)fz_alloc(sizeof(FzU32Arr), "uint[]");
    a->cap = 4; a->len = 0;
    a->d = (unsigned int *)fz_alloc(sizeof(unsigned int) * 4, "uint[].body");
        a->rc = 1;
    return a;
}
static void fz_u32arr_push(FzU32Arr *a, unsigned int v) {
    if (a->len == a->cap) { a->cap *= 2; a->d = (unsigned int *)fz_realloc(a->d, sizeof(unsigned int) * (size_t)a->cap); }
    a->d[a->len++] = v;
}
static unsigned int fz_u32arr_pop(FzU32Arr *a) {
    if (a->len == 0) fz_panic("pop() from an empty uint[]", "?", 0);
    return a->d[--a->len];
}
static void fz_u32arr_free(FzU32Arr *a) {
    if (!a) return;   /* refcounted: only the last owner frees */
    if (__atomic_sub_fetch(&a->rc, 1, __ATOMIC_ACQ_REL) > 0) return;
    unsigned int *d = a->d;
    if (!fz_release(a)) return;   /* already freed: a no-op */
    fz_release(d);
}
static void fz_u32arr_insert(FzU32Arr *a, int i, unsigned int v, const char *f, int ln) {
    if (i < 0 || i > a->len) {
        char b[128]; snprintf(b, sizeof b, "insert index %d out of bounds for length %d", i, a->len);
        fz_panic(b, f, ln);
    }
    if (a->len == a->cap) { a->cap *= 2; a->d = (unsigned int *)fz_realloc(a->d, sizeof(unsigned int) * (size_t)a->cap); }
    for (int j = a->len; j > i; j--) a->d[j] = a->d[j - 1];
    a->d[i] = v; a->len++;
}
static unsigned int fz_u32arr_remove(FzU32Arr *a, int i, const char *f, int ln) {
    if (i < 0 || i >= a->len) {
        char b[128]; snprintf(b, sizeof b, "remove index %d out of bounds for length %d", i, a->len);
        fz_panic(b, f, ln);
    }
    unsigned int v = a->d[i];
    for (int j = i; j + 1 < a->len; j++) a->d[j] = a->d[j + 1];
    a->len--; return v;
}
static void fz_u32arr_clear(FzU32Arr *a) { a->len = 0; }
static void fz_u32arr_reverse(FzU32Arr *a) {
    for (int i = 0, j = a->len - 1; i < j; i++, j--) { unsigned int t = a->d[i]; a->d[i] = a->d[j]; a->d[j] = t; }
}
static int fz_u32arr_has(FzU32Arr *a, unsigned int v) {
    for (int i = 0; i < a->len; i++) if (a->d[i] == v) return 1;
    return 0;
}
static int fz_u32arr_find(FzU32Arr *a, unsigned int v) {
    for (int i = 0; i < a->len; i++) if (a->d[i] == v) return i;
    return -1;
}
static void fz_u32arr_sort(FzU32Arr *a) {
    for (int i = 1; i < a->len; i++) {
        unsigned int v = a->d[i]; int j = i - 1;
        while (j >= 0 && a->d[j] > v) { a->d[j + 1] = a->d[j]; j--; }
        a->d[j + 1] = v;
    }
}
static unsigned int fz_u32arr_sum(FzU32Arr *a) {
    unsigned int s = 0;
    for (int i = 0; i < a->len; i++) s += a->d[i];
    return s;
}
static unsigned int fz_u32arr_avg(FzU32Arr *a) {
    if (a->len == 0) return 0;
    return fz_u32arr_sum(a) / a->len;
}
static unsigned int fz_u32arr_min(FzU32Arr *a, const char *file, int line) {
    if (a->len == 0) { fprintf(stderr, "fz: %s:%d: error: min of an empty array\n", file, line); exit(1); }
    unsigned int m = a->d[0];
    for (int i = 1; i < a->len; i++) if (a->d[i] < m) m = a->d[i];
    return m;
}
static unsigned int fz_u32arr_max(FzU32Arr *a, const char *file, int line) {
    if (a->len == 0) { fprintf(stderr, "fz: %s:%d: error: max of an empty array\n", file, line); exit(1); }
    unsigned int m = a->d[0];
    for (int i = 1; i < a->len; i++) if (a->d[i] > m) m = a->d[i];
    return m;
}
static unsigned int fz_u32arr_first(FzU32Arr *a, const char *f, int ln) { return a->d[fz_check_index(0, a->len, f, ln)]; }
static unsigned int fz_u32arr_last(FzU32Arr *a, const char *f, int ln) { return a->d[fz_check_index(a->len - 1, a->len, f, ln)]; }
static int fz_u32arr_count(FzU32Arr *a, unsigned int v) { int c = 0; for (int i = 0; i < a->len; i++) if (a->d[i] == v) c++; return c; }
static FzU32Arr *fz_u32arr_slice(FzU32Arr *a, int lo, int hi, const char *f, int ln) {
    fz_check_index(lo, a->len + 1, f, ln);
    fz_check_index(hi, a->len + 1, f, ln);
    if (hi < lo) fz_panic("slice end is before its start", f, ln);
    FzU32Arr *r = fz_u32arr_new();
    for (int i = lo; i < hi; i++) fz_u32arr_push(r, a->d[i]);
    return r;
}
static FzU32Arr *fz_u32arr_concat(FzU32Arr *a, FzU32Arr *b) {
    FzU32Arr *r = fz_u32arr_new();
    for (int i = 0; i < a->len; i++) fz_u32arr_push(r, a->d[i]);
    for (int i = 0; i < b->len; i++) fz_u32arr_push(r, b->d[i]);
    return r;
}
static FzU32Arr *fz_u32arr_copy(FzU32Arr *a) {
    FzU32Arr *r = fz_u32arr_new();
    for (int i = 0; i < a->len; i++) fz_u32arr_push(r, a->d[i]);
    return r;
}
static void fz_u32arr_fill(FzU32Arr *a, unsigned int v) { for (int i = 0; i < a->len; i++) a->d[i] = v; }
static FzU32Arr *fz_u32arr_unique(FzU32Arr *a) {
    FzU32Arr *r = fz_u32arr_new();
    for (int i = 0; i < a->len; i++) if (!fz_u32arr_has(r, a->d[i])) fz_u32arr_push(r, a->d[i]);
    return r;
}
static void fz_u32arr_shuffle(FzU32Arr *a) {
    for (int i = a->len - 1; i > 0; i--) {
        int j = fz_random(0, i + 1);
        unsigned int t = a->d[i]; a->d[i] = a->d[j]; a->d[j] = t;
    }
}
static int fz_u32arr_bsearch(FzU32Arr *a, unsigned int v) {
    int lo = 0, hi = a->len - 1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (a->d[mid] == v) return mid;
        if (a->d[mid] < v) lo = mid + 1; else hi = mid - 1;
    }
    return -(lo + 1);
}
static void fz_u32arr_freeelem(void *p) { fz_u32arr_free((FzU32Arr *)p); }
static FzU32Arr *fz_u32arr_share(FzU32Arr *a) { if (a) __atomic_add_fetch(&a->rc, 1, __ATOMIC_RELAXED); return a; }
static FzU32Arr *fz_u32arr_cow(FzU32Arr *a) {
    if (!a || __atomic_load_n(&a->rc, __ATOMIC_RELAXED) == 1) return a;
    FzU32Arr *c = fz_u32arr_copy(a);
    fz_u32arr_free(a);
    return c;
}

typedef struct FzU64Arr { int rc; unsigned long long *d; int len; int cap; } FzU64Arr;

static FzU64Arr *fz_u64arr_new(void) {
    FzU64Arr *a = (FzU64Arr *)fz_alloc(sizeof(FzU64Arr), "uint64[]");
    a->cap = 4; a->len = 0;
    a->d = (unsigned long long *)fz_alloc(sizeof(unsigned long long) * 4, "uint64[].body");
        a->rc = 1;
    return a;
}
static void fz_u64arr_push(FzU64Arr *a, unsigned long long v) {
    if (a->len == a->cap) { a->cap *= 2; a->d = (unsigned long long *)fz_realloc(a->d, sizeof(unsigned long long) * (size_t)a->cap); }
    a->d[a->len++] = v;
}
static unsigned long long fz_u64arr_pop(FzU64Arr *a) {
    if (a->len == 0) fz_panic("pop() from an empty uint64[]", "?", 0);
    return a->d[--a->len];
}
static void fz_u64arr_free(FzU64Arr *a) {
    if (!a) return;   /* refcounted: only the last owner frees */
    if (__atomic_sub_fetch(&a->rc, 1, __ATOMIC_ACQ_REL) > 0) return;
    unsigned long long *d = a->d;
    if (!fz_release(a)) return;   /* already freed: a no-op */
    fz_release(d);
}
static void fz_u64arr_insert(FzU64Arr *a, int i, unsigned long long v, const char *f, int ln) {
    if (i < 0 || i > a->len) {
        char b[128]; snprintf(b, sizeof b, "insert index %d out of bounds for length %d", i, a->len);
        fz_panic(b, f, ln);
    }
    if (a->len == a->cap) { a->cap *= 2; a->d = (unsigned long long *)fz_realloc(a->d, sizeof(unsigned long long) * (size_t)a->cap); }
    for (int j = a->len; j > i; j--) a->d[j] = a->d[j - 1];
    a->d[i] = v; a->len++;
}
static unsigned long long fz_u64arr_remove(FzU64Arr *a, int i, const char *f, int ln) {
    if (i < 0 || i >= a->len) {
        char b[128]; snprintf(b, sizeof b, "remove index %d out of bounds for length %d", i, a->len);
        fz_panic(b, f, ln);
    }
    unsigned long long v = a->d[i];
    for (int j = i; j + 1 < a->len; j++) a->d[j] = a->d[j + 1];
    a->len--; return v;
}
static void fz_u64arr_clear(FzU64Arr *a) { a->len = 0; }
static void fz_u64arr_reverse(FzU64Arr *a) {
    for (int i = 0, j = a->len - 1; i < j; i++, j--) { unsigned long long t = a->d[i]; a->d[i] = a->d[j]; a->d[j] = t; }
}
static int fz_u64arr_has(FzU64Arr *a, unsigned long long v) {
    for (int i = 0; i < a->len; i++) if (a->d[i] == v) return 1;
    return 0;
}
static int fz_u64arr_find(FzU64Arr *a, unsigned long long v) {
    for (int i = 0; i < a->len; i++) if (a->d[i] == v) return i;
    return -1;
}
static void fz_u64arr_sort(FzU64Arr *a) {
    for (int i = 1; i < a->len; i++) {
        unsigned long long v = a->d[i]; int j = i - 1;
        while (j >= 0 && a->d[j] > v) { a->d[j + 1] = a->d[j]; j--; }
        a->d[j + 1] = v;
    }
}
static unsigned long long fz_u64arr_sum(FzU64Arr *a) {
    unsigned long long s = 0;
    for (int i = 0; i < a->len; i++) s += a->d[i];
    return s;
}
static unsigned long long fz_u64arr_avg(FzU64Arr *a) {
    if (a->len == 0) return 0;
    return fz_u64arr_sum(a) / a->len;
}
static unsigned long long fz_u64arr_min(FzU64Arr *a, const char *file, int line) {
    if (a->len == 0) { fprintf(stderr, "fz: %s:%d: error: min of an empty array\n", file, line); exit(1); }
    unsigned long long m = a->d[0];
    for (int i = 1; i < a->len; i++) if (a->d[i] < m) m = a->d[i];
    return m;
}
static unsigned long long fz_u64arr_max(FzU64Arr *a, const char *file, int line) {
    if (a->len == 0) { fprintf(stderr, "fz: %s:%d: error: max of an empty array\n", file, line); exit(1); }
    unsigned long long m = a->d[0];
    for (int i = 1; i < a->len; i++) if (a->d[i] > m) m = a->d[i];
    return m;
}
static unsigned long long fz_u64arr_first(FzU64Arr *a, const char *f, int ln) { return a->d[fz_check_index(0, a->len, f, ln)]; }
static unsigned long long fz_u64arr_last(FzU64Arr *a, const char *f, int ln) { return a->d[fz_check_index(a->len - 1, a->len, f, ln)]; }
static int fz_u64arr_count(FzU64Arr *a, unsigned long long v) { int c = 0; for (int i = 0; i < a->len; i++) if (a->d[i] == v) c++; return c; }
static FzU64Arr *fz_u64arr_slice(FzU64Arr *a, int lo, int hi, const char *f, int ln) {
    fz_check_index(lo, a->len + 1, f, ln);
    fz_check_index(hi, a->len + 1, f, ln);
    if (hi < lo) fz_panic("slice end is before its start", f, ln);
    FzU64Arr *r = fz_u64arr_new();
    for (int i = lo; i < hi; i++) fz_u64arr_push(r, a->d[i]);
    return r;
}
static FzU64Arr *fz_u64arr_concat(FzU64Arr *a, FzU64Arr *b) {
    FzU64Arr *r = fz_u64arr_new();
    for (int i = 0; i < a->len; i++) fz_u64arr_push(r, a->d[i]);
    for (int i = 0; i < b->len; i++) fz_u64arr_push(r, b->d[i]);
    return r;
}
static FzU64Arr *fz_u64arr_copy(FzU64Arr *a) {
    FzU64Arr *r = fz_u64arr_new();
    for (int i = 0; i < a->len; i++) fz_u64arr_push(r, a->d[i]);
    return r;
}
static void fz_u64arr_fill(FzU64Arr *a, unsigned long long v) { for (int i = 0; i < a->len; i++) a->d[i] = v; }
static FzU64Arr *fz_u64arr_unique(FzU64Arr *a) {
    FzU64Arr *r = fz_u64arr_new();
    for (int i = 0; i < a->len; i++) if (!fz_u64arr_has(r, a->d[i])) fz_u64arr_push(r, a->d[i]);
    return r;
}
static void fz_u64arr_shuffle(FzU64Arr *a) {
    for (int i = a->len - 1; i > 0; i--) {
        int j = fz_random(0, i + 1);
        unsigned long long t = a->d[i]; a->d[i] = a->d[j]; a->d[j] = t;
    }
}
static int fz_u64arr_bsearch(FzU64Arr *a, unsigned long long v) {
    int lo = 0, hi = a->len - 1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (a->d[mid] == v) return mid;
        if (a->d[mid] < v) lo = mid + 1; else hi = mid - 1;
    }
    return -(lo + 1);
}
static void fz_u64arr_freeelem(void *p) { fz_u64arr_free((FzU64Arr *)p); }
static FzU64Arr *fz_u64arr_share(FzU64Arr *a) { if (a) __atomic_add_fetch(&a->rc, 1, __ATOMIC_RELAXED); return a; }
static FzU64Arr *fz_u64arr_cow(FzU64Arr *a) {
    if (!a || __atomic_load_n(&a->rc, __ATOMIC_RELAXED) == 1) return a;
    FzU64Arr *c = fz_u64arr_copy(a);
    fz_u64arr_free(a);
    return c;
}

typedef struct FzU128Arr { int rc; fz_u128 *d; int len; int cap; } FzU128Arr;

static FzU128Arr *fz_u128arr_new(void) {
    FzU128Arr *a = (FzU128Arr *)fz_alloc(sizeof(FzU128Arr), "uint128[]");
    a->cap = 4; a->len = 0;
    a->d = (fz_u128 *)fz_alloc(sizeof(fz_u128) * 4, "uint128[].body");
        a->rc = 1;
    return a;
}
static void fz_u128arr_push(FzU128Arr *a, fz_u128 v) {
    if (a->len == a->cap) { a->cap *= 2; a->d = (fz_u128 *)fz_realloc(a->d, sizeof(fz_u128) * (size_t)a->cap); }
    a->d[a->len++] = v;
}
static fz_u128 fz_u128arr_pop(FzU128Arr *a) {
    if (a->len == 0) fz_panic("pop() from an empty uint128[]", "?", 0);
    return a->d[--a->len];
}
static void fz_u128arr_free(FzU128Arr *a) {
    if (!a) return;   /* refcounted: only the last owner frees */
    if (__atomic_sub_fetch(&a->rc, 1, __ATOMIC_ACQ_REL) > 0) return;
    fz_u128 *d = a->d;
    if (!fz_release(a)) return;   /* already freed: a no-op */
    fz_release(d);
}
static void fz_u128arr_insert(FzU128Arr *a, int i, fz_u128 v, const char *f, int ln) {
    if (i < 0 || i > a->len) {
        char b[128]; snprintf(b, sizeof b, "insert index %d out of bounds for length %d", i, a->len);
        fz_panic(b, f, ln);
    }
    if (a->len == a->cap) { a->cap *= 2; a->d = (fz_u128 *)fz_realloc(a->d, sizeof(fz_u128) * (size_t)a->cap); }
    for (int j = a->len; j > i; j--) a->d[j] = a->d[j - 1];
    a->d[i] = v; a->len++;
}
static fz_u128 fz_u128arr_remove(FzU128Arr *a, int i, const char *f, int ln) {
    if (i < 0 || i >= a->len) {
        char b[128]; snprintf(b, sizeof b, "remove index %d out of bounds for length %d", i, a->len);
        fz_panic(b, f, ln);
    }
    fz_u128 v = a->d[i];
    for (int j = i; j + 1 < a->len; j++) a->d[j] = a->d[j + 1];
    a->len--; return v;
}
static void fz_u128arr_clear(FzU128Arr *a) { a->len = 0; }
static void fz_u128arr_reverse(FzU128Arr *a) {
    for (int i = 0, j = a->len - 1; i < j; i++, j--) { fz_u128 t = a->d[i]; a->d[i] = a->d[j]; a->d[j] = t; }
}
static int fz_u128arr_has(FzU128Arr *a, fz_u128 v) {
    for (int i = 0; i < a->len; i++) if (a->d[i] == v) return 1;
    return 0;
}
static int fz_u128arr_find(FzU128Arr *a, fz_u128 v) {
    for (int i = 0; i < a->len; i++) if (a->d[i] == v) return i;
    return -1;
}
static void fz_u128arr_sort(FzU128Arr *a) {
    for (int i = 1; i < a->len; i++) {
        fz_u128 v = a->d[i]; int j = i - 1;
        while (j >= 0 && a->d[j] > v) { a->d[j + 1] = a->d[j]; j--; }
        a->d[j + 1] = v;
    }
}
static fz_u128 fz_u128arr_sum(FzU128Arr *a) {
    fz_u128 s = 0;
    for (int i = 0; i < a->len; i++) s += a->d[i];
    return s;
}
static fz_u128 fz_u128arr_avg(FzU128Arr *a) {
    if (a->len == 0) return 0;
    return fz_u128arr_sum(a) / a->len;
}
static fz_u128 fz_u128arr_min(FzU128Arr *a, const char *file, int line) {
    if (a->len == 0) { fprintf(stderr, "fz: %s:%d: error: min of an empty array\n", file, line); exit(1); }
    fz_u128 m = a->d[0];
    for (int i = 1; i < a->len; i++) if (a->d[i] < m) m = a->d[i];
    return m;
}
static fz_u128 fz_u128arr_max(FzU128Arr *a, const char *file, int line) {
    if (a->len == 0) { fprintf(stderr, "fz: %s:%d: error: max of an empty array\n", file, line); exit(1); }
    fz_u128 m = a->d[0];
    for (int i = 1; i < a->len; i++) if (a->d[i] > m) m = a->d[i];
    return m;
}
static fz_u128 fz_u128arr_first(FzU128Arr *a, const char *f, int ln) { return a->d[fz_check_index(0, a->len, f, ln)]; }
static fz_u128 fz_u128arr_last(FzU128Arr *a, const char *f, int ln) { return a->d[fz_check_index(a->len - 1, a->len, f, ln)]; }
static int fz_u128arr_count(FzU128Arr *a, fz_u128 v) { int c = 0; for (int i = 0; i < a->len; i++) if (a->d[i] == v) c++; return c; }
static FzU128Arr *fz_u128arr_slice(FzU128Arr *a, int lo, int hi, const char *f, int ln) {
    fz_check_index(lo, a->len + 1, f, ln);
    fz_check_index(hi, a->len + 1, f, ln);
    if (hi < lo) fz_panic("slice end is before its start", f, ln);
    FzU128Arr *r = fz_u128arr_new();
    for (int i = lo; i < hi; i++) fz_u128arr_push(r, a->d[i]);
    return r;
}
static FzU128Arr *fz_u128arr_concat(FzU128Arr *a, FzU128Arr *b) {
    FzU128Arr *r = fz_u128arr_new();
    for (int i = 0; i < a->len; i++) fz_u128arr_push(r, a->d[i]);
    for (int i = 0; i < b->len; i++) fz_u128arr_push(r, b->d[i]);
    return r;
}
static FzU128Arr *fz_u128arr_copy(FzU128Arr *a) {
    FzU128Arr *r = fz_u128arr_new();
    for (int i = 0; i < a->len; i++) fz_u128arr_push(r, a->d[i]);
    return r;
}
static void fz_u128arr_fill(FzU128Arr *a, fz_u128 v) { for (int i = 0; i < a->len; i++) a->d[i] = v; }
static FzU128Arr *fz_u128arr_unique(FzU128Arr *a) {
    FzU128Arr *r = fz_u128arr_new();
    for (int i = 0; i < a->len; i++) if (!fz_u128arr_has(r, a->d[i])) fz_u128arr_push(r, a->d[i]);
    return r;
}
static void fz_u128arr_shuffle(FzU128Arr *a) {
    for (int i = a->len - 1; i > 0; i--) {
        int j = fz_random(0, i + 1);
        fz_u128 t = a->d[i]; a->d[i] = a->d[j]; a->d[j] = t;
    }
}
static int fz_u128arr_bsearch(FzU128Arr *a, fz_u128 v) {
    int lo = 0, hi = a->len - 1;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (a->d[mid] == v) return mid;
        if (a->d[mid] < v) lo = mid + 1; else hi = mid - 1;
    }
    return -(lo + 1);
}
static void fz_u128arr_freeelem(void *p) { fz_u128arr_free((FzU128Arr *)p); }
static FzU128Arr *fz_u128arr_share(FzU128Arr *a) { if (a) __atomic_add_fetch(&a->rc, 1, __ATOMIC_RELAXED); return a; }
static FzU128Arr *fz_u128arr_cow(FzU128Arr *a) {
    if (!a || __atomic_load_n(&a->rc, __ATOMIC_RELAXED) == 1) return a;
    FzU128Arr *c = fz_u128arr_copy(a);
    fz_u128arr_free(a);
    return c;
}

/* ---------------- unsigned integers ----------------
   uint is 32 bits (unsigned int), uint64 is 64 (unsigned long long), uint128
   is fz_u128. No sign bit: `>>` shifts zeros in at the top, / is a plain
   unsigned divide, and none of them converts to or from a signed integer on
   its own - the compiler asks for to_int64(x) or to_uint64(x). */
static void fz_print_uint(unsigned int v) { printf("%u", v); }
static void fz_println_uint(unsigned int v) { printf("%u\n", v); }
static FzString *fz_str_of_uint(unsigned int v) {
    char b[16]; int n = snprintf(b, sizeof b, "%u", v);
    return fz_str_new(b, n);
}
static void fz_print_uint64(unsigned long long v) { printf("%llu", v); }
static void fz_println_uint64(unsigned long long v) { printf("%llu\n", v); }
static FzString *fz_str_of_uint64(unsigned long long v) {
    char b[32]; int n = snprintf(b, sizeof b, "%llu", v);
    return fz_str_new(b, n);
}
static int fz_u128_digits(fz_u128 v, char *out) {
    char tmp[48]; int n = 0;
    if (v == 0) { out[0] = '0'; return 1; }
    while (v > 0) { tmp[n++] = (char)('0' + (int)(v % 10)); v /= 10; }
    for (int i = 0; i < n; i++) out[i] = tmp[n - 1 - i];
    return n;
}
static FzString *fz_str_of_u128(fz_u128 v) {
    char b[48]; int n = fz_u128_digits(v, b);
    return fz_str_new(b, n);
}
static void fz_print_u128(fz_u128 v) {
    char b[48]; int n = fz_u128_digits(v, b);
    fwrite(b, 1, (size_t)n, stdout);
}
static void fz_println_u128(fz_u128 v) { fz_print_u128(v); fputc('\n', stdout); }

static unsigned long long fz_str_to_ull(FzString *s, const char *f, int ln) {
    if (!s || s->len == 0) fz_panic("cannot read a number from an empty string", f, ln);
    char b[128]; int n = s->len < 127 ? s->len : 127;
    memcpy(b, s->data, (size_t)n); b[n] = 0;
    char *end = NULL;
    errno = 0;
    unsigned long long v = strtoull(b, &end, 10);
    if (end == b || (end && *end != 0)) fz_panic("that string is not a number", f, ln);
    if (errno == ERANGE) fz_panic("that number does not fit in uint64", f, ln);
    return v;
}
static unsigned int fz_str_to_uint(FzString *s, const char *f, int ln) {
    unsigned long long v = fz_str_to_ull(s, f, ln);
    if (v > 4294967295ULL) fz_panic("that number does not fit in uint", f, ln);
    return (unsigned int)v;
}
static unsigned long long fz_str_to_uint64(FzString *s, const char *f, int ln) {
    return fz_str_to_ull(s, f, ln);
}
static fz_u128 fz_str_to_u128(FzString *s, const char *f, int ln) {
    if (!s || s->len == 0) fz_panic("cannot read a number from an empty string", f, ln);
    char b[128]; int n = s->len < 127 ? s->len : 127;
    memcpy(b, s->data, (size_t)n); b[n] = 0;
    fz_u128 v = 0; int any = 0;
    for (int i = 0; i < n; i++) {
        char c = b[i];
        if (c == '_' && any) continue;
        if (c < '0' || c > '9') fz_panic("that string is not a number", f, ln);
        fz_u128 nv = v * 10 + (fz_u128)(c - '0');
        if (nv < v) fz_panic("that number does not fit in uint128", f, ln);
        v = nv; any = 1;
    }
    if (!any) fz_panic("that string is not a number", f, ln);
    return v;
}

static fz_u128 fz_f128_to_u128(long double v, const char *f, int ln) {
    if (v < 0) fz_panic("a negative float cannot become a uint128", f, ln);
    if (v >= 340282366920938463463374607431768211455.0L)
        fz_panic("that float does not fit in uint128", f, ln);
    return (fz_u128)v;
}
static inline unsigned int fz_shl_u32(unsigned int a, long long b, const char *file, int line) {
    (void)file; (void)line;
    if (b < 0) b = 0;
    if (b >= 32) return 0;
    return (unsigned int)(a << (int)b);
}
static inline unsigned int fz_shr_u32(unsigned int a, long long b, const char *file, int line) {
    (void)file; (void)line;
    if (b < 0) b = 0;
    if (b >= 32) return 0;
    return (unsigned int)(a >> (int)b);
}
static inline unsigned long long fz_shl_u64(unsigned long long a, long long b, const char *file, int line) {
    (void)file; (void)line;
    if (b < 0) b = 0;
    if (b >= 64) return 0;
    return (unsigned long long)(a << (int)b);
}
static inline unsigned long long fz_shr_u64(unsigned long long a, long long b, const char *file, int line) {
    (void)file; (void)line;
    if (b < 0) b = 0;
    if (b >= 64) return 0;
    return (unsigned long long)(a >> (int)b);
}
static inline fz_u128 fz_shl_u128(fz_u128 a, long long b, const char *file, int line) {
    (void)file; (void)line;
    if (b < 0) b = 0;
    if (b >= 128) return 0;
    return (fz_u128)(a << (int)b);
}
static inline fz_u128 fz_shr_u128(fz_u128 a, long long b, const char *file, int line) {
    (void)file; (void)line;
    if (b < 0) b = 0;
    if (b >= 128) return 0;
    return (fz_u128)(a >> (int)b);
}
static unsigned int fz_u32div(unsigned int a, unsigned int b, const char *f, int ln) {
    if (b == 0) fz_panic("division by zero", f, ln);
    return a / b;
}
static unsigned int fz_u32mod(unsigned int a, unsigned int b, const char *f, int ln) {
    if (b == 0) fz_panic("modulo by zero", f, ln);
    return a % b;
}
static unsigned long long fz_u64div(unsigned long long a, unsigned long long b, const char *f, int ln) {
    if (b == 0) fz_panic("division by zero", f, ln);
    return a / b;
}
static unsigned long long fz_u64mod(unsigned long long a, unsigned long long b, const char *f, int ln) {
    if (b == 0) fz_panic("modulo by zero", f, ln);
    return a % b;
}
static fz_u128 fz_u128div(fz_u128 a, fz_u128 b, const char *f, int ln) {
    if (b == 0) fz_panic("division by zero", f, ln);
    return a / b;
}
static fz_u128 fz_u128mod(fz_u128 a, fz_u128 b, const char *f, int ln) {
    if (b == 0) fz_panic("modulo by zero", f, ln);
    return a % b;
}

static unsigned int fz_u32pow(unsigned int b, unsigned int e, const char *f, int ln) {
    (void)f; (void)ln;
    unsigned int r = 1;
    while (e-- > 0) r *= b;
    return r;
}
static unsigned long long fz_u64pow(unsigned long long b, unsigned long long e, const char *f, int ln) {
    (void)f; (void)ln;
    unsigned long long r = 1;
    while (e-- > 0) r *= b;
    return r;
}
static fz_u128 fz_u128pow(fz_u128 b, fz_u128 e, const char *f, int ln) {
    (void)f; (void)ln;
    fz_u128 r = 1;
    while (e-- > 0) r *= b;
    return r;
}

static FzString *fz_concat_su(FzString *a, unsigned int b) { FzString *x = fz_str_of_uint(b); FzString *r = fz_concat_ss(a, x); fz_str_free(x); return r; }
static FzString *fz_str_append_su(FzString *a, unsigned int b) { FzString *x = fz_str_of_uint(b); FzString *r = fz_str_append(a, x); fz_str_free(x); return r; }
static FzString *fz_concat_us(unsigned int a, FzString *b) { FzString *x = fz_str_of_uint(a); FzString *r = fz_concat_ss(x, b); fz_str_free(x); return r; }
static FzString *fz_concat_su64(FzString *a, unsigned long long b) { FzString *x = fz_str_of_uint64(b); FzString *r = fz_concat_ss(a, x); fz_str_free(x); return r; }
static FzString *fz_str_append_su64(FzString *a, unsigned long long b) { FzString *x = fz_str_of_uint64(b); FzString *r = fz_str_append(a, x); fz_str_free(x); return r; }
static FzString *fz_concat_64us(unsigned long long a, FzString *b) { FzString *x = fz_str_of_uint64(a); FzString *r = fz_concat_ss(x, b); fz_str_free(x); return r; }
static FzString *fz_concat_su128(FzString *a, fz_u128 b) { FzString *x = fz_str_of_u128(b); FzString *r = fz_concat_ss(a, x); fz_str_free(x); return r; }
static FzString *fz_str_append_su128(FzString *a, fz_u128 b) { FzString *x = fz_str_of_u128(b); FzString *r = fz_str_append(a, x); fz_str_free(x); return r; }
static FzString *fz_concat_u128s(fz_u128 a, FzString *b) { FzString *x = fz_str_of_u128(a); FzString *r = fz_concat_ss(x, b); fz_str_free(x); return r; }

/* ---------------- copy-on-write ----------------
   Arrays are reference counted. `share` hands the same buffer to a
   second owner (a horseback job, say) without duplicating it; the
   first owner to mutate calls `cow`, which clones the buffer only
   when someone else is still holding it. Reads never copy. */
static FzIntArr *fz_intarr_share(FzIntArr *a) { if (a) __atomic_add_fetch(&a->rc, 1, __ATOMIC_RELAXED); return a; }
static FzIntArr *fz_intarr_cow(FzIntArr *a) {
    if (!a || __atomic_load_n(&a->rc, __ATOMIC_RELAXED) == 1) return a;
    FzIntArr *c = fz_intarr_copy(a);
    fz_intarr_free(a);
    return c;
}
static FzBoolArr *fz_boolarr_share(FzBoolArr *a) { if (a) __atomic_add_fetch(&a->rc, 1, __ATOMIC_RELAXED); return a; }
static FzBoolArr *fz_boolarr_cow(FzBoolArr *a) {
    if (!a || __atomic_load_n(&a->rc, __ATOMIC_RELAXED) == 1) return a;
    FzBoolArr *c = fz_boolarr_copy(a);
    fz_boolarr_free(a);
    return c;
}
static FzStrArr *fz_strarr_share(FzStrArr *a) { if (a) __atomic_add_fetch(&a->rc, 1, __ATOMIC_RELAXED); return a; }
static FzStrArr *fz_strarr_cow(FzStrArr *a) {
    if (!a || __atomic_load_n(&a->rc, __ATOMIC_RELAXED) == 1) return a;
    FzStrArr *c = fz_strarr_copy(a);
    fz_strarr_free(a);
    return c;
}
static FzFloatArr *fz_floatarr_share(FzFloatArr *a) { if (a) __atomic_add_fetch(&a->rc, 1, __ATOMIC_RELAXED); return a; }
static FzFloatArr *fz_floatarr_cow(FzFloatArr *a) {
    if (!a || __atomic_load_n(&a->rc, __ATOMIC_RELAXED) == 1) return a;
    FzFloatArr *c = fz_floatarr_copy(a);
    fz_floatarr_free(a);
    return c;
}
static FzI64Arr *fz_i64arr_share(FzI64Arr *a) { if (a) __atomic_add_fetch(&a->rc, 1, __ATOMIC_RELAXED); return a; }
static FzI64Arr *fz_i64arr_cow(FzI64Arr *a) {
    if (!a || __atomic_load_n(&a->rc, __ATOMIC_RELAXED) == 1) return a;
    FzI64Arr *c = fz_i64arr_copy(a);
    fz_i64arr_free(a);
    return c;
}
static FzI128Arr *fz_i128arr_share(FzI128Arr *a) { if (a) __atomic_add_fetch(&a->rc, 1, __ATOMIC_RELAXED); return a; }
static FzI128Arr *fz_i128arr_cow(FzI128Arr *a) {
    if (!a || __atomic_load_n(&a->rc, __ATOMIC_RELAXED) == 1) return a;
    FzI128Arr *c = fz_i128arr_copy(a);
    fz_i128arr_free(a);
    return c;
}
static FzF128Arr *fz_f128arr_share(FzF128Arr *a) { if (a) __atomic_add_fetch(&a->rc, 1, __ATOMIC_RELAXED); return a; }
static FzF128Arr *fz_f128arr_cow(FzF128Arr *a) {
    if (!a || __atomic_load_n(&a->rc, __ATOMIC_RELAXED) == 1) return a;
    FzF128Arr *c = fz_f128arr_copy(a);
    fz_f128arr_free(a);
    return c;
}

/* ---------------- bytes: a mutable, owned byte buffer ---------------- */

typedef struct FzBytes { int rc; unsigned char *d; int len; int cap; } FzBytes;

/* exactly n bytes, zero-filled; cap is at least 8 so push() does not thrash */
static FzBytes *fz_bytes_alloc(int n) {
    FzBytes *b = (FzBytes *)fz_alloc(sizeof(FzBytes), "bytes");
    b->rc = 1;
    b->len = n;
    b->cap = n < 8 ? 8 : n;
    b->d = (unsigned char *)fz_alloc((size_t)b->cap, "bytes.body");
    return b;
}

static void fz_bytes_range_panic(const char *what, int i, int len,
                                 const char *file, int line) {
    char msg[192];
    snprintf(msg, sizeof msg, "%s: index %d is out of range (length %d)", what, i, len);
    fz_panic(msg, file, line);
}

static FzBytes *fz_bytes_new(int n, const char *file, int line) {
    if (n < 0) {
        char msg[160];
        snprintf(msg, sizeof msg, "bytes_new: length %d is negative", n);
        fz_panic(msg, file, line);
    }
    return fz_bytes_alloc(n);
}

static FzBytes *fz_bytes_from(const void *p, int n) {
    FzBytes *b = fz_bytes_alloc(n);
    if (n > 0 && p) memcpy(b->d, p, (size_t)n);
    return b;
}

static FzBytes *fz_bytes_of_str(FzString *s) {
    if (!s) return fz_bytes_alloc(0);
    return fz_bytes_from(s->data, s->len);
}

static FzString *fz_bytes_str(FzBytes *b) {
    if (!b) return fz_str_new("", 0);
    return fz_str_new((const char *)b->d, b->len);
}

static FzBytes *fz_bytes_copy(FzBytes *b) {
    if (!b) return NULL;
    return fz_bytes_from(b->d, b->len);
}

static FzBytes *fz_bytes_share(FzBytes *b) {
    if (b) __atomic_add_fetch(&b->rc, 1, __ATOMIC_RELAXED);
    return b;
}

static void fz_bytes_free(FzBytes *b) {
    if (!b) return;
    if (__atomic_sub_fetch(&b->rc, 1, __ATOMIC_ACQ_REL) > 0) return;
    unsigned char *d = b->d;
    if (!fz_release(b)) return;   /* already freed: a no-op */
    fz_release(d);
}

static FzBytes *fz_bytes_cow(FzBytes *b) {
    if (!b || __atomic_load_n(&b->rc, __ATOMIC_RELAXED) == 1) return b;
    FzBytes *c = fz_bytes_copy(b);
    fz_bytes_free(b);
    return c;
}

static void fz_bytes_reserve(FzBytes *b, int need) {
    if (need <= b->cap) return;
    int cap = b->cap < 8 ? 8 : b->cap;
    while (cap < need) cap *= 2;
    b->d = (unsigned char *)fz_realloc(b->d, (size_t)cap);
    memset(b->d + b->cap, 0, (size_t)(cap - b->cap));
    b->cap = cap;
}

/* set the length to n: growing zero-fills, shrinking keeps the memory */
static void fz_bytes_grow(FzBytes *b, int n) {
    if (n > b->len) {
        fz_bytes_reserve(b, n);
        memset(b->d + b->len, 0, (size_t)(n - b->len));
    }
    b->len = n;
}

static void fz_bytes_resize(FzBytes *b, int n, const char *file, int line) {
    if (n < 0) {
        char msg[160];
        snprintf(msg, sizeof msg, "resize: length %d is negative", n);
        fz_panic(msg, file, line);
    }
    fz_bytes_grow(b, n);
}

static int fz_bytes_at(FzBytes *b, int i, const char *file, int line) {
    if (i < 0 || i >= b->len) fz_bytes_range_panic("bytes", i, b->len, file, line);
    return (int)b->d[i];
}

static void fz_bytes_put(FzBytes *b, int i, int v, const char *file, int line) {
    if (i < 0 || i >= b->len) fz_bytes_range_panic("bytes", i, b->len, file, line);
    if (v < 0 || v > 255) {
        char msg[160];
        snprintf(msg, sizeof msg, "byte value %d does not fit in a byte (0 to 255)", v);
        fz_panic(msg, file, line);
    }
    b->d[i] = (unsigned char)v;
}

static void fz_bytes_push(FzBytes *b, int v, const char *file, int line) {
    if (v < 0 || v > 255) {
        char msg[160];
        snprintf(msg, sizeof msg, "push: %d does not fit in a byte (0 to 255)", v);
        fz_panic(msg, file, line);
    }
    fz_bytes_reserve(b, b->len + 1);
    b->d[b->len++] = (unsigned char)v;
}

static int fz_bytes_pop(FzBytes *b, const char *file, int line) {
    if (b->len == 0) fz_panic("pop on an empty bytes", file, line);
    return (int)b->d[--b->len];
}

static void fz_bytes_clear(FzBytes *b) { b->len = 0; }

static void fz_bytes_fill(FzBytes *b, int v, const char *file, int line) {
    if (v < 0 || v > 255) {
        char msg[160];
        snprintf(msg, sizeof msg, "fill: %d does not fit in a byte (0 to 255)", v);
        fz_panic(msg, file, line);
    }
    if (b->len) memset(b->d, v, (size_t)b->len);
}

static FzBytes *fz_bytes_slice(FzBytes *b, int lo, int hi, const char *file, int line) {
    if (lo < 0 || hi < lo || hi > b->len) {
        char msg[192];
        snprintf(msg, sizeof msg,
                 "slice(%d, %d) is out of range for a bytes of length %d",
                 lo, hi, b->len);
        fz_panic(msg, file, line);
    }
    return fz_bytes_from(b->d + lo, hi - lo);
}

static void fz_bytes_concat(FzBytes *b, FzBytes *o) {
    if (!o || o->len == 0) return;
    fz_bytes_reserve(b, b->len + o->len);
    memcpy(b->d + b->len, o->d, (size_t)o->len);
    b->len += o->len;
}

static FzBytes *fz_bytes_join(FzBytes *a, FzBytes *b) {
    FzBytes *r = fz_bytes_from(a ? a->d : (const unsigned char *)"", a ? a->len : 0);
    fz_bytes_concat(r, b);
    return r;
}

static int fz_bytes_cmp(FzBytes *a, FzBytes *b) {
    int n = a->len < b->len ? a->len : b->len;
    int c = n ? memcmp(a->d, b->d, (size_t)n) : 0;
    if (c) return c < 0 ? -1 : 1;
    if (a->len == b->len) return 0;
    return a->len < b->len ? -1 : 1;
}

static int fz_bytes_eq(FzBytes *a, FzBytes *b) {
    if (!a || !b) return a == b;
    return a->len == b->len && (a->len == 0 || memcmp(a->d, b->d, (size_t)a->len) == 0);
}

static void fz_bytes_reverse(FzBytes *b) {
    for (int i = 0, j = b->len - 1; i < j; i++, j--) {
        unsigned char t = b->d[i]; b->d[i] = b->d[j]; b->d[j] = t;
    }
}

static int fz_bytes_find(FzBytes *b, int v) {
    if (v < 0 || v > 255) return -1;
    for (int i = 0; i < b->len; i++) if (b->d[i] == (unsigned char)v) return i;
    return -1;
}

/* a printable stand-in: "b\"41 42 ff\"" - used by println() only */
static FzString *fz_bytes_show(FzBytes *b) {
    int cap = b->len * 3 + 8, n = 0;
    char *buf = (char *)fz_alloc((size_t)cap, "string.body");
    buf[n++] = 'b'; buf[n++] = '"';
    for (int i = 0; i < b->len && n < cap - 6; i++) {
        unsigned char c = b->d[i];
        if (c >= 32 && c < 127 && c != '"' && c != '\\') {
            buf[n++] = (char)c;
        } else {
            snprintf(buf + n, (size_t)(cap - n), "\\x%02x", c);
            n += 4;
        }
    }
    buf[n++] = '"';
    FzString *r = fz_str_new(buf, n);
    fz_release(buf);
    return r;
}

/* popcount over a whole buffer: needs FzBytes, so it lives down here */
static int fz_b_popcount_bytes(FzBytes *b) {
    if (!b) return 0;
    int n = 0;
    for (int i = 0; i < b->len; i++) n += fz_b_popcount32((unsigned int)b->d[i]);
    return n;
}

#endif /* FZ_RUNTIME_H */
