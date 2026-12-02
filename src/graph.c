/* The program is this graph. Every node is stored under the hash of its
 * structure (hash-consing), so:
 *   - identical subexpressions are one node, wherever they appear;
 *   - names are not part of any hash: parameters are positions and calls
 *     point at the callee's hash, so renaming only changes the label table;
 *   - direct recursion is a C_RECUR edge back to the enclosing function;
 *   - editing a function gives it a new hash, and only functions that depend
 *     on it get new hashes too.
 *
 * Ambiguity: equivalent spellings are normalized as nodes are built, so they
 * become the same node. `0 < x`, `x > 0` and `not (x <= 0)` are one node;
 * so are `a + b` and `b + a`, `x - -3` and `x + 3`, `-(-x)` and `x`.
 * `and`/`or` keep their order, because the left side may guard the right. */
#include "intent.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

/* ---------- hashing: FNV-1a over a canonical encoding, splitmix64 finish ---------- */

typedef struct { uint64_t h; } H;
static void hb(H *h, const void *p, size_t n) {
    const unsigned char *b = p;
    for (size_t i = 0; i < n; i++) { h->h ^= b[i]; h->h *= 0x100000001b3ULL; }
}
static void hu(H *h, uint64_t x) { hb(h, &x, sizeof x); }

static Hash hash_node(const Node *n) {
    H h = {0xcbf29ce484222325ULL};
    hu(&h, (uint64_t)n->k);
    switch (n->k) {
    case N_INT: case N_BOOL: case N_PARAM: hu(&h, (uint64_t)n->ival); break;
    case N_RESULT: break;
    case N_UNARY: hu(&h, (uint64_t)n->op); hu(&h, n->a); break;
    case N_BINARY: hu(&h, (uint64_t)n->op); hu(&h, n->a); hu(&h, n->b); break;
    case N_IF: hu(&h, n->a); hu(&h, n->b); hu(&h, n->c); break;
    case N_CALL:
        hu(&h, (uint64_t)n->ck);
        hu(&h, n->ck == C_FN ? n->callee : 0);
        hu(&h, (uint64_t)n->nargs);
        for (int i = 0; i < n->nargs; i++) hu(&h, n->args[i]);
        break;
    case N_FN: {
        const FnNode *f = &n->fn;
        hu(&h, (uint64_t)f->np);
        for (int i = 0; i < f->np; i++) hu(&h, (uint64_t)f->ptypes[i]);
        hu(&h, (uint64_t)f->ret);
        hu(&h, (uint64_t)f->neff);
        for (int i = 0; i < f->neff; i++) { hu(&h, strlen(f->effects[i])); hb(&h, f->effects[i], strlen(f->effects[i])); }
        hu(&h, (uint64_t)f->nreq);
        for (int i = 0; i < f->nreq; i++) hu(&h, f->req[i]);
        hu(&h, (uint64_t)f->nens);
        for (int i = 0; i < f->nens; i++) hu(&h, f->ens[i]);
        hu(&h, f->body);
        break;
    }
    }
    uint64_t z = h.h + 0x9e3779b97f4a7c15ULL;
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    z ^= z >> 31;
    return z ? z : 1; /* 0 means "no node" */
}

static bool hashes_eq(const Hash *a, const Hash *b, int n) { return n == 0 || !memcmp(a, b, sizeof(Hash) * (size_t)n); }

static bool node_eq(const Node *x, const Node *y) {
    if (x->k != y->k) return false;
    switch (x->k) {
    case N_INT: case N_BOOL: case N_PARAM: return x->ival == y->ival;
    case N_RESULT: return true;
    case N_UNARY: return x->op == y->op && x->a == y->a;
    case N_BINARY: return x->op == y->op && x->a == y->a && x->b == y->b;
    case N_IF: return x->a == y->a && x->b == y->b && x->c == y->c;
    case N_CALL:
        return x->ck == y->ck && x->callee == y->callee && x->nargs == y->nargs && hashes_eq(x->args, y->args, x->nargs);
    case N_FN: {
        const FnNode *a = &x->fn, *b = &y->fn;
        if (a->np != b->np || a->ret != b->ret || a->neff != b->neff || a->nreq != b->nreq || a->nens != b->nens || a->body != b->body)
            return false;
        for (int i = 0; i < a->np; i++) if (a->ptypes[i] != b->ptypes[i]) return false;
        for (int i = 0; i < a->neff; i++) if (strcmp(a->effects[i], b->effects[i])) return false;
        return hashes_eq(a->req, b->req, a->nreq) && hashes_eq(a->ens, b->ens, a->nens);
    }
    }
    return false;
}

