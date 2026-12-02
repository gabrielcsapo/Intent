/* Laws: 'law name(params) = A == B' says that B means A. A module states its own laws.
   The hash reads code shaped like B as A, the checker turns a loop shaped like B into an
   error whose fix is A (when A calls the module's own function), and 'intent-ref test'
   runs each law of the file under test as a property.

   Matching is first-order with one higher-order case. A law's parameters are its
   metavariables: each matches any expression, and a repeated one must match the same
   expression each time. A function parameter applied to names that B binds (f(x) inside
   'for x in xs ...') matches any pure expression E that uses no other name B binds; the
   parameter then stands for 'fn (x) = E'. */
#include "ref.h"
#include <string.h>
#include <stdlib.h>

Node *law_lhs(Fn *law) { return law->body->kids[0]; }
Node *law_rhs(Fn *law) { return law->body->kids[1]; }
const char *law_module(Fn *law) { return law->module ? law->module : prog.module; }

static Fn *callee_fn(Node *n) {
  if ((n->kind == N_VAR && n->slot < 0) || n->kind == N_QNAME) return n->fn;
  return NULL;
}
static int is_meta(Fn *law, Node *p) { return p->kind == N_VAR && !p->fn && p->depth == 0 && p->slot >= 0 && p->slot < law->nparams; }
static int is_local(Fn *law, Node *p) { return p->kind == N_VAR && !p->fn && p->depth == 0 && p->slot >= law->nparams; }

int node_eq(Node *a, Node *b) {
  if (a == b) return 1;
  if (!a || !b || a->kind != b->kind || a->nkids != b->nkids || a->ival != b->ival) return 0;
  if (a->name != b->name || a->name2 != b->name2 || a->fn != b->fn || a->ctor != b->ctor) return 0;
  if (a->slot != b->slot || a->depth != b->depth || a->slot2 != b->slot2) return 0;
  if (a->kind == N_LAMBDA) return 0;
  for (int i = 0; i < a->nkids; i++) if (!node_eq(a->kids[i], b->kids[i])) return 0;
  return 1;
}

/* does n use slot s of the frame it sits in (depth counts lambdas crossed) */
static int uses_slot(Node *n, int s, int depth) {
  if (!n || s < 0) return 0;
  if (n->kind == N_VAR && !n->fn && n->slot == s && n->depth == depth) return 1;
  if (n->kind == N_LAMBDA) return uses_slot(n->fn->body, s, depth + 1);
  for (int i = 0; i < n->nkids; i++) if (uses_slot(n->kids[i], s, depth)) return 1;
  return 0;
}

static int bind_local(LawBind *b, int lslot, int tslot) {
  if (lslot < 0) return tslot < 0;
  if (lslot >= LAW_MAXSLOTS) return 0;
  if (b->lmap[lslot] != -2) return b->lmap[lslot] == tslot;
  b->lmap[lslot] = tslot;
  return 1;
}

static int match_pat(Fn *law, Node *p, Node *t, LawBind *b) {
  switch (p->kind) {
  case P_WILD: return t->kind == P_WILD;
  case P_BIND:
    if (t->kind == P_BIND) return bind_local(b, p->slot, t->slot);
    if (t->kind == P_WILD) return bind_local(b, p->slot, -1);
    return 0;
  case P_INT: case P_BOOL: return t->kind == p->kind && t->ival == p->ival;
  case P_TEXT: return t->kind == P_TEXT && t->name == p->name;
  case P_CTOR:
    if (t->kind != P_CTOR || t->ctor != p->ctor || t->nkids != p->nkids) return 0;
    for (int i = 0; i < p->nkids; i++) if (!match_pat(law, p->kids[i], t->kids[i], b)) return 0;
    return 1;
  case P_LIST:
    if (t->kind != P_LIST || t->nkids != p->nkids || (t->name2 != NULL) != (p->name2 != NULL)) return 0;
    for (int i = 0; i < p->nkids; i++) if (!match_pat(law, p->kids[i], t->kids[i], b)) return 0;
    return !p->name2 || bind_local(b, p->slot2, t->slot2);
  default: return 0;
  }
}

static int match(Fn *law, Node *p, Node *t, LawBind *b);

/* the law's cases in any order: each one matches a different case of t */
static int match_cases(Fn *law, Node *p, Node *t, LawBind *b, int k, int *used) {
  int nc = p->nkids - 1;
  if (k == nc) return 1;
  for (int j = 0; j < nc; j++) {
    if (used[j]) continue;
    LawBind save = *b;
    Node *pc = p->kids[k + 1], *tc = t->kids[j + 1];
    if (match_pat(law, pc->kids[0], tc->kids[0], b) && match(law, pc->kids[1], tc->kids[1], b)) {
      used[j] = 1;
      if (match_cases(law, p, t, b, k + 1, used)) return 1;
      used[j] = 0;
    }
    *b = save;
  }
  return 0;
}

