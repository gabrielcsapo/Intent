/* Graph -> canonical text. Layout, spacing, parentheses and spelling are
 * fixed: minimal parentheses, names from the label table, and an `and`
 * inside an `or` always parenthesized so it reads one way. Operand order is
 * the one thing the author keeps: the hash ignores it, and the label table
 * remembers which way round they wrote each node. */
#include "intent.h"
#include <stdlib.h>
#include <string.h>

char *value_str(Type t, int64_t v) {
    return t == T_BOOL ? xstrdup(v ? "true" : "false") : fmt("%lld", (long long)v);
}

typedef struct {
    const Program *p;
    const char *me;
    char **pn;
    const FnNode *fn;
    const int64_t *args; /* substitution, or NULL */
    bool has_result;
    int64_t result;
    const HashVec *flipped; /* nodes to print with operands the other way */
} View;

static bool is_flipped(const View *v, Hash e) {
    if (!v->flipped) return false;
    for (int i = 0; i < v->flipped->n; i++)
        if (v->flipped->v[i] == e) return true;
    return false;
}

static int mirror_op(int op) {
    switch (op) {
    case OP_LT: return OP_GT;
    case OP_GT: return OP_LT;
    case OP_LE: return OP_GE;
    case OP_GE: return OP_LE;
    default: return op;
    }
}

static char *ex(const View *v, Hash e, int min) {
    Node *n = store_get(v->p->store, e);
    char *s;
    int prec;
    switch (n->k) {
    case N_INT: s = fmt("%lld", (long long)n->ival); prec = n->ival < 0 ? 6 : 7; break;
    case N_BOOL: s = xstrdup(n->ival ? "true" : "false"); prec = 7; break;
    case N_PARAM:
        if (v->args) { s = value_str(v->fn->ptypes[n->ival], v->args[n->ival]); prec = 6; }
        else { s = xstrdup(v->pn[n->ival]); prec = 7; }
        break;
    case N_RESULT:
        if (v->args && v->has_result) { s = value_str(v->fn->ret, v->result); prec = 6; }
        else { s = xstrdup("result"); prec = 7; }
        break;
    case N_UNARY:
        s = n->op == U_NEG ? fmt("-%s", ex(v, n->a, 7)) : fmt("not %s", ex(v, n->a, 6));
        prec = 6;
        break;
    case N_BINARY:
        if (op_named(n->op)) {
            s = fmt("%s(%s, %s)", op_symbol(n->op), ex(v, n->a, 0), ex(v, n->b, 0));
            prec = 7;
            break;
        }
        Hash ha = n->a, hb = n->b;
        int op = n->op;
        if (is_flipped(v, e)) { ha = n->b; hb = n->a; op = mirror_op(op); }
        prec = op_prec(op);
        int lp, rp;
        if (op == OP_OR) {
            lp = rp = 3; /* `and` under `or` gets parentheses... */
        } else if (op_is_cmp(op)) {
            lp = rp = 4; /* comparisons don't chain */
        } else {
            lp = prec;
            rp = prec + 1;
        }
        Node *na = store_get(v->p->store, ha), *nb = store_get(v->p->store, hb);
        /* ...but `or` chains stay flat */
        char *l = (op == OP_OR && na->k == N_BINARY && na->op == OP_OR) ? ex(v, ha, 1) : ex(v, ha, lp);
        char *r = ex(v, hb, (op == OP_OR && nb->k == N_BINARY && nb->op == OP_OR) ? 2 : rp);
        s = fmt("%s %s %s", l, op_symbol(op), r);
        break;
    case N_IF:
        s = fmt("if %s then %s else %s", ex(v, n->a, 0), ex(v, n->b, 0), ex(v, n->c, 0));
        prec = 0;
        break;
    case N_CALL: {
        Buf b = {0};
        const char *name = n->ck == C_RECUR ? v->me : n->ck == C_PRINT ? "print" : prog_name_of(v->p, n->callee);
        bprintf(&b, "%s(", name);
        for (int i = 0; i < n->nargs; i++) bprintf(&b, "%s%s", i ? ", " : "", ex(v, n->args[i], 0));
        bput(&b, ")");
        s = bdone(&b);
        prec = 7;
        break;
    }
    default: abort();
    }
    if (prec < min) {
        char *w = fmt("(%s)", s);
        free(s);
        return w;
    }
    return s;
}

