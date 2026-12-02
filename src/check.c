/* Static checks before anything reaches the graph:
 *   names resolve, arities match, types match exactly (no implicit
 *   conversions, no nulls), effects used are declared, contracts are pure,
 *   and calls between different functions form a DAG.
 * On success, `order` lists the functions callees-first. */
#include "intent.h"
#include <stdlib.h>
#include <string.h>

static const char *RESERVED[] = {"print", "floor_div", "trunc_div", "floor_mod", "trunc_rem", NULL};

bool is_reserved(const char *name) {
    for (int i = 0; RESERVED[i]; i++)
        if (!strcmp(RESERVED[i], name)) return true;
    return false;
}

typedef struct {
    const Defs *defs;
    const FnDef *me;
    int in_contract; /* 0 body, 1 requires, 2 ensures */
    bool *calls;     /* calls[i]: me calls defs[i] */
    StrVec used;     /* "callee\teffect" */
    StrVec *errors;
    bool ok;
} Cx;

static int find_def(const Defs *d, const char *name) {
    for (int i = 0; i < d->n; i++)
        if (!strcmp(d->v[i].name, name)) return i;
    return -1;
}

static bool fail(Cx *cx, char *msg) {
    PUSH(*cx->errors, fmt("in fn `%s`: %s", cx->me->name, msg));
    cx->ok = false;
    return false;
}

static bool infer(Cx *cx, const Expr *e, Type *out);

static void expect(Cx *cx, const Expr *e, Type want, const char *what) {
    Type got;
    if (infer(cx, e, &got) && got != want)
        fail(cx, fmt("%s must be %s, found %s", what, type_name(want), type_name(got)));
}

static bool infer(Cx *cx, const Expr *e, Type *out) {
    switch (e->k) {
    case E_INT: *out = T_INT; return true;
    case E_BOOL: *out = T_BOOL; return true;
    case E_VAR:
        for (int i = 0; i < cx->me->np; i++)
            if (!strcmp(cx->me->pnames[i], e->name)) { *out = cx->me->ptypes[i]; return true; }
        return fail(cx, fmt("unknown name `%s`", e->name));
    case E_RESULT:
        if (cx->in_contract != 2) return fail(cx, "`result` can only be used in an `ensures` clause");
        *out = cx->me->ret;
        return true;
    case E_UNARY: {
        bool neg = e->op == U_NEG;
        expect(cx, e->a, neg ? T_INT : T_BOOL, neg ? "the operand of `-`" : "the operand of `not`");
        *out = neg ? T_INT : T_BOOL;
        return true;
    }
    case E_BINARY: {
        Type l, r;
        if (!infer(cx, e->a, &l) || !infer(cx, e->b, &r)) return false;
        const char *sym = op_symbol(e->op);
        if (e->op == OP_EQ || e->op == OP_NE) {
            if (l != r) return fail(cx, fmt("`%s` compares values of one type, found %s and %s", sym, type_name(l), type_name(r)));
            *out = T_BOOL;
        } else if (e->op == OP_AND || e->op == OP_OR) {
            if (l != T_BOOL || r != T_BOOL)
                return fail(cx, fmt("`%s` needs Bool on both sides, found %s and %s", sym, type_name(l), type_name(r)));
            *out = T_BOOL;
        } else {
            if (l != T_INT || r != T_INT)
                return fail(cx, fmt("`%s` needs Int on both sides, found %s and %s", sym, type_name(l), type_name(r)));
            *out = op_is_cmp(e->op) ? T_BOOL : T_INT;
        }
        return true;
    }
    case E_IF: {
        Type c, t, f;
        if (infer(cx, e->a, &c) && c != T_BOOL) {
            char *hint = e->a->k == E_VAR ? fmt("; write `%s != 0`", e->a->name) : "";
            fail(cx, fmt("`if` needs a Bool condition, found %s (there are no implicit conversions%s)", type_name(c), hint));
        }
        if (!infer(cx, e->b, &t) || !infer(cx, e->c, &f)) return false;
        if (t != f) return fail(cx, fmt("the branches of `if` must have one type, found %s and %s", type_name(t), type_name(f)));
        *out = t;
        return true;
    }
    case E_CALL: {
        if (!strcmp(e->name, "print")) {
            if (cx->in_contract) return fail(cx, "contracts must be pure, but this one calls `print`");
            if (e->nargs != 1) return fail(cx, fmt("`print` takes 1 argument, got %d", e->nargs));
            expect(cx, e->args[0], T_INT, "the argument of `print`");
            PUSH(cx->used, xstrdup("print\tconsole"));
            *out = T_INT;
            return true;
        }
        const FnDef *callee;
        if (!strcmp(e->name, cx->me->name)) {
            callee = cx->me;
        } else {
            int i = find_def(cx->defs, e->name);
            if (i < 0) return fail(cx, fmt("unknown function `%s`", e->name));
            cx->calls[i] = true;
            callee = &cx->defs->v[i];
        }
        if (e->nargs != callee->np)
            return fail(cx, fmt("`%s` takes %d argument(s), got %d", e->name, callee->np, e->nargs));
        for (int i = 0; i < e->nargs; i++)
            expect(cx, e->args[i], callee->ptypes[i], fmt("argument `%s` of `%s`", callee->pnames[i], e->name));
        for (int i = 0; i < callee->neff; i++) {
            if (cx->in_contract) return fail(cx, fmt("contracts must be pure, but `%s` uses %s", e->name, callee->effects[i]));
            PUSH(cx->used, fmt("%s\t%s", e->name, callee->effects[i]));
        }
        *out = callee->ret;
        return true;
    }
    }
    return false;
}