static int match_kids(Fn *law, Node *p, Node *t, LawBind *b, int from) {
  if (p->nkids != t->nkids) return 0;
  for (int i = from; i < p->nkids; i++) {
    if (!p->kids[i] || !t->kids[i]) { if (p->kids[i] != t->kids[i]) return 0; continue; }
    if (!match(law, p->kids[i], t->kids[i], b)) return 0;
  }
  return 1;
}

/* f(x, y) in B, f a metavariable and x, y names B binds: t is f's body */
static int match_applied(Fn *law, Node *p, Node *t, LawBind *b) {
  int m = p->kids[0]->slot, na = p->nkids - 1;
  if (na < 1 || na > 4 || t->effectful) return 0;
  int img[4];
  for (int i = 0; i < na; i++) {
    int ls = p->kids[i + 1]->slot;
    if (ls >= LAW_MAXSLOTS || b->lmap[ls] == -2) return 0;
    img[i] = b->lmap[ls];
  }
  /* t may use the applied names, and no other name that B binds */
  for (int s = law->nparams; s < law->nslots && s < LAW_MAXSLOTS; s++) {
    if (b->lmap[s] < 0) continue;
    int applied = 0;
    for (int i = 0; i < na; i++) if (img[i] == b->lmap[s]) applied = 1;
    if (!applied && uses_slot(t, b->lmap[s], 0)) return 0;
  }
  if (b->node[m]) {
    if (!b->miller[m] || b->nb[m] != na) return 0;
    for (int i = 0; i < na; i++) if (b->bslot[m][i] != img[i]) return 0;
    return node_eq(b->node[m], t);
  }
  b->node[m] = t; b->miller[m] = 1; b->nb[m] = na;
  for (int i = 0; i < na; i++) b->bslot[m][i] = img[i];
  return 1;
}

static int applied_meta(Fn *law, Node *p) {
  if (p->kind != N_CALL || !is_meta(law, p->kids[0])) return 0;
  for (int i = 1; i < p->nkids; i++) {
    if (!is_local(law, p->kids[i])) return 0;
    for (int j = 1; j < i; j++) if (p->kids[j]->slot == p->kids[i]->slot) return 0;
  }
  return p->nkids > 1;
}

static int match(Fn *law, Node *p, Node *t, LawBind *b) {
  if (is_meta(law, p)) {
    int m = p->slot;
    if (b->node[m]) return !b->miller[m] && node_eq(b->node[m], t);
    b->node[m] = t;
    return 1;
  }
  if (applied_meta(law, p)) return match_applied(law, p, t, b);
  if (is_local(law, p)) return t->kind == N_VAR && !t->fn && t->depth == 0 && t->slot >= 0 && p->slot < LAW_MAXSLOTS && b->lmap[p->slot] == t->slot;
  Fn *pf = callee_fn(p);
  if (pf) { Fn *tf = callee_fn(t); return tf == pf && t->is_const == p->is_const; }
  if (p->kind != t->kind) return 0;
  switch (p->kind) {
  case N_INT: case N_BOOL: return p->ival == t->ival;
  case N_TEXT: return p->name == t->name;
  case N_UNIT: return 1;
  case N_BIN: {
    if (p->ival != t->ival) return 0;
    int op = (int)p->ival;
    LawBind save = *b;
    if (match(law, p->kids[0], t->kids[0], b) && match(law, p->kids[1], t->kids[1], b)) return 1;
    *b = save;
    if (op == OP_ADD || op == OP_MUL || op == OP_EQ || op == OP_NE) {
      if (match(law, p->kids[0], t->kids[1], b) && match(law, p->kids[1], t->kids[0], b)) return 1;
      *b = save;
    }
    return 0;
  }
  case N_CALL: case N_LIST: case N_INTERP: case N_CONCAT: case N_IF: case N_NOT: case N_NEG:
  case N_CTOR: case N_RANGE:
    if (p->ctor != t->ctor || (p->kind == N_RANGE && p->ival != t->ival)) return 0;
    return match_kids(law, p, t, b, 0);
  case N_RECORD:
    if (p->ctor != t->ctor || p->nkids != t->nkids) return 0;
    for (int i = 0; i < p->nkids; i++) if (p->kids[i]->name != t->kids[i]->name || !match(law, p->kids[i]->kids[0], t->kids[i]->kids[0], b)) return 0;
    return 1;
  case N_FIELD: case N_IS: return p->name == t->name && match_kids(law, p, t, b, 0);
  case N_DO:
    if (p->nkids != t->nkids) return 0;
    for (int i = 0; i < p->nkids; i++) {
      Node *a = p->kids[i], *c = t->kids[i];
      if (a->kind == N_LET) {
        if (c->kind != N_LET || a->ival != c->ival || !match(law, a->kids[0], c->kids[0], b) || !bind_local(b, a->slot, c->slot)) return 0;
      } else if (!match(law, a, c, b)) return 0;
    }
    return 1;
  case N_FOR:
    if ((p->name2 != NULL) != (t->name2 != NULL)) return 0;
    if (!match(law, p->kids[0], t->kids[0], b)) return 0;
    if ((p->kids[1] != NULL) != (t->kids[1] != NULL)) return 0;
    if (p->kids[1] && !match(law, p->kids[1], t->kids[1], b)) return 0;
    if (!bind_local(b, p->slot, t->slot)) return 0;
    if (p->name2 && !bind_local(b, p->slot2, t->slot2)) return 0;
    return match(law, p->kids[2], t->kids[2], b);
  case N_MATCH: {
    if (p->nkids != t->nkids || p->nkids > 9 || !match(law, p->kids[0], t->kids[0], b)) return 0;
    int used[8] = {0};
    return match_cases(law, p, t, b, 0, used);
  }
  default: return 0;
  }
}