char *print_fn(const Program *p, const char *name) {
    Hash h = prog_fn(p, name);
    const FnNode *f = prog_fn_node(p, h);
    View v = {.p = p, .me = name, .pn = prog_param_names(p, h), .fn = f, .flipped = prog_flipped_named(p, name)};
    Buf b = {0};
    bprintf(&b, "fn %s(", name);
    for (int i = 0; i < f->np; i++) bprintf(&b, "%s%s: %s", i ? ", " : "", v.pn[i], type_name(f->ptypes[i]));
    bprintf(&b, ") -> %s", type_name(f->ret));
    if (f->neff) {
        bput(&b, "\n  uses ");
        for (int i = 0; i < f->neff; i++) bprintf(&b, "%s%s", i ? ", " : "", f->effects[i]);
    }
    for (int i = 0; i < f->nreq; i++) bprintf(&b, "\n  requires %s", ex(&v, f->req[i], 0));
    for (int i = 0; i < f->nens; i++) bprintf(&b, "\n  ensures %s", ex(&v, f->ens[i], 0));
    bprintf(&b, "\n= %s", ex(&v, f->body, 0));
    return bdone(&b);
}

char *print_program(const Program *p) {
    Buf b = {0};
    for (int i = 0; i < p->defs.n; i++) bprintf(&b, "%s%s", i ? "\n\n" : "", print_fn(p, p->defs.v[i].name));
    return bdone(&b);
}

char *print_expr(const Program *p, Hash fh, Hash e, const int64_t *args, bool has_result, int64_t result) {
    View v = {.p = p, .me = prog_name_of(p, fh), .pn = prog_param_names(p, fh), .fn = prog_fn_node(p, fh),
              .args = args, .has_result = has_result, .result = result, .flipped = prog_flipped(p, fh)};
    return ex(&v, e, 0);
}

/* ---------- graph views ---------- */

typedef struct { Hash h; HashVec parents; } Seen;
typedef VEC(Seen) SeenVec;

static Seen *seen_find(SeenVec *s, Hash h) {
    for (int i = 0; i < s->n; i++)
        if (s->v[i].h == h) return &s->v[i];
    return NULL;
}

static void add_parent(SeenVec *s, Hash child, Hash parent) {
    Seen *e = seen_find(s, child);
    if (!e) { Seen n = {.h = child}; PUSH(*s, n); e = &s->v[s->n - 1]; }
    for (int i = 0; i < e->parents.n; i++)
        if (e->parents.v[i] == parent) return;
    PUSH(e->parents, parent);
}

static void dfs(const Program *p, Hash h, Hash root, HashVec *visited, SeenVec *parents, HashVec *post) {
    for (int i = 0; i < visited->n; i++)
        if (visited->v[i] == h) return;
    PUSH(*visited, h);
    Node *n = store_get(p->store, h);
    if (h == root || n->k != N_FN) { /* other functions are their own graphs */
        Hash kids[64];
        int k = node_children(n, kids, 64);
        for (int i = 0; i < k && i < 64; i++) {
            add_parent(parents, kids[i], h);
            dfs(p, kids[i], root, visited, parents, post);
        }
    }
    PUSH(*post, h);
}

static char *hash_list(const Hash *hs, int n) {
    Buf b = {0};
    for (int i = 0; i < n; i++) bprintf(&b, "%s%s", i ? " " : "", short_hash(hs[i]));
    return n ? bdone(&b) : xstrdup("-");
}

