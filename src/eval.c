/* Evaluator over the graph.
 *
 * A call to a pure function is cached under (function hash, inputs). The hash
 * covers the function's whole structure, including the hashes of everything it
 * calls, so a cached answer stays valid as long as that hash exists:
 *   - shared work: naive recursive fib runs in linear time;
 *   - edit-and-replay: after an edit only functions whose hash changed miss
 *     the cache, so only dependents of the edit recompute.
 * Functions that declare effects are never cached. */
#include "intent.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- cache ---------- */

typedef struct { Hash f; int n; int64_t *args; int64_t v; } Entry;
struct Cache { Entry *e; size_t cap, count; };

Cache *cache_new(void) {
    Cache *c = xmalloc(sizeof *c);
    c->cap = 1024;
    c->e = xmalloc(sizeof(Entry) * c->cap);
    return c;
}

static uint64_t key(Hash f, const int64_t *a, int n) {
    uint64_t h = f ^ 0x9e3779b97f4a7c15ULL;
    for (int i = 0; i < n; i++) { h ^= (uint64_t)a[i]; h *= 0xbf58476d1ce4e5b9ULL; h ^= h >> 31; }
    return h;
}

static Entry *slot(Entry *e, size_t cap, Hash f, const int64_t *a, int n) {
    size_t i = key(f, a, n) & (cap - 1);
    while (e[i].f && !(e[i].f == f && e[i].n == n && (n == 0 || !memcmp(e[i].args, a, sizeof(int64_t) * (size_t)n))))
        i = (i + 1) & (cap - 1);
    return &e[i];
}

bool cache_get(Cache *c, Hash f, const int64_t *a, int n, int64_t *out) {
    Entry *s = slot(c->e, c->cap, f, a, n);
    if (!s->f) return false;
    *out = s->v;
    return true;
}

void cache_put(Cache *c, Hash f, const int64_t *a, int n, int64_t v) {
    if ((c->count + 1) * 2 > c->cap) {
        size_t cap = c->cap * 2;
        Entry *e = xmalloc(sizeof(Entry) * cap);
        for (size_t i = 0; i < c->cap; i++)
            if (c->e[i].f) *slot(e, cap, c->e[i].f, c->e[i].args, c->e[i].n) = c->e[i];
        free(c->e);
        c->e = e;
        c->cap = cap;
    }
    Entry *s = slot(c->e, c->cap, f, a, n);
    if (!s->f) {
        c->count++;
        s->f = f;
        s->n = n;
        s->args = xmalloc(sizeof(int64_t) * (size_t)(n + 1));
        memcpy(s->args, a, sizeof(int64_t) * (size_t)n);
    }
    s->v = v;
}

/* ---------- machine ---------- */

void machine_init(Machine *m, const Program *p, Cache *c) {
    memset(m, 0, sizeof *m);
    m->p = p;
    m->cache = c;
    m->memo = true;
}

static int64_t *copy_args(const int64_t *a, int n) {
    int64_t *c = xmalloc(sizeof(int64_t) * (size_t)(n + 1));
    memcpy(c, a, sizeof(int64_t) * (size_t)n);
    return c;
}

static bool runtime_fail(Machine *m, Hash f, const int64_t *args, char *msg) {
    int n = prog_fn_node(m->p, f)->np;
    m->fail = (Failure){.kind = F_RUNTIME, .f = f, .args = copy_args(args, n), .nargs = n, .msg = msg};
    return false;
}

static void record(Machine *m, Hash f, const int64_t *args, int n, int64_t r, bool cached) {
    if (!m->tracing) return;
    Event e = {.depth = m->stack.n, .f = f, .args = copy_args(args, n), .nargs = n, .result = r,
               .cached = cached, .in_contract = m->contract_depth > 0};
    PUSH(m->trace, e);
}

static bool clause(Machine *m, Hash f, Hash e, const int64_t *args, bool has_res, int64_t res, int64_t *out) {
    m->contract_depth++;
    bool ok = m_eval(m, f, e, args, has_res, res, out);
    m->contract_depth--;
    return ok;
}