/* ---------- the store ---------- */

Store *store_new(void) {
    Store *s = xmalloc(sizeof *s);
    s->cap = 1024;
    s->slots = xmalloc(sizeof(Slot) * s->cap);
    return s;
}

static Slot *find_slot(Slot *slots, size_t cap, Hash h) {
    size_t i = h & (cap - 1);
    while (slots[i].h && slots[i].h != h) i = (i + 1) & (cap - 1);
    return &slots[i];
}

Node *store_get(Store *s, Hash h) {
    Slot *sl = find_slot(s->slots, s->cap, h);
    if (!sl->h) { fprintf(stderr, "internal: missing node %s\n", short_hash(h)); abort(); }
    return sl->node;
}

Hash store_intern(Store *s, Node n) {
    s->requested++;
    Hash h = hash_node(&n);
    Slot *sl = find_slot(s->slots, s->cap, h);
    if (sl->h) {
        if (!node_eq(sl->node, &n)) { fprintf(stderr, "internal: hash collision at %s\n", short_hash(h)); abort(); }
        return h;
    }
    if ((s->count + 1) * 2 > s->cap) {
        size_t cap = s->cap * 2;
        Slot *slots = xmalloc(sizeof(Slot) * cap);
        for (size_t i = 0; i < s->cap; i++)
            if (s->slots[i].h) *find_slot(slots, cap, s->slots[i].h) = s->slots[i];
        free(s->slots);
        s->slots = slots;
        s->cap = cap;
        sl = find_slot(s->slots, s->cap, h);
    }
    Node *copy = xmalloc(sizeof *copy);
    *copy = n;
    sl->h = h;
    sl->node = copy;
    s->count++;
    return h;
}

int node_children(const Node *n, Hash *out, int max) {
    int k = 0;
#define ADD(x) do { if (k < max) out[k] = (x); k++; } while (0)
    switch (n->k) {
    case N_UNARY: ADD(n->a); break;
    case N_BINARY: ADD(n->a); ADD(n->b); break;
    case N_IF: ADD(n->a); ADD(n->b); ADD(n->c); break;
    case N_CALL:
        for (int i = 0; i < n->nargs; i++) ADD(n->args[i]);
        if (n->ck == C_FN) ADD(n->callee);
        break;
    case N_FN:
        for (int i = 0; i < n->fn.nreq; i++) ADD(n->fn.req[i]);
        for (int i = 0; i < n->fn.nens; i++) ADD(n->fn.ens[i]);
        ADD(n->fn.body);
        break;
    default: break;
    }
#undef ADD
    return k;
}

/* ---------- normalization ---------- */

/* Operands are ordered by a structural, name-independent order:
 * `result` first, then parameters by position, then compound expressions,
 * then literals. So `0 < x` reads `x > 0` and `1 + n` reads `n + 1`. */
static int rank(const Node *n) {
    switch (n->k) {
    case N_RESULT: return 0;
    case N_PARAM: return 1;
    case N_INT: case N_BOOL: return 3;
    default: return 2;
    }
}

