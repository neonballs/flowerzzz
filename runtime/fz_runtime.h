/* flowerzzz runtime — plain C, no templates, no destructors, no surprises.
   Every allocation is registered so the leak report is honest. */
#ifndef FZ_RUNTIME_H
#define FZ_RUNTIME_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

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


/* ---------------- string procedures ---------------- */

static FzString *fz_str_of_bool(int v) { return fz_str_new(v ? "true" : "false", v ? 4 : 5); }
static FzString *fz_str_copy(FzString *s) { return fz_str_new(s->data, s->len); }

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

typedef struct FzPtrArr { void **d; int len; int cap; } FzPtrArr;

static FzPtrArr *fz_ptrarr_new(void) {
    FzPtrArr *a = (FzPtrArr *)fz_alloc(sizeof(FzPtrArr), "skeleton[]");
    a->cap = 4; a->len = 0;
    a->d = (void **)fz_alloc(sizeof(void *) * 4, "skeleton[].body");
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
    if (!a) return;
    if (elem_free) for (int i = 0; i < a->len; i++) elem_free(a->d[i]);
    fz_untrack(a->d); free(a->d);
    fz_untrack(a); free(a);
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

#endif /* FZ_RUNTIME_H */