bool m_call(Machine *m, Hash f, const int64_t *args, int nargs, int64_t *out) {
    const FnNode *fn = prog_fn_node(m->p, f);
    bool cacheable = m->memo && fn->neff == 0;
    m->st.calls++;
    if (cacheable && cache_get(m->cache, f, args, nargs, out)) {
        m->st.hits++;
        record(m, f, args, nargs, *out, true);
        return true;
    }
    if (m->stack.n >= MAX_DEPTH)
        return runtime_fail(m, f, args, fmt("more than %d nested calls; does this terminate?", MAX_DEPTH));
    Hash caller = m->stack.n ? m->stack.v[m->stack.n - 1] : 0;
    for (int i = 0; i < fn->nreq; i++) {
        int64_t ok;
        if (!clause(m, f, fn->req[i], args, false, 0, &ok)) return false;
        if (!ok) {
            m->fail = (Failure){.kind = F_REQUIRES, .f = f, .clause = fn->req[i], .caller = caller,
                                .args = copy_args(args, nargs), .nargs = nargs};
            return false;
        }
    }
    PUSH(m->stack, f);
    m->st.evaluated++;
    int64_t r;
    bool ok = m_eval(m, f, fn->body, args, false, 0, &r);
    m->stack.n--;
    if (!ok) return false;
    for (int i = 0; i < fn->nens; i++) {
        int64_t holds;
        if (!clause(m, f, fn->ens[i], args, true, r, &holds)) return false;
        if (!holds) {
            m->fail = (Failure){.kind = F_ENSURES, .f = f, .clause = fn->ens[i], .caller = caller,
                                .args = copy_args(args, nargs), .nargs = nargs, .has_result = true, .result = r};
            return false;
        }
    }
    if (cacheable) cache_put(m->cache, f, args, nargs, r);
    record(m, f, args, nargs, r, false);
    *out = r;
    return true;
}

bool binop_eval(int op, int64_t a, int64_t b, int64_t *out, char **err) {
    int64_t r;
    bool named = op_named(op);
#define OVF() (*err = named ? fmt("overflow: %s(%lld, %lld) does not fit in Int", op_symbol(op), (long long)a, (long long)b) \
                            : fmt("overflow: %lld %s %lld does not fit in Int", (long long)a, op_symbol(op), (long long)b), false)
    switch (op) {
    case OP_ADD: if (__builtin_add_overflow(a, b, &r)) return OVF(); *out = r; return true;
    case OP_SUB: if (__builtin_sub_overflow(a, b, &r)) return OVF(); *out = r; return true;
    case OP_MUL: if (__builtin_mul_overflow(a, b, &r)) return OVF(); *out = r; return true;
    case OP_FLOOR_DIV: case OP_TRUNC_DIV: case OP_FLOOR_MOD: case OP_TRUNC_REM:
        if (b == 0) { *err = fmt("division by zero: %s(%lld, 0)", op_symbol(op), (long long)a); return false; }
        if (a == INT64_MIN && b == -1) return OVF();
        if (op == OP_TRUNC_DIV) *out = a / b;
        else if (op == OP_TRUNC_REM) *out = a % b;
        else if (op == OP_FLOOR_DIV) *out = a / b - ((a % b != 0) && ((a < 0) != (b < 0)));
        else { r = a % b; *out = (r != 0 && ((r < 0) != (b < 0))) ? r + b : r; }
        return true;
    case OP_EQ: *out = a == b; return true;
    case OP_NE: *out = a != b; return true;
    case OP_LT: *out = a < b; return true;
    case OP_LE: *out = a <= b; return true;
    case OP_GT: *out = a > b; return true;
    case OP_GE: *out = a >= b; return true;
    case OP_AND: *out = a && b; return true;
    case OP_OR: *out = a || b; return true;
    }
#undef OVF
    return false;
}