static int order(Store *s, Hash a, Hash b) {
    if (a == b) return 0;
    Node *x = store_get(s, a), *y = store_get(s, b);
    int rx = rank(x), ry = rank(y);
    if (rx != ry) return rx < ry ? -1 : 1;
    if (x->k != y->k) return x->k < y->k ? -1 : 1;
    switch (x->k) {
    case N_INT: case N_BOOL: case N_PARAM: return x->ival < y->ival ? -1 : x->ival > y->ival;
    case N_UNARY: case N_BINARY:
        if (x->op != y->op) return x->op < y->op ? -1 : 1;
        break;
    case N_CALL:
        if (x->ck != y->ck) return x->ck < y->ck ? -1 : 1;
        if (x->callee != y->callee) return x->callee < y->callee ? -1 : 1;
        break;
    default: break;
    }
    Hash cx[64], cy[64];
    int nx = node_children(x, cx, 64), ny = node_children(y, cy, 64);
    for (int i = 0; i < nx && i < ny && i < 64; i++) {
        int o = order(s, cx[i], cy[i]);
        if (o) return o;
    }
    if (nx != ny) return nx < ny ? -1 : 1;
    return a < b ? -1 : 1;
}

static int mirror(int op) { /* a < b  ==  b > a */
    switch (op) {
    case OP_LT: return OP_GT;
    case OP_GT: return OP_LT;
    case OP_LE: return OP_GE;
    case OP_GE: return OP_LE;
    default: return op;
    }
}

static int negate(int op) { /* not (a < b)  ==  a >= b */
    switch (op) {
    case OP_LT: return OP_GE;
    case OP_GE: return OP_LT;
    case OP_LE: return OP_GT;
    case OP_GT: return OP_LE;
    case OP_EQ: return OP_NE;
    case OP_NE: return OP_EQ;
    default: return -1;
    }
}

static Hash lit(Store *s, NodeKind k, int64_t v) { return store_intern(s, (Node){.k = k, .ival = v}); }

/* While a function is lowered, these record which binary nodes the author
 * wrote with their operands in the other order. The first spelling of a node
 * in a function wins, so a function always prints consistently. */
static HashVec *g_flipped, *g_decided;
static bool g_flip_next; /* `not (0 >= x)` becomes `x > 0` but keeps `0 < x` order */

static bool was_flipped(Hash h) {
    if (!g_flipped) return false;
    for (int i = 0; i < g_flipped->n; i++)
        if (g_flipped->v[i] == h) return true;
    return false;
}

static void note_layout(Hash h, bool flipped) {
    if (!g_decided) return;
    for (int i = 0; i < g_decided->n; i++)
        if (g_decided->v[i] == h) return;
    PUSH(*g_decided, h);
    if (flipped) PUSH(*g_flipped, h);
}

/* Smart constructor: builds the canonical node for n. */
static Hash canon(Store *s, Node n) {
    if (n.k == N_UNARY) {
        Node *a = store_get(s, n.a);
        if (n.op == U_NEG && a->k == N_INT && a->ival != INT64_MIN) return lit(s, N_INT, -a->ival);
        if (a->k == N_UNARY && a->op == (int)n.op) return a->a; /* -(-x), not not x */
        if (n.op == U_NOT && a->k == N_BOOL) return lit(s, N_BOOL, !a->ival);
        if (n.op == U_NOT && a->k == N_BINARY && negate(a->op) >= 0) {
            g_flip_next = was_flipped(n.a);
            return canon(s, (Node){.k = N_BINARY, .op = negate(a->op), .a = a->a, .b = a->b});
        }
    }
    bool swapped = g_flip_next;
    g_flip_next = false;
    if (n.k == N_BINARY) {
        bool commutes = n.op == OP_ADD || n.op == OP_MUL || n.op == OP_EQ || n.op == OP_NE;
        if ((commutes || op_is_cmp(n.op)) && order(s, n.a, n.b) > 0) {
            Hash t = n.a; n.a = n.b; n.b = t;
            n.op = mirror(n.op);
            swapped = !swapped;
        }
        Node *b = store_get(s, n.b);
        if (b->k == N_INT) {
            if ((n.op == OP_ADD || n.op == OP_SUB) && b->ival == 0) return n.a;        /* x + 0, x - 0 */
            if (n.op == OP_MUL && b->ival == 1) return n.a;                            /* x * 1 */
            if ((n.op == OP_ADD || n.op == OP_SUB) && b->ival < 0 && b->ival != INT64_MIN)
                return canon(s, (Node){.k = N_BINARY, .op = n.op == OP_ADD ? OP_SUB : OP_ADD,
                                       .a = n.a, .b = lit(s, N_INT, -b->ival)});       /* x - -3 */
        }
        Hash h = store_intern(s, n);
        note_layout(h, swapped);
        return h;
    }
    return store_intern(s, n);
}