/* state: 0 unvisited, 1 on path, 2 done */
static bool visit(int i, const Defs *d, bool **calls, int *state, int *path, int depth, int *order, int *n, StrVec *errors) {
    if (state[i] == 2) return true;
    if (state[i] == 1) {
        Buf b = {0};
        int start = 0;
        while (path[start] != i) start++;
        for (int k = start; k < depth; k++) bprintf(&b, "%s%s", k > start ? " -> " : "", d->v[path[k]].name);
        PUSH(*errors, fmt("mutual recursion between %s isn't supported yet (direct self-recursion is)", bdone(&b)));
        return false;
    }
    state[i] = 1;
    path[depth] = i;
    for (int j = 0; j < d->n; j++)
        if (calls[i][j] && !visit(j, d, calls, state, path, depth + 1, order, n, errors)) return false;
    state[i] = 2;
    order[(*n)++] = i;
    return true;
}

bool check_defs(const Defs *defs, int **order_out, StrVec *errors) {
    int before = errors->n;
    for (int i = 0; i < defs->n; i++) {
        const FnDef *d = &defs->v[i];
        if (is_reserved(d->name)) PUSH(*errors, fmt("`%s` is a built-in name; pick another name for this function", d->name));
        if (find_def(defs, d->name) != i) PUSH(*errors, fmt("`%s` is defined twice; each name means one thing", d->name));
        for (int a = 0; a < d->np; a++)
            for (int b = 0; b < a; b++)
                if (!strcmp(d->pnames[a], d->pnames[b]))
                    PUSH(*errors, fmt("in fn `%s`: parameter `%s` appears twice", d->name, d->pnames[a]));
    }
    if (errors->n > before) return false;

    bool **calls = xmalloc(sizeof(bool *) * (size_t)(defs->n + 1));
    for (int i = 0; i < defs->n; i++) {
        const FnDef *d = &defs->v[i];
        calls[i] = xmalloc((size_t)defs->n + 1);
        Cx cx = {.defs = defs, .me = d, .calls = calls[i], .errors = errors, .ok = true};
        for (int k = 0; k < d->nreq; k++) { cx.in_contract = 1; expect(&cx, d->req[k], T_BOOL, "a `requires` clause"); }
        for (int k = 0; k < d->nens; k++) { cx.in_contract = 2; expect(&cx, d->ens[k], T_BOOL, "an `ensures` clause"); }
        cx.in_contract = 0;
        expect(&cx, d->body, d->ret, "the body");
        for (int u = 0; u < cx.used.n; u++) {
            char *tab = strchr(cx.used.v[u], '\t');
            *tab = 0;
            const char *effect = tab + 1;
            bool declared = false;
            for (int k = 0; k < d->neff; k++) declared |= !strcmp(d->effects[k], effect);
            if (!declared)
                PUSH(*errors, fmt("in fn `%s`: calls `%s`, which uses %s, but the signature doesn't say so. Add `uses %s`.",
                                  d->name, cx.used.v[u], effect, effect));
        }
    }
    if (errors->n > before) return false;

    int *state = xmalloc(sizeof(int) * (size_t)(defs->n + 1));
    int *path = xmalloc(sizeof(int) * (size_t)(defs->n + 1));
    int *order = xmalloc(sizeof(int) * (size_t)(defs->n + 1));
    int n = 0;
    for (int i = 0; i < defs->n; i++)
        if (!visit(i, defs, calls, state, path, 0, order, &n, errors)) return false;
    *order_out = order;
    return true;
}
