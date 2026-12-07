/* flowerzzz runtime — plain C, no templates, no destructors, no surprises.
   Every allocation is registered so the leak report is honest. */
#ifndef FZ_RUNTIME_H
#define FZ_RUNTIME_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- allocation registry ---------------- */

typedef struct FzAlloc { void *ptr; const char *label; struct FzAlloc *next; } FzAlloc;

static FzAlloc *fz_allocs = NULL;
static long fz_live = 0;
static long fz_total = 0;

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
    a->next = fz_allocs;
    fz_allocs = a;
    fz_live++;
    fz_total++;
    return p;
}

static void fz_untrack(void *p) {
    for (FzAlloc **pp = &fz_allocs; *pp; pp = &(*pp)->next) {
        if ((*pp)->ptr == p) {
            FzAlloc *dead = *pp;
            *pp = dead->next;
            free(dead);
            fz_live--;
            return;
        }
    }
}

static void *fz_realloc(void *p, size_t n) {
    void *q = realloc(p, n ? n : 1);
    if (!q) fz_oom();
    if (q != p) {
        for (FzAlloc *a = fz_allocs; a; a = a->next) {
            if (a->ptr == p) { a->ptr = q; break; }
        }
    }
    return q;
}

static void fz_leak_report(void) {
    fflush(stdout);
    if (fz_live == 0) return;
    fprintf(stderr, "flowerzzz: %ld leaked allocation(s) - you forgot free():\n", fz_live);
    for (FzAlloc *a = fz_allocs; a; a = a->next)
        fprintf(stderr, "  %s at %p\n", a->label, a->ptr);
}

/* ---------------- runtime aborts ---------------- */

static void fz_panic(const char *msg, const char *file, int line) {
    fflush(stdout);
    fprintf(stderr, "flowerzzz: %s\n  at %s:%d\n", msg, file, line);
    exit(70);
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

typedef struct FzString { char *data; int len; int owned; } FzString;

static FzString *fz_str_new(const char *s, int len) {
    FzString *r = (FzString *)fz_alloc(sizeof(FzString), "string");
    char *buf = (char *)fz_alloc((size_t)len + 1, "string.body");
    if (len) memcpy(buf, s, (size_t)len);
    buf[len] = 0;
    r->data = buf;
    r->len = len;
    r->owned = 1;
    return r;
}

static void fz_str_free(FzString *s) {
    if (!s || !s->owned) return;
    fz_untrack(s->data);
    free(s->data);
    fz_untrack(s);
    free(s);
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
    return r;
}

static FzString *fz_str_of_int(int v) {
    char t[32];
    int n = snprintf(t, sizeof t, "%d", v);
    return fz_str_new(t, n);
}

static FzString *fz_concat_si(FzString *a, int b) { FzString *x = fz_str_of_int(b); FzString *r = fz_concat_ss(a, x); fz_str_free(x); return r; }
static FzString *fz_concat_is(int a, FzString *b) { FzString *x = fz_str_of_int(a); FzString *r = fz_concat_ss(x, b); fz_str_free(x); return r; }
static FzString *fz_concat_sb(FzString *a, int b) { FzString *x = fz_str_new(b ? "true" : "false", b ? 4 : 5); FzString *r = fz_concat_ss(a, x); fz_str_free(x); return r; }
static FzString *fz_concat_bs(int a, FzString *b) { FzString *x = fz_str_new(a ? "true" : "false", a ? 4 : 5); FzString *r = fz_concat_ss(x, b); fz_str_free(x); return r; }

static int fz_str_eq(FzString *a, FzString *b) {
    return a->len == b->len && (a->len == 0 || memcmp(a->data, b->data, (size_t)a->len) == 0);
}

static void fz_print_int(int v) { printf("%d\n", v); }
static void fz_print_bool(int v) { fputs(v ? "true\n" : "false\n", stdout); }
static void fz_print_str(FzString *s) {
    if (!s) fz_panic("print() was given a null string", "?", 0);
    fwrite(s->data, 1, (size_t)s->len, stdout);
    fputc('\n', stdout);
}

/* ---------------- arrays ---------------- */

typedef struct FzIntArr { int *d; int len; int cap; } FzIntArr;
typedef struct FzBoolArr { int *d; int len; int cap; } FzBoolArr;
typedef struct FzStrArr { FzString **d; int len; int cap; } FzStrArr;

static FzIntArr *fz_intarr_new(void) {
    FzIntArr *a = (FzIntArr *)fz_alloc(sizeof(FzIntArr), "int[]");
    a->cap = 4; a->len = 0;
    a->d = (int *)fz_alloc(sizeof(int) * 4, "int[].body");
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
    if (!a) return;
    fz_untrack(a->d); free(a->d);
    fz_untrack(a); free(a);
}

static FzBoolArr *fz_boolarr_new(void) {
    FzBoolArr *a = (FzBoolArr *)fz_alloc(sizeof(FzBoolArr), "bool[]");
    a->cap = 4; a->len = 0;
    a->d = (int *)fz_alloc(sizeof(int) * 4, "bool[].body");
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
    if (!a) return;
    fz_untrack(a->d); free(a->d);
    fz_untrack(a); free(a);
}

static FzStrArr *fz_strarr_new(void) {
    FzStrArr *a = (FzStrArr *)fz_alloc(sizeof(FzStrArr), "string[]");
    a->cap = 4; a->len = 0;
    a->d = (FzString **)fz_alloc(sizeof(FzString *) * 4, "string[].body");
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
    if (!a) return;
    for (int i = 0; i < a->len; i++) fz_str_free(a->d[i]);
    fz_untrack(a->d); free(a->d);
    fz_untrack(a); free(a);
}

static FzIntArr *fz_range(int lo, int hi) {
    FzIntArr *r = fz_intarr_new();
    for (int i = lo; i < hi; i++) fz_intarr_push(r, i);
    return r;
}

#endif /* FZ_RUNTIME_H */