/* Rule S3: a law may stand for code only if both evaluate the same things. The left side
   is a call, which computes every argument; the right side may compute a parameter only on
   some paths (the fallback of unwrap_or's match is computed only for None). Such a
   parameter may only match code that can't fail and has no effect, or the two spellings
   would differ when it fails. strict(p, m): every path through p computes metavariable m. */
static int strict(Fn *law, Node *p, int m) {
  if (!p) return 0;
  if (is_meta(law, p)) return p->slot == m;
  switch (p->kind) {
  case N_LAMBDA: return 0;
  case N_IF: return strict(law, p->kids[0], m) || (strict(law, p->kids[1], m) && strict(law, p->kids[2], m));
  case N_MATCH: {
    if (strict(law, p->kids[0], m)) return 1;
    for (int i = 1; i < p->nkids; i++) if (!strict(law, p->kids[i]->kids[1], m)) return 0;
    return p->nkids > 1;
  }
  case N_BIN: if (p->ival == OP_AND || p->ival == OP_OR) return strict(law, p->kids[0], m); break;
  case N_FOR: return strict(law, p->kids[0], m) || strict(law, p->kids[1], m);
  case N_RECORD: for (int i = 0; i < p->nkids; i++) if (strict(law, p->kids[i]->kids[0], m)) return 1; return 0;
  default: break;
  }
  for (int i = 0; i < p->nkids; i++) if (strict(law, p->kids[i], m)) return 1;
  return 0;
}
/* can't fail and has no effect */
int node_total(Node *t) {
  if (!t || t->effectful) return 0;
  switch (t->kind) {
  case N_INT: case N_TEXT: case N_BOOL: case N_UNIT: case N_LAMBDA: case N_QNAME: case N_RESULT: return 1;
  case N_VAR: return !t->is_const;
  case N_FIELD: case N_IS: case N_NOT: return node_total(t->kids[0]);
  case N_BIN: if (t->ival == OP_ADD || t->ival == OP_SUB || t->ival == OP_MUL) return 0; /* fall through */
  case N_CTOR: case N_LIST: case N_INTERP: case N_CONCAT:
    for (int i = 0; i < t->nkids; i++) if (!node_total(t->kids[i])) return 0;
    return 1;
  case N_RECORD:
    for (int i = 0; i < t->nkids; i++) if (!node_total(t->kids[i]->kids[0])) return 0;
    return 1;
  default: return 0;
  }
}
static int sound_binding(Fn *law, LawBind *b) {
  Node *rhs = law_rhs(law);
  for (int i = 0; i < law->nparams && i < 16; i++) {
    if (!b->node[i] || b->miller[i]) continue;
    if (b->node[i]->effectful) return 0;
    if (!strict(law, rhs, i) && !node_total(b->node[i])) return 0;
  }
  return 1;
}

void law_bind_init(LawBind *b) { memset(b, 0, sizeof *b); for (int i = 0; i < LAW_MAXSLOTS; i++) b->lmap[i] = -2; }

/* the first law, in the order modules were loaded and laws written, whose right side t
   matches; laws of the module 'home' are skipped there, since that module defines them */