/* ---------- lowering ---------- */

static Hash find_label(const Labels *l, const char *name) {
    for (int i = 0; i < l->n; i++)
        if (!strcmp(l->v[i].name, name)) return l->v[i].h;
    return 0;
}

static Hash lower(Store *s, const Expr *e, const FnDef *d, const Labels *fns) {
    switch (e->k) {
    case E_INT: return lit(s, N_INT, e->ival);
    case E_BOOL: return lit(s, N_BOOL, e->ival);
    case E_RESULT: return store_intern(s, (Node){.k = N_RESULT});
    case E_VAR:
        for (int i = 0; i < d->np; i++)
            if (!strcmp(d->pnames[i], e->name)) return lit(s, N_PARAM, i);
        abort();
    case E_UNARY: return canon(s, (Node){.k = N_UNARY, .op = e->op, .a = lower(s, e->a, d, fns)});
    case E_BINARY: {
        Hash a = lower(s, e->a, d, fns), b = lower(s, e->b, d, fns);
        return canon(s, (Node){.k = N_BINARY, .op = e->op, .a = a, .b = b});
    }
    case E_IF: {
        Hash c = lower(s, e->a, d, fns), t = lower(s, e->b, d, fns), f = lower(s, e->c, d, fns);
        return canon(s, (Node){.k = N_IF, .a = c, .b = t, .c = f});
    }
    case E_CALL: {
        Node n = {.k = N_CALL, .nargs = e->nargs, .args = xmalloc(sizeof(Hash) * (size_t)(e->nargs + 1))};
        for (int i = 0; i < e->nargs; i++) n.args[i] = lower(s, e->args[i], d, fns);
        if (!strcmp(e->name, "print")) n.ck = C_PRINT;
        else if (!strcmp(e->name, d->name)) n.ck = C_RECUR;
        else { n.ck = C_FN; n.callee = find_label(fns, e->name); }
        return store_intern(s, n);
    }
    }
    abort();
}

static int cmp_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static Hash lower_fn(Store *s, const FnDef *d, const Labels *fns) {
    FnNode f = {.np = d->np, .ret = d->ret, .nreq = d->nreq, .nens = d->nens};
    f.ptypes = xmalloc(sizeof(Type) * (size_t)(d->np + 1));
    memcpy(f.ptypes, d->ptypes, sizeof(Type) * (size_t)d->np);
    f.req = xmalloc(sizeof(Hash) * (size_t)(d->nreq + 1));
    for (int i = 0; i < d->nreq; i++) f.req[i] = lower(s, d->req[i], d, fns);
    f.ens = xmalloc(sizeof(Hash) * (size_t)(d->nens + 1));
    for (int i = 0; i < d->nens; i++) f.ens[i] = lower(s, d->ens[i], d, fns);
    f.body = lower(s, d->body, d, fns);
    f.effects = xmalloc(sizeof(char *) * (size_t)(d->neff + 1));
    for (int i = 0; i < d->neff; i++) {
        bool dup = false;
        for (int j = 0; j < f.neff; j++) dup |= !strcmp(f.effects[j], d->effects[i]);
        if (!dup) f.effects[f.neff++] = d->effects[i];
    }
    qsort(f.effects, (size_t)f.neff, sizeof(char *), cmp_str);
    return store_intern(s, (Node){.k = N_FN, .fn = f});
}