bool m_eval(Machine *m, Hash f, Hash e, const int64_t *args, bool has_res, int64_t res, int64_t *out) {
    Node *n = store_get(m->p->store, e);
    int64_t a, b;
    char *err;
    switch (n->k) {
    case N_INT: case N_BOOL: *out = n->ival; return true;
    case N_PARAM: *out = args[n->ival]; return true;
    case N_RESULT: *out = res; return true;
    case N_UNARY:
        if (!m_eval(m, f, n->a, args, has_res, res, &a)) return false;
        if (n->op == U_NOT) { *out = !a; return true; }
        if (a == INT64_MIN) return runtime_fail(m, f, args, fmt("overflow: -(%lld) does not fit in Int", (long long)a));
        *out = -a;
        return true;
    case N_BINARY:
        if (!m_eval(m, f, n->a, args, has_res, res, &a)) return false;
        if (n->op == OP_AND && !a) { *out = 0; return true; }
        if (n->op == OP_OR && a) { *out = 1; return true; }
        if (!m_eval(m, f, n->b, args, has_res, res, &b)) return false;
        if (!binop_eval(n->op, a, b, out, &err)) return runtime_fail(m, f, args, err);
        return true;
    case N_IF:
        if (!m_eval(m, f, n->a, args, has_res, res, &a)) return false;
        return m_eval(m, f, a ? n->b : n->c, args, has_res, res, out);
    case N_CALL: {
        int64_t vals[16];
        int64_t *v = n->nargs <= 16 ? vals : xmalloc(sizeof(int64_t) * (size_t)n->nargs);
        for (int i = 0; i < n->nargs; i++)
            if (!m_eval(m, f, n->args[i], args, has_res, res, &v[i])) return false;
        if (n->ck == C_PRINT) {
            if (m->echo) printf("    [console] %lld\n", (long long)v[0]);
            *out = v[0];
            return true;
        }
        return m_call(m, n->ck == C_RECUR ? f : n->callee, v, n->nargs, out);
    }
    default: abort();
    }
}

/* ---------- explaining failures ---------- */

static char *bindings(const Program *p, Hash f, const int64_t *args, int n) {
    if (!n) return xstrdup("(no inputs)");
    char **names = prog_param_names(p, f);
    const FnNode *fn = prog_fn_node(p, f);
    Buf b = {0};
    for (int i = 0; i < n; i++) bprintf(&b, "%s%s = %s", i ? ", " : "", names[i], value_str(fn->ptypes[i], args[i]));
    return bdone(&b);
}

/* The message a person or a model fixes code from: which promise broke, the
 * concrete input, the clause with values filled in, and who is to blame. */
char *explain(const Program *p, const Failure *fl) {
    const char *name = prog_name_of(p, fl->f);
    Buf b = {0};
    if (fl->kind == F_RUNTIME) {
        bprintf(&b, "runtime error in `%s`: %s\n", name, fl->msg);
        bprintf(&b, "  input:   %s\n", bindings(p, fl->f, fl->args, fl->nargs));
        bput(&b, "  hint:    add a `requires` clause that rules this input out, or handle it in the body");
        return bdone(&b);
    }
    if (fl->kind == F_REQUIRES) bprintf(&b, "requires failed: `%s` was called with an input it does not accept\n", name);
    else bprintf(&b, "ensures failed: `%s` broke its own promise\n", name);
    bprintf(&b, "  clause:  %s\n", print_expr(p, fl->f, fl->clause, NULL, false, 0));
    bprintf(&b, "  input:   %s\n", bindings(p, fl->f, fl->args, fl->nargs));
    if (fl->has_result) bprintf(&b, "  result:  %s\n", value_str(prog_fn_node(p, fl->f)->ret, fl->result));
    bprintf(&b, "  so:      %s  is false\n", print_expr(p, fl->f, fl->clause, fl->args, fl->has_result, fl->result));
    if (fl->kind == F_ENSURES) bprintf(&b, "  blame:   the body of `%s`", name);
    else if (fl->caller) bprintf(&b, "  blame:   the caller `%s`, which passed this input", prog_name_of(p, fl->caller));
    else bput(&b, "  blame:   the top-level call, which passed this input");
    return bdone(&b);
}
