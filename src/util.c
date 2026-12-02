#include "intent.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void *xmalloc(size_t n) {
    void *p = calloc(1, n ? n : 1);
    if (!p) { perror("out of memory"); exit(70); }
    return p;
}

void *xrealloc(void *p, size_t n) {
    p = realloc(p, n ? n : 1);
    if (!p) { perror("out of memory"); exit(70); }
    return p;
}

char *xstrdup(const char *s) {
    size_t n = strlen(s) + 1;
    return memcpy(xmalloc(n), s, n);
}

char *fmt(const char *f, ...) {
    va_list ap, ap2;
    va_start(ap, f);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, f, ap);
    va_end(ap);
    char *s = xmalloc((size_t)n + 1);
    vsnprintf(s, (size_t)n + 1, f, ap2);
    va_end(ap2);
    return s;
}

char *short_hash(Hash h) { return fmt("#%08llx", (unsigned long long)(h >> 32)); }

void bput(Buf *b, const char *s) {
    size_t n = strlen(s);
    if (b->n + n + 1 > b->cap) {
        b->cap = (b->n + n + 1) * 2;
        b->s = xrealloc(b->s, b->cap);
    }
    memcpy(b->s + b->n, s, n + 1);
    b->n += n;
}

void bprintf(Buf *b, const char *f, ...) {
    va_list ap, ap2;
    va_start(ap, f);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, f, ap);
    va_end(ap);
    char *s = xmalloc((size_t)n + 1);
    vsnprintf(s, (size_t)n + 1, f, ap2);
    va_end(ap2);
    bput(b, s);
    free(s);
}

char *bdone(Buf *b) { return b->s ? b->s : xstrdup(""); }

char *read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    Buf b = {0};
    char chunk[4096];
    size_t n;
    while ((n = fread(chunk, 1, sizeof chunk - 1, f)) > 0) {
        chunk[n] = 0;
        bput(&b, chunk);
    }
    fclose(f);
    return bdone(&b);
}

char *indent(const char *s, const char *prefix) {
    Buf b = {0};
    const char *line = s;
    while (*line) {
        const char *nl = strchr(line, '\n');
        size_t len = nl ? (size_t)(nl - line) : strlen(line);
        bput(&b, prefix);
        char *piece = fmt("%.*s", (int)len, line);
        bput(&b, piece);
        free(piece);
        if (!nl) break;
        bput(&b, "\n");
        line = nl + 1;
    }
    return bdone(&b);
}

const char *type_name(Type t) { return t == T_INT ? "Int" : "Bool"; }

static const char *SYMS[] = {"+", "-", "*", "floor_div", "trunc_div", "floor_mod", "trunc_rem",
                             "==", "!=", "<", "<=", ">", ">=", "and", "or"};

const char *op_symbol(int op) { return SYMS[op]; }

int op_prec(int op) {
    switch (op) {
    case OP_OR: return 1;
    case OP_AND: return 2;
    case OP_EQ: case OP_NE: case OP_LT: case OP_LE: case OP_GT: case OP_GE: return 3;
    case OP_ADD: case OP_SUB: return 4;
    case OP_MUL: return 5;
    default: return 7;
    }
}

bool op_named(int op) { return op_prec(op) == 7; }
bool op_is_cmp(int op) { return op_prec(op) == 3; }

int op_from_name(const char *name) {
    for (int op = OP_FLOOR_DIV; op <= OP_TRUNC_REM; op++)
        if (!strcmp(SYMS[op], name)) return op;
    return -1;
}