Fn *law_match(Node *t, const char *home, int loops_only, LawBind *b) {
  for (int i = 0; i < prog.nlaws; i++) {
    Fn *law = prog.laws[i];
    if (!law->body || law->body->kind != N_BIN || law->body->ival != OP_EQ) continue;
    Node *rhs = law_rhs(law);
    if (rhs->kind != t->kind) continue;
    if (loops_only && rhs->kind != N_FOR) continue;
    const char *lm = law_module(law);
    if (home && lm && !strcmp(home, lm)) continue;
    law_bind_init(b);
    if (match(law, rhs, t, b) && sound_binding(law, b)) return law;
  }
  return NULL;
}

/* A as code to write in place of t: metavariables replaced by the code they matched, and
   the module's own functions qualified with the alias the file uses for it */
static void put(char **o, size_t *n, size_t *cap, const char *s, size_t len) {
  if (*n + len + 1 > *cap) { *cap = (*n + len + 1) * 2; *o = realloc(*o, *cap); }
  memcpy(*o + *n, s, len); *n += len; (*o)[*n] = 0;
}
static int tparam(Fn *law, Type *t) {
  if (!t || t->kind != TY_NAMED) return 1;
  for (int i = 0; i < law->ntparams; i++) if (law->tparams[i] == t->name) return 1;
  for (int i = 0; i < t->nargs; i++) if (tparam(law, t->args[i])) return 1;
  return 0;
}
static void collect(Fn *law, Node *n, Node **out, int *k) {
  if (!n || *k >= 64) return;
  if (is_meta(law, n) || (callee_fn(n) && callee_fn(n)->module == law->module && n->kind == N_VAR)) { out[(*k)++] = n; return; }
  for (int i = 0; i < n->nkids; i++) collect(law, n->kids[i], out, k);
}
static int by_off(const void *a, const void *b) { return (*(Node *const *)a)->off - (*(Node *const *)b)->off; }

char *law_fix(Fn *law, LawBind *b, const char *alias, Node *subject) {
  Node *a = law_lhs(law);
  Node *pts[64]; int k = 0;
  collect(law, a, pts, &k);
  qsort(pts, k, sizeof(Node *), by_off);
  char *o = NULL; size_t n = 0, cap = 0;
  put(&o, &n, &cap, "", 0);
  int at = a->off;
  for (int i = 0; i < k; i++) {
    Node *p = pts[i];
    put(&o, &n, &cap, a->src + at, (size_t)(p->off - at));
    if (is_meta(law, p)) {
      int m = p->slot;
      Node *v = b->node[m];
      if (!v) put(&o, &n, &cap, "...", 3);
      else if (b->miller[m]) {
        Type *ft = law->ptypes[m];
        put(&o, &n, &cap, "fn (", 4);
        for (int j = 0; j < b->nb[m]; j++) {
          /* the subject's name for the j-th bound slot */
          const char *nm = "_";
          if (subject && subject->kind == N_FOR && subject->slot == b->bslot[m][j] && subject->name) nm = subject->name;
          if (j) put(&o, &n, &cap, ", ", 2);
          put(&o, &n, &cap, nm, strlen(nm));
          put(&o, &n, &cap, ": ...", 5);
        }
        put(&o, &n, &cap, ") -> ", 5);
        const char *r = ft && ft->kind == TY_FN && ft->ret && !tparam(law, ft->ret) ? type_str(ft->ret) : "...";
        put(&o, &n, &cap, r, strlen(r));
        put(&o, &n, &cap, " = ", 3);
        const char *e = node_src(v); put(&o, &n, &cap, e, strlen(e));
      } else { const char *e = node_src(v); put(&o, &n, &cap, e, strlen(e)); }
    } else {
      put(&o, &n, &cap, alias, strlen(alias)); put(&o, &n, &cap, ".", 1);
      put(&o, &n, &cap, a->src + p->off, (size_t)(p->end - p->off));
    }
    at = p->end;
  }
  put(&o, &n, &cap, a->src + at, (size_t)(a->end - at));
  return o;
}

/* the name the outermost call of A has in the user's file, e.g. "list.map" */
char *law_head(Fn *law, const char *alias) {
  Node *a = law_lhs(law);
  Node *c = a->kind == N_CALL ? a->kids[0] : a;
  const char *s = c->src + c->off;
  size_t len = (size_t)(c->end - c->off);
  char *o = malloc(strlen(alias) + len + 2);
  sprintf(o, "%s.%.*s", alias, (int)len, s);
  return o;
}

/* A calls a function of the law's own module */
int law_names_call(Fn *law) {
  Node *a = law_lhs(law);
  if (a->kind != N_CALL) return 0;
  Fn *f = callee_fn(a->kids[0]);
  return f && f->module == law->module && a->kids[0]->kind == N_VAR;
}
