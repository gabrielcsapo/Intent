/* Intent native runtime: argument parsing, printing, failure reports, and the
 * cache that keeps shared work shared in compiled code. Linked with the
 * LLVM IR that `intent build` emits. Plain C, no dependencies. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

int64_t intent_evals = 0;
static struct timespec t_start;

int64_t intent_arg_int(char **argv, int32_t argc, int32_t i) {
    if (i >= argc) { fprintf(stderr, "missing argument %d\n", i); exit(2); }
    char *end;
    long long v = strtoll(argv[i], &end, 10);
    if (*end) { fprintf(stderr, "`%s` is not a valid Int\n", argv[i]); exit(2); }
    return v;
}

_Bool intent_arg_bool(char **argv, int32_t argc, int32_t i) {
    if (i >= argc) { fprintf(stderr, "missing argument %d\n", i); exit(2); }
    if (!strcmp(argv[i], "true")) return 1;
    if (!strcmp(argv[i], "false")) return 0;
    fprintf(stderr, "`%s` is not a valid Bool\n", argv[i]);
    exit(2);
}

void intent_usage(const char *msg) { fprintf(stderr, "%s\n", msg); exit(2); }

void intent_print(int64_t v) { printf("[console] %lld\n", (long long)v); }

void intent_start(void) { clock_gettime(CLOCK_MONOTONIC, &t_start); }

void intent_finish(int64_t v, int32_t is_bool) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    double us = (t.tv_sec - t_start.tv_sec) * 1e6 + (t.tv_nsec - t_start.tv_nsec) / 1e3;
    if (is_bool) printf("%s\n", v ? "true" : "false");
    else printf("%lld\n", (long long)v);
    fflush(stdout);
    fprintf(stderr, "  %lld body evaluations, %.1f us (native)\n", (long long)intent_evals, us);
}

/* msg may contain two %lld for operand values a and b. */
void intent_fail(const char *msg, const char *names, const int64_t *args, int32_t n,
                 int32_t has_result, int64_t result, int64_t a, int64_t b) {
    fprintf(stderr, msg, (long long)a, (long long)b);
    fprintf(stderr, "\n  input:   ");
    if (n == 0) fprintf(stderr, "(no inputs)");
    const char *p = names;
    for (int32_t i = 0; i < n; i++) {
        const char *comma = strchr(p, ',');
        int len = comma ? (int)(comma - p) : (int)strlen(p);
        fprintf(stderr, "%s%.*s = %lld", i ? ", " : "", len, p, (long long)args[i]);
        p = comma ? comma + 1 : p + len;
    }
    fprintf(stderr, "\n");
    if (has_result) fprintf(stderr, "  result:  %lld\n", (long long)result);
    exit(1);
}

/* Cache keyed by (function content hash, inputs): the same key the interpreter uses. */
typedef struct { uint64_t fn; int32_t n; int64_t a[4]; int64_t v; int used; } Slot;
static Slot *table = NULL;
static uint64_t cap = 0, count = 0;

static uint64_t key_hash(uint64_t fn, const int64_t *a, int32_t n) {
    uint64_t h = fn ^ 0x9e3779b97f4a7c15ULL;
    for (int32_t i = 0; i < n; i++) { h ^= (uint64_t)a[i]; h *= 0xbf58476d1ce4e5b9ULL; h ^= h >> 31; }
    return h;
}

static Slot *find(uint64_t fn, const int64_t *a, int32_t n) {
    uint64_t i = key_hash(fn, a, n) & (cap - 1);
    for (;;) {
        Slot *s = &table[i];
        if (!s->used) return s;
        if (s->fn == fn && s->n == n && !memcmp(s->a, a, n * sizeof(int64_t))) return s;
        i = (i + 1) & (cap - 1);
    }
}

_Bool intent_memo_get(uint64_t fn, const int64_t *a, int32_t n, int64_t *out) {
    if (!cap) return 0;
    Slot *s = find(fn, a, n);
    if (!s->used) return 0;
    *out = s->v;
    return 1;
}

void intent_memo_put(uint64_t fn, const int64_t *a, int32_t n, int64_t v) {
    if ((count + 1) * 2 > cap) {
        Slot *old = table;
        uint64_t old_cap = cap;
        cap = cap ? cap * 2 : 1024;
        table = calloc(cap, sizeof(Slot));
        for (uint64_t i = 0; i < old_cap; i++)
            if (old[i].used) *find(old[i].fn, old[i].a, old[i].n) = old[i];
        free(old);
    }
    Slot *s = find(fn, a, n);
    if (!s->used) count++;
    s->fn = fn; s->n = n; s->v = v; s->used = 1;
    memcpy(s->a, a, n * sizeof(int64_t));
}
