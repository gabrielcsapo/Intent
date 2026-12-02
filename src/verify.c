/* Static contract checking.
 *
 * The goal is proof: translate requires/body/ensures to SMT and ask a solver
 * for a model of `requires and not ensures`. A model is a counterexample;
 * `unsat` is a proof. That backend goes here, next to bounded_check.
 *
 * The prototype ships a bounded checker: it tries every input in a small
 * range plus the boundaries around each literal the function mentions
 * (`qty >= 100` adds 99, 100, 101), smallest first, so a failure comes back
 * as a small concrete input. A pass is evidence, not proof. */
#include "intent.h"
#include <stdlib.h>
#include <string.h>

typedef VEC(int64_t) I64Vec;

static void literals(const Program *p, Hash f, Hash h, HashVec *seen, I64Vec *out) {
    for (int i = 0; i < seen->n; i++)
        if (seen->v[i] == h) return;
    PUSH(*seen, h);
    Node *n = store_get(p->store, h);
    if (n->k == N_INT) { PUSH(*out, n->ival); return; }
    if (n->k == N_FN && h != f) return;
    Hash kids[64];
    int k = node_children(n, kids, 64);
    for (int i = 0; i < k && i < 64; i++) literals(p, f, kids[i], seen, out);
}

typedef struct { int64_t *v; int size; } Combo;

static int by_size(const void *a, const void *b) {
    const Combo *x = a, *y = b;
    return (x->size > y->size) - (x->size < y->size);
}

static int64_t mag(int64_t v) { return v < 0 ? (v == INT64_MIN ? INT64_MAX : -v) : v; }

Verdict bounded_check(const Program *p, Cache *c, Hash f, int radius) {
    const FnNode *fn = prog_fn_node(p, f);
    if (fn->neff) return (Verdict){.k = V_SKIP, .why = fmt("uses %s; checked at runtime only", fn->effects[0])};

    HashVec seen = {0};
    I64Vec lits = {0};
    literals(p, f, f, &seen, &lits);
    I64Vec ints = {0};
    PUSH(ints, 0);
    for (int k = 1; k <= radius; k++) { PUSH(ints, k); PUSH(ints, -k); }
    for (int i = 0; i < lits.n; i++) {
        int64_t around[3] = {lits.v[i] == INT64_MIN ? lits.v[i] : lits.v[i] - 1, lits.v[i], lits.v[i] == INT64_MAX ? lits.v[i] : lits.v[i] + 1};
        for (int j = 0; j < 3; j++) {
            bool dup = false;
            for (int q = 0; q < ints.n; q++) dup |= ints.v[q] == around[j];
            if (!dup) PUSH(ints, around[j]);
        }
    }

    long total = 1;
    for (int i = 0; i < fn->np; i++) total *= fn->ptypes[i] == T_BOOL ? 2 : ints.n;
    if (total > 200000) return (Verdict){.k = V_SKIP, .why = fmt("%ld inputs is too many for the bounded checker", total)};

    Combo *combos = xmalloc(sizeof(Combo) * (size_t)total);
    for (long i = 0; i < total; i++) {
        combos[i].v = xmalloc(sizeof(int64_t) * (size_t)(fn->np + 1));
        long rest = i;
        for (int k = 0; k < fn->np; k++) {
            int dn = fn->ptypes[k] == T_BOOL ? 2 : ints.n;
            int64_t v = fn->ptypes[k] == T_BOOL ? rest % dn : ints.v[rest % dn];
            rest /= dn;
            combos[i].v[k] = v;
            int64_t m = mag(v);
            combos[i].size = combos[i].size + (m > 1000000 ? 1000000 : (int)m);
        }
    }
    qsort(combos, (size_t)total, sizeof(Combo), by_size);

    int tried = 0;
    for (long i = 0; i < total; i++) {
        Machine m;
        machine_init(&m, p, c);
        bool accepted = true;
        for (int r = 0; r < fn->nreq && accepted; r++) {
            int64_t ok;
            accepted = m_eval(&m, f, fn->req[r], combos[i].v, false, 0, &ok) && ok;
        }
        if (!accepted) continue;
        tried++;
        int64_t out;
        if (!m_call(&m, f, combos[i].v, fn->np, &out))
            return (Verdict){.k = V_CEX, .inputs = combos[i].v, .nin = fn->np, .fail = m.fail, .tried = tried};
    }
    return (Verdict){.k = V_HELD, .tried = tried};
}