static bool build(Store *s, const Defs *defs, Labels *labels, StrVec *warnings, StrVec *errs) {
    int *order_ = NULL;
    if (!check_defs(defs, &order_, errs)) return false;
    Labels out = {0};
    for (int k = 0; k < defs->n; k++) {
        const FnDef *d = &defs->v[order_[k]];
        Label l = {.name = d->name, .pnames = d->pnames};
        HashVec decided = {0};
        g_flipped = &l.flipped;
        g_decided = &decided;
        l.h = lower_fn(s, d, &out);
        g_flipped = g_decided = NULL;
        free(decided.v);
        PUSH(out, l);
    }
    StrVec w = {0};
    for (int i = 0; i < defs->n; i++)
        if (defs->v[i].nens == 0)
            PUSH(w, fmt("fn `%s` has no `ensures`: nothing states what it promises, so nothing can check it", defs->v[i].name));
    *labels = out;
    *warnings = w;
    return true;
}

/* ---------- programs ---------- */

bool program_load(const char *src, Program *p, StrVec *errs) {
    memset(p, 0, sizeof *p);
    char *err = NULL;
    if (!parse_program(src, &p->defs, &err)) { PUSH(*errs, err); return false; }
    p->store = store_new();
    return build(p->store, &p->defs, &p->labels, &p->warnings, errs);
}

Hash prog_fn(const Program *p, const char *name) { return find_label(&p->labels, name); }

FnNode *prog_fn_node(const Program *p, Hash h) {
    Node *n = store_get(p->store, h);
    if (n->k != N_FN) { fprintf(stderr, "internal: %s is not a function\n", short_hash(h)); abort(); }
    return &n->fn;
}

const char *prog_name_of(const Program *p, Hash h) {
    for (int i = 0; i < p->labels.n; i++)
        if (p->labels.v[i].h == h) return p->labels.v[i].name;
    return short_hash(h);
}

const HashVec *prog_flipped_named(const Program *p, const char *name) {
    for (int i = 0; i < p->labels.n; i++)
        if (!strcmp(p->labels.v[i].name, name)) return &p->labels.v[i].flipped;
    return NULL;
}

const HashVec *prog_flipped(const Program *p, Hash h) {
    for (int i = 0; i < p->labels.n; i++)
        if (p->labels.v[i].h == h) return &p->labels.v[i].flipped;
    return NULL;
}

char **prog_param_names(const Program *p, Hash h) {
    for (int i = 0; i < p->labels.n; i++)
        if (p->labels.v[i].h == h) return p->labels.v[i].pnames;
    FnNode *f = prog_fn_node(p, h);
    char **names = xmalloc(sizeof(char *) * (size_t)(f->np + 1));
    for (int i = 0; i < f->np; i++) names[i] = fmt("p%d", i);
    return names;
}

Program prog_clone(const Program *p) {
    Program c = *p; /* the store is shared: it only ever grows */
    c.defs.v = xmalloc(sizeof(FnDef) * (size_t)(p->defs.n + 1));
    memcpy(c.defs.v, p->defs.v, sizeof(FnDef) * (size_t)p->defs.n);
    c.defs.cap = p->defs.n;
    return c;
}

bool prog_edit(Program *p, const char *fn_src, EditReport *rep, StrVec *errs) {
    memset(rep, 0, sizeof *rep);
    Defs parsed = {0};
    char *err = NULL;
    if (!parse_program(fn_src, &parsed, &err)) { PUSH(*errs, err); return false; }
    if (parsed.n != 1) { PUSH(*errs, fmt("an edit replaces exactly one function, got %d", parsed.n)); return false; }
    Program next = prog_clone(p);
    int at = -1;
    for (int i = 0; i < next.defs.n; i++)
        if (!strcmp(next.defs.v[i].name, parsed.v[0].name)) at = i;
    if (at >= 0) next.defs.v[at] = parsed.v[0];
    else PUSH(next.defs, parsed.v[0]);
    size_t before = p->store->count;
    if (!build(p->store, &next.defs, &next.labels, &next.warnings, errs)) return false;
    for (int i = 0; i < next.defs.n; i++) {
        const char *name = next.defs.v[i].name;
        Hash old = prog_fn(p, name), now = prog_fn(&next, name);
        if (old == now) PUSH(rep->unchanged, (char *)name);
        else { EditEntry e = {(char *)name, old, now}; PUSH(rep->changed, e); }
    }
    rep->new_nodes = p->store->count - before;
    *p = next;
    return true;
}