char *describe_graph(const Program *p, const char *name) {
    Hash root = prog_fn(p, name);
    char **pn = prog_param_names(p, root);
    HashVec visited = {0}, post = {0};
    SeenVec parents = {0};
    dfs(p, root, root, &visited, &parents, &post);
    Buf b = {0};
    for (int i = 0; i < post.n; i++) {
        Hash h = post.v[i];
        Node *n = store_get(p->store, h);
        char *label;
        switch (n->k) {
        case N_INT: label = fmt("%lld", (long long)n->ival); break;
        case N_BOOL: label = xstrdup(n->ival ? "true" : "false"); break;
        case N_PARAM: label = fmt("param %lld  (shown as `%s`)", (long long)n->ival, pn[n->ival]); break;
        case N_RESULT: label = xstrdup("result"); break;
        case N_UNARY: label = fmt("%s  %s", n->op == U_NEG ? "neg" : "not", short_hash(n->a)); break;
        case N_BINARY: label = fmt("%s  %s %s", op_symbol(n->op), short_hash(n->a), short_hash(n->b)); break;
        case N_IF: label = fmt("if  %s %s %s", short_hash(n->a), short_hash(n->b), short_hash(n->c)); break;
        case N_CALL: {
            char *target = n->ck == C_RECUR ? fmt("%s (edge back to the fn node)", name)
                         : n->ck == C_PRINT ? xstrdup("print (builtin, console)")
                         : fmt("%s %s", prog_name_of(p, n->callee), short_hash(n->callee));
            label = fmt("call %s  args %s", target, hash_list(n->args, n->nargs));
            break;
        }
        case N_FN:
            label = h == root ? fmt("fn %s  requires %s  ensures %s  body %s", name, hash_list(n->fn.req, n->fn.nreq),
                                    hash_list(n->fn.ens, n->fn.nens), short_hash(n->fn.body))
                              : fmt("fn %s (separate graph)", prog_name_of(p, h));
            break;
        default: abort();
        }
        Seen *s = seen_find(&parents, h);
        int users = s ? s->parents.n : 0;
        bprintf(&b, "  %s  %s", short_hash(h), label);
        if (users > 1) bprintf(&b, "   <- shared by %d parents", users);
        bput(&b, "\n");
    }
    return bdone(&b);
}

char *to_dot(const Program *p, const char *name) {
    Hash root = prog_fn(p, name);
    char **pn = prog_param_names(p, root);
    HashVec visited = {0}, post = {0};
    SeenVec parents = {0};
    dfs(p, root, root, &visited, &parents, &post);
    Buf b = {0};
    bprintf(&b, "digraph %s {\n  node [fontname=\"Helvetica\", shape=box, style=rounded];\n", name);
    for (int i = 0; i < post.n; i++) {
        Hash h = post.v[i];
        Node *n = store_get(p->store, h);
        char *label;
        switch (n->k) {
        case N_INT: label = fmt("%lld", (long long)n->ival); break;
        case N_BOOL: label = xstrdup(n->ival ? "true" : "false"); break;
        case N_PARAM: label = xstrdup(pn[n->ival]); break;
        case N_RESULT: label = xstrdup("result"); break;
        case N_UNARY: label = xstrdup(n->op == U_NEG ? "-" : "not"); break;
        case N_BINARY: label = xstrdup(op_symbol(n->op)); break;
        case N_IF: label = xstrdup("if"); break;
        case N_CALL: label = fmt("call %s", n->ck == C_RECUR ? name : n->ck == C_PRINT ? "print" : prog_name_of(p, n->callee)); break;
        default: label = fmt("fn %s", prog_name_of(p, h)); break;
        }
        bprintf(&b, "  n%llx [label=\"%s\\n%s\"];\n", (unsigned long long)h, label, short_hash(h));
        if (n->k == N_CALL && n->ck == C_RECUR)
            bprintf(&b, "  n%llx -> n%llx [style=dashed, color=gray40, label=\"recur\"];\n", (unsigned long long)h, (unsigned long long)root);
        if (h == root || n->k != N_FN) {
            Hash kids[64];
            int k = node_children(n, kids, 64);
            for (int j = 0; j < k && j < 64; j++)
                bprintf(&b, "  n%llx -> n%llx;\n", (unsigned long long)h, (unsigned long long)kids[j]);
        }
    }
    bput(&b, "}\n");
    return bdone(&b);
}
