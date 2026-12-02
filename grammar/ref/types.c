/* Rule S13: every expression has one type, known before the program runs.
   This pass runs after check.c has resolved names, slots and constructors. It infers the
   type of each expression from the signatures (which are written out in full) with
   unification for generics, and rejects a program in which any part would meet a value of
   the wrong type, whether or not that part ever runs. */
#include "ref.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

typedef struct TT TT;
enum { K_VAR, K_CON, K_FN, K_ERR };
struct TT {
  int k;
  const char *name;          /* K_CON: Int, List, a type's qname, or 'T for a type parameter */
  TT **a; int n;             /* K_CON: type arguments; K_FN: parameter types */
  TT *ret;                   /* K_FN */
  TT *link;                  /* K_VAR: bound to */
  int id;
};

static const char *S_INT, *S_BOOL, *S_TEXT, *S_UNIT, *S_LIST;
static int next_id;
static Fn *cur;              /* the function (or lambda) whose body is being typed */
static int nerr_here;        /* errors in the current top-level item */

static TT *mk(int k) { TT *t = xalloc(sizeof *t); t->k = k; t->id = ++next_id; return t; }
static TT *var(void) { return mk(K_VAR); }
static TT *con(const char *name, int n) { TT *t = mk(K_CON); t->name = name; t->n = n; t->a = n ? xalloc(sizeof(TT *) * n) : NULL; return t; }
static TT *con0(const char *name) { return con(name, 0); }
static TT *list_of(TT *x) { TT *t = con(S_LIST, 1); t->a[0] = x; return t; }
static TT *T_ERR;

static TT *prune(TT *t) {
  while (t->k == K_VAR && t->link) t = t->link;
  return t;
}

/* ---------- printing ---------- */
static void pr(TT *t, char *b, size_t cap) {
  t = prune(t);
  size_t len = strlen(b);
  if (len + 40 > cap) return;
  switch (t->k) {
  case K_VAR: strcat(b, "_"); return;
  case K_ERR: strcat(b, "?"); return;
  case K_CON: {
    const char *nm = t->name[0] == '\'' ? t->name + 1 : t->name;
    strncat(b, nm, cap - len - 1);
    if (t->n) {
      strcat(b, "[");
      for (int i = 0; i < t->n; i++) { if (i) strcat(b, ", "); pr(t->a[i], b, cap); }
      strcat(b, "]");
    }
    return;
  }
  case K_FN:
    strcat(b, "fn (");
    for (int i = 0; i < t->n; i++) { if (i) strcat(b, ", "); pr(t->a[i], b, cap); }
    strcat(b, ") -> ");
    pr(t->ret, b, cap);
    return;
  }
}
static const char *show(TT *t) {
  char b[400]; b[0] = 0; pr(t, b, sizeof b);
  return in(b);
}

/* ---------- unification ---------- */
static int occurs(TT *v, TT *t) {
  t = prune(t);
  if (t == v) return 1;
  for (int i = 0; i < t->n; i++) if (occurs(v, t->a[i])) return 1;
  return t->k == K_FN && occurs(v, t->ret);
}
static int unify(TT *a, TT *b) {
  a = prune(a); b = prune(b);
  if (a == b) return 1;
  if (a->k == K_ERR || b->k == K_ERR) return 1;
  if (a->k == K_VAR) { if (occurs(a, b)) return 0; a->link = b; return 1; }
  if (b->k == K_VAR) { if (occurs(b, a)) return 0; b->link = a; return 1; }
  if (a->k != b->k) return 0;
  if (a->k == K_CON) {
    if (a->name != b->name || a->n != b->n) return 0;
    for (int i = 0; i < a->n; i++) if (!unify(a->a[i], b->a[i])) return 0;
    return 1;
  }
  if (a->n != b->n) return 0;
  for (int i = 0; i < a->n; i++) if (!unify(a->a[i], b->a[i])) return 0;
  return unify(a->ret, b->ret);
}
static int is(TT *t, const char *name) { t = prune(t); return t->k == K_CON && t->name == name; }
static int known(TT *t) { t = prune(t); return t->k != K_VAR; }

static void terr(Node *at, const char *fmt, ...) {
  char msg[900];
  va_list ap; va_start(ap, fmt); vsnprintf(msg, sizeof msg, fmt, ap); va_end(ap);
  error_at(at->line, at->col, "%s", msg);
  nerr_here++;
}

/* got must be want; on a mismatch say what it is and what wanted it */
static void expect(Node *at, TT *want, TT *got, const char *why) {
  TT *w0 = prune(want), *g0 = prune(got);
  if (unify(want, got)) return;
  terr(at, "this is %s, but %s", show(g0), why ? why : show(w0));
}

/* ---------- from written types ---------- */
typedef struct { const char **names; TT **types; int n; } Subst;

static TT *conv(Type *t, Subst *s) {
  if (!t) return con0(S_UNIT);
  if (t->kind == TY_FN) {
    TT *f = mk(K_FN); f->n = t->nargs; f->a = t->nargs ? xalloc(sizeof(TT *) * t->nargs) : NULL;
    for (int i = 0; i < t->nargs; i++) f->a[i] = conv(t->args[i], s);
    f->ret = conv(t->ret, s);
    return f;
  }
  if (!t->resolved) {        /* a type parameter */
    for (int i = 0; s && i < s->n; i++) if (s->names[i] == t->name) return s->types[i];
    char b[200]; snprintf(b, sizeof b, "'%s", t->name);
    return con0(in(b));
  }
  TT *c = con(t->name, t->nargs);
  for (int i = 0; i < t->nargs; i++) c->a[i] = conv(t->args[i], s);
  return c;
}
static Subst fresh(const char **names, int n) {
  Subst s = { names, n ? xalloc(sizeof(TT *) * n) : NULL, n };
  for (int i = 0; i < n; i++) s.types[i] = var();
  return s;
}
/* the type of a top-level function used as a value or called: its signature, with a fresh
   type for each of its type parameters */
static TT *fn_type(Fn *f) {
  Subst s = fresh(f->tparams, f->ntparams);
  TT *t = mk(K_FN); t->n = f->nparams; t->a = f->nparams ? xalloc(sizeof(TT *) * f->nparams) : NULL;
  for (int i = 0; i < f->nparams; i++) t->a[i] = conv(f->ptypes[i], &s);
  t->ret = conv(f->ret, &s);
  return t;
}
/* a constructor's owner type with fresh arguments, and its fields under them */
static TT *ctor_type(Ctor *c, TT ***fields) {
  TypeDecl *td = c->owner;
  Subst s = fresh(td->tparams, td->ntparams);
  TT *t = con(td->qname, td->ntparams);
  for (int i = 0; i < td->ntparams; i++) t->a[i] = s.types[i];
  if (fields) {
    *fields = c->nfields ? xalloc(sizeof(TT *) * c->nfields) : NULL;
    for (int k = 0; k < c->nfields; k++) (*fields)[k] = conv(c->ftypes[k], &s);
  }
  return t;
}

/* ---------- locals: one type per slot of each function ---------- */
typedef struct { Fn *f; TT **slots; Fn **poly; int n; } SlotTab;
static SlotTab tabs[4096]; static int ntabs;
static TT **slots_of(Fn *f) {
  for (int i = ntabs - 1; i >= 0; i--) if (tabs[i].f == f) return tabs[i].slots;
  if (ntabs == 4096) die("too many functions to type");
  int n = f->nslots + 2;
  TT **s = xalloc(sizeof(TT *) * n);
  for (int i = 0; i < n; i++) s[i] = var();
  tabs[ntabs].f = f; tabs[ntabs].slots = s; tabs[ntabs].poly = xalloc(sizeof(Fn *) * n); tabs[ntabs].n = n; ntabs++;
  return s;
}
/* 'let rev = list.reverse' names a generic function, so each use of rev gets fresh types */
static Fn **poly_of(Fn *f) {
  slots_of(f);
  for (int i = ntabs - 1; i >= 0; i--) if (tabs[i].f == f) return tabs[i].poly;
  return NULL;
}
static TT *fn_type(Fn *f);
static TT *slot_type(Fn *f, int depth, int slot) {
  while (depth-- > 0 && f->parent) f = f->parent;
  Fn *g = poly_of(f)[slot];
  return g ? fn_type(g) : slots_of(f)[slot];
}

/* ---------- checks that wait for the end of a function ---------- */
enum { D_FIELD, D_CAT, D_HOLE, D_UPDATE };
typedef struct { int kind; Node *n; TT *a, *b; } Deferred;
static Deferred dq[8192]; static int ndq;

static TypeDecl *record_of(TT *t) {
  t = prune(t);
  if (t->k != K_CON) return NULL;
  TypeDecl *td = find_type(t->name);
  return td && td->is_record ? td : NULL;
}
static TT *field_of(TT *rec, const char *name, int *idx) {
  rec = prune(rec);
  TypeDecl *td = record_of(rec);
  if (!td) return NULL;
  Ctor *c = td->ctors[0];
  for (int k = 0; k < c->nfields; k++)
    if (c->fnames[k] == name) {
      Subst s = { td->tparams, rec->a, td->ntparams };
      if (idx) *idx = k;
      return conv(c->ftypes[k], &s);
    }
  return NULL;
}
/* returns 1 when settled (well typed or reported), 0 when it can't be told yet */
static int settle(Deferred *d, int last) {
  Node *n = d->n;
  switch (d->kind) {
  case D_FIELD: {
    TT *r = prune(d->a);
    if (r->k == K_VAR) {
      if (!last) return 0;
      if (n->ctor) {           /* only one record has this field */
        Ctor *c = n->ctor; TT **ft; TT *t = ctor_type(c, &ft);
        unify(r, t); expect(n, d->b, ft[n->field_index], NULL);
        return 1;
      }
      terr(n, "nothing here says which record '.%s' reads; give the value a type, as in 'fn (p: Point) -> ...'", n->name);
      return 1;
    }
    if (r->k == K_ERR) return 1;
    TypeDecl *td = record_of(r);
    if (!td) { terr(n->kids[0], "'.%s' reads a record field, but this is %s", n->name, show(r)); return 1; }
    int idx = -1;
    TT *ft = field_of(r, n->name, &idx);
    if (!ft) { terr(n, "%s has no field '%s'", show(r), n->name); return 1; }
    n->ctor = td->ctors[0]; n->field_index = idx;   /* the hash names the field by this place */
    expect(n, ft, d->b, NULL);
    return 1;
  }
  case D_UPDATE: {
    TT *r = prune(d->a);
    if (r->k == K_VAR) {
      if (!last) return 0;
      terr(n, "nothing here says which record this 'with' updates; give the value a type");
      return 1;
    }
    if (r->k == K_ERR) return 1;
    if (!record_of(r)) { terr(n->kids[0], "'with' updates a record, but this is %s", show(r)); return 1; }
    n->ctor = record_of(r)->ctors[0];                /* the hash names each field by its place here */
    for (int i = 1; i < n->nkids; i++) {
      Node *fi = n->kids[i];
      TT *ft = field_of(r, fi->name, NULL);
      if (!ft) { terr(fi, "%s has no field '%s'", show(r), fi->name); continue; }
      char why[300]; snprintf(why, sizeof why, "%s.%s is %s", show(r), fi->name, show(ft));
      expect(fi->kids[0], ft, (TT *)fi->cache, why);
    }
    return 1;
  }
  case D_CAT: {
    TT *t = prune(d->a);
    if (t->k == K_VAR) return !last ? 0 : 1;
    if (t->k == K_ERR || is(t, S_TEXT) || is(t, S_LIST)) return 1;
    terr(n, "'++' joins two Texts or two Lists, not %s", show(t));
    return 1;
  }
  case D_HOLE: {
    TT *t = prune(d->a);
    if (t->k == K_VAR) return !last ? 0 : 1;
    if (t->k == K_ERR || is(t, S_INT) || is(t, S_BOOL) || is(t, S_TEXT)) return 1;
    terr(n, "an interpolation hole takes Int, Bool or Text, not %s; turn it into Text first", show(t));
    return 1;
  }
  }
  return 1;
}
static void defer(int kind, Node *n, TT *a, TT *b) {
  if (ndq == 8192) die("too many checks waiting");
  Deferred d = { kind, n, a, b };
  if (settle(&d, 0)) return;
  dq[ndq++] = d;
}
static void settle_all(void) {
  for (int round = 0; round < 4 && ndq; round++) {
    int w = 0;
    for (int i = 0; i < ndq; i++) if (!settle(&dq[i], 0)) dq[w++] = dq[i];
    ndq = w;
  }
  for (int i = 0; i < ndq; i++) settle(&dq[i], 1);
  ndq = 0;
}

/* ---------- expressions ---------- */
static TT *infer(Node *n);
static void against(Node *n, TT *want, const char *why);
static void type_case(Node *c, TT *scrut, TT *want, const char *why);
static void type_block(Node *b, TT *want, const char *why);

static const char *callee_name(Node *c) {
  char b[200];
  if (c->kind == N_QNAME) snprintf(b, sizeof b, "'%s.%s'", c->name, c->name2);
  else if (c->kind == N_VAR) snprintf(b, sizeof b, "'%s'", c->name);
  else return "this function";
  return in(b);
}

static TT *infer_call(Node *n) {
  Node *callee = n->kids[0];
  int nargs = n->nkids - 1;
  TT *ft;
  Fn *direct = NULL;
  if (callee->kind == N_QNAME && callee->fn) { direct = callee->fn; ft = fn_type(direct); }
  else if (callee->kind == N_VAR && callee->fn && !callee->is_const) { direct = callee->fn; ft = fn_type(direct); }
  else ft = infer(callee);
  ft = prune(ft);
  if (ft->k == K_ERR) { for (int i = 1; i < n->nkids; i++) infer(n->kids[i]); return T_ERR; }
  if (ft->k == K_VAR) {
    TT *f = mk(K_FN); f->n = nargs; f->a = xalloc(sizeof(TT *) * (nargs + 1));
    for (int i = 0; i < nargs; i++) f->a[i] = var();
    f->ret = var(); unify(ft, f); ft = f;
  }
  if (ft->k != K_FN) {
    terr(callee, "this is %s, not a function, so it can't be called", show(ft));
    for (int i = 1; i < n->nkids; i++) infer(n->kids[i]);
    return T_ERR;
  }
  if (ft->n != nargs) {
    terr(n, "%s takes %d argument(s), not %d", callee_name(callee), ft->n, nargs);
    for (int i = 1; i < n->nkids; i++) infer(n->kids[i]);
    return T_ERR;
  }
  for (int i = 0; i < nargs; i++) {
    char why[400];
    TT *p = ft->a[i];
    if (direct) snprintf(why, sizeof why, "%s takes %s for '%s'", callee_name(callee), show(p), direct->pnames[i]);
    else snprintf(why, sizeof why, "%s takes %s here", callee_name(callee), show(p));
    against(n->kids[i + 1], p, in(why));
  }
  return ft->ret;
}

/* Check n against want. Branching forms pass want down so the mistake is found where it is. */
static void against(Node *n, TT *want, const char *why) {
  switch (n->kind) {
  case N_IF:
    against(n->kids[0], con0(S_BOOL), "a condition is Bool; there are no implicit conversions (write 'x != 0' for a number)");
    against(n->kids[1], want, why);
    against(n->kids[2], want, why);
    return;
  case N_MATCH: {
    TT *s = infer(n->kids[0]);
    for (int i = 1; i < n->nkids; i++) type_case(n->kids[i], s, want, why);
    return;
  }
  case N_DO: {
    type_block(n, want, why);
    return;
  }
  default: {
    TT *g = infer(n);
    expect(n, want, g, why);
  }
  }
}

static void check_pat(Node *p, TT *t);

static void type_case(Node *c, TT *scrut, TT *want, const char *why) {
  check_pat(c->kids[0], scrut);
  against(c->kids[1], want, why);
}

static void type_let(Node *s) {
  TT *t;
  if (s->ival) {                       /* let x = try call(...) */
    TT *c = prune(infer(s->kids[0]));
    TT *ret = conv(cur->ret, NULL);
    const char *fname = cur->is_lambda ? "this function" : cur->name;
    if (c->k == K_CON && c->name == in("Option")) {
      t = c->a[0];
      TT *want = con(in("Option"), 1); want->a[0] = var();
      if (!unify(ret, want)) terr(s, "'try' on an Option needs a function that returns an Option, but '%s' returns %s", fname, show(ret));
    } else if (c->k == K_CON && c->name == in("Result")) {
      t = c->a[0];
      TT *want = con(in("Result"), 2); want->a[0] = var(); want->a[1] = c->a[1];
      if (!unify(ret, want)) terr(s, "'try' on %s needs a function that returns Result[_, %s], but '%s' returns %s", show(c), show(c->a[1]), fname, show(ret));
    } else if (c->k == K_ERR) t = T_ERR;
    else { terr(s, "'try' takes a call that returns a Result or an Option, and this one returns %s", show(c)); t = T_ERR; }
  } else t = infer(s->kids[0]);
  Node *v = s->kids[0];
  if (!s->ival && s->slot >= 0 && v->fn && !v->is_const && v->slot < 0 && v->fn->ntparams && (v->kind == N_VAR || v->kind == N_QNAME)) {
    poly_of(cur)[s->slot] = v->fn;
    return;
  }
  if (s->slot >= 0) unify(slots_of(cur)[s->slot], t);
}

static void type_block(Node *b, TT *want, const char *why) {
  for (int i = 0; i < b->nkids; i++) {
    Node *s = b->kids[i];
    int last = i == b->nkids - 1;
    if (s->kind == N_LET) { type_let(s); if (last) expect(s, want, con0(S_UNIT), why); continue; }
    if (last) { against(s, want, why); continue; }
    TT *t = prune(infer(s));
    if (t->k == K_CON && t->name != S_UNIT)
      terr(s, "this statement's value (%s) would be thrown away; use it, or write 'let _ = ...' to drop it on purpose", show(t));
    else unify(t, con0(S_UNIT));
  }
}

static TT *infer_block(Node *b) { TT *t = var(); type_block(b, t, NULL); return t; }

static void check_pat(Node *p, TT *t) {
  switch (p->kind) {
  case P_WILD: return;
  case P_BIND: if (p->slot >= 0) unify(slots_of(cur)[p->slot], t); return;
  case P_INT: if (!unify(t, con0(S_INT))) terr(p, "this pattern is an Int, but the value matched is %s", show(t)); return;
  case P_TEXT: if (!unify(t, con0(S_TEXT))) terr(p, "this pattern is a Text, but the value matched is %s", show(t)); return;
  case P_BOOL: if (!unify(t, con0(S_BOOL))) terr(p, "this pattern is a Bool, but the value matched is %s", show(t)); return;
  case P_CTOR: {
    if (!p->ctor) return;
    TT **ft; TT *ct = ctor_type(p->ctor, &ft);
    if (!unify(t, ct)) { terr(p, "'%s' belongs to %s, but the value matched is %s", p->name, p->ctor->owner->name, show(t)); return; }
    for (int i = 0; i < p->nkids && i < p->ctor->nfields; i++) check_pat(p->kids[i], ft[i]);
    return;
  }
  case P_LIST: {
    TT *x = var();
    if (!unify(t, list_of(x))) { terr(p, "a list pattern matches a List, but the value matched is %s", show(t)); return; }
    for (int i = 0; i < p->nkids; i++) check_pat(p->kids[i], x);
    if (p->name2 && p->slot2 >= 0) unify(slots_of(cur)[p->slot2], list_of(x));
    return;
  }
  default: return;
  }
}

static TT *lambda_type(Fn *f) {
  TT *t = mk(K_FN); t->n = f->nparams; t->a = f->nparams ? xalloc(sizeof(TT *) * f->nparams) : NULL;
  for (int i = 0; i < f->nparams; i++) t->a[i] = conv(f->ptypes[i], NULL);
  t->ret = conv(f->ret, NULL);
  return t;
}
static void type_body(Fn *f);

static TT *infer0(Node *n) {
  switch (n->kind) {
  case N_INT: return con0(S_INT);
  case N_TEXT: return con0(S_TEXT);
  case N_BOOL: return con0(S_BOOL);
  case N_UNIT: return con0(S_UNIT);
  case N_INTERP: case N_CONCAT:
    for (int i = 0; i < n->nkids; i++) {
      Node *k = n->kids[i];
      TT *t = infer(k);
      if (k->kind != N_TEXT) defer(D_HOLE, k, t, NULL);
    }
    return con0(S_TEXT);
  case N_RESULT: return conv(cur->ret, NULL);
  case N_VAR:
    if (n->fn && n->is_const) return conv(n->fn->ret, NULL);
    if (n->fn) return fn_type(n->fn);
    if (n->slot < 0) return var();
    return slot_type(cur, n->depth, n->slot);
  case N_QNAME:
    if (n->fn) return fn_type(n->fn);
    return T_ERR;
  case N_LIST: {
    TT *x = var();
    for (int i = 0; i < n->nkids; i++) {
      TT *g = infer(n->kids[i]);
      if (!unify(x, g)) terr(n->kids[i], "this item is %s, but the list's items are %s; a list holds one type", show(g), show(x));
    }
    return list_of(x);
  }
  case N_CTOR: {
    if (!n->ctor) { for (int i = 0; i < n->nkids; i++) infer(n->kids[i]); return T_ERR; }
    TT **ft; TT *t = ctor_type(n->ctor, &ft);
    for (int i = 0; i < n->nkids && i < n->ctor->nfields; i++) {
      char why[300]; snprintf(why, sizeof why, "'%s' holds %s here", n->ctor->name, show(ft[i]));
      against(n->kids[i], ft[i], why);
    }
    return t;
  }
  case N_RECORD: {
    if (!n->ctor) return T_ERR;
    TT **ft; TT *t = ctor_type(n->ctor, &ft);
    for (int k = 0; k < n->nkids; k++) {
      Node *fi = n->kids[k];
      char why[300]; snprintf(why, sizeof why, "%s.%s is %s", n->ctor->name, n->ctor->fnames[k], show(ft[k]));
      against(fi->kids[0], ft[k], why);
    }
    return t;
  }
  case N_FIELD: {
    TT *r = infer(n->kids[0]), *res = var();
    defer(D_FIELD, n, r, res);
    return res;
  }
  case N_UPDATE: {
    TT *r = infer(n->kids[0]);
    for (int i = 1; i < n->nkids; i++) n->kids[i]->cache = infer(n->kids[i]->kids[0]);
    defer(D_UPDATE, n, r, NULL);
    return r;
  }
  case N_CALL: return infer_call(n);
  case N_BIN: {
    int op = (int)n->ival;
    Node *a = n->kids[0], *b = n->kids[1];
    switch (op) {
    case OP_ADD: case OP_SUB: case OP_MUL: {
      const char *o = op == OP_ADD ? "'+'" : op == OP_SUB ? "'-'" : "'*'";
      char why[100]; snprintf(why, sizeof why, "%s takes Int on both sides%s", o, op == OP_ADD ? "; join text with '++' or a \"{hole}\"" : "");
      against(a, con0(S_INT), in(why)); against(b, con0(S_INT), in(why));
      return con0(S_INT);
    }
    case OP_LT: case OP_LE: case OP_GT: case OP_GE:
      against(a, con0(S_INT), "'<' and friends compare Int; compare text with text.compare(a, b)");
      against(b, con0(S_INT), "'<' and friends compare Int; compare text with text.compare(a, b)");
      return con0(S_BOOL);
    case OP_AND: case OP_OR: {
      const char *why = op == OP_AND ? "'and' needs Bool on both sides" : "'or' needs Bool on both sides";
      against(a, con0(S_BOOL), why); against(b, con0(S_BOOL), why);
      return con0(S_BOOL);
    }
    case OP_EQ: case OP_NE: {
      TT *ta = infer(a), *tb = infer(b);
      if (!unify(ta, tb))
        terr(n, "'%s' compares two values of one type, but these are %s and %s, so it would always be %s",
             op == OP_EQ ? "==" : "!=", show(ta), show(tb), op == OP_EQ ? "false" : "true");
      return con0(S_BOOL);
    }
    case OP_CAT: {
      TT *ta = infer(a), *tb = infer(b);
      if (!unify(ta, tb)) { terr(n, "'++' joins two Texts or two Lists of one type, not %s and %s", show(ta), show(tb)); return T_ERR; }
      defer(D_CAT, n, ta, NULL);
      return ta;
    }
    }
    return T_ERR;
  }
  case N_NOT: against(n->kids[0], con0(S_BOOL), "'not' takes a Bool"); return con0(S_BOOL);
  case N_NEG: against(n->kids[0], con0(S_INT), "'-' takes an Int"); return con0(S_INT);
  case N_IS: {
    TT *t = infer(n->kids[0]);
    if (n->ctor) {
      TT *ct = ctor_type(n->ctor, NULL);
      if (!unify(t, ct)) terr(n, "'%s' belongs to %s, but this is %s", n->name, n->ctor->owner->name, show(t));
    }
    return con0(S_BOOL);
  }
  case N_IF: case N_MATCH: case N_DO: { TT *t = var(); against(n, t, NULL); return t; }
  case N_FOR: {
    TT *x = var();
    TT *src = infer(n->kids[0]);
    if (!unify(src, list_of(x))) terr(n->kids[0], "'for' walks a List or a range, not %s", show(src));
    if (n->slot >= 0) unify(slots_of(cur)[n->slot], x);
    if (n->name2) {
      TT *acc = infer(n->kids[1]);
      if (n->slot2 >= 0) unify(slots_of(cur)[n->slot2], acc);
      char why[300]; snprintf(why, sizeof why, "the fold's value '%s' is %s", n->name2, show(acc));
      type_block(n->kids[2], acc, in(why));
      return acc;
    }
    type_block(n->kids[2], con0(S_UNIT), "a 'for' without 'fold' runs for effects, so its body ends in Unit; add 'fold acc = ...' to build a value");
    return con0(S_UNIT);
  }
  case N_RANGE:
    against(n->kids[0], con0(S_INT), "a range's ends are Int");
    against(n->kids[1], con0(S_INT), "a range's ends are Int");
    return list_of(con0(S_INT));
  case N_LAMBDA: {
    Fn *f = n->fn;
    type_body(f);
    return lambda_type(f);
  }
  default: return var();
  }
}
static TT *infer(Node *n) { return infer0(n); }

/* the body of a function or lambda, its parameters bound to their written types */
static void type_body(Fn *f) {
  Fn *save = cur;
  cur = f;
  TT **sl = slots_of(f);
  for (int i = 0; i < f->nparams; i++) unify(sl[i], conv(f->ptypes[i], NULL));
  if (f->result_slot >= 0) unify(sl[f->result_slot], conv(f->ret, NULL));
  if (f->body) {
    char why[300];
    TT *ret = conv(f->ret, NULL);
    if (f->is_lambda) snprintf(why, sizeof why, "this function promises %s", show(ret));
    else if (f->is_test || f->is_law) snprintf(why, sizeof why, "a %s is a Bool expression", f->is_law ? "law" : "test");
    else snprintf(why, sizeof why, "'%s' promises %s", f->name, show(ret));
    if (f->is_test || f->is_law) ret = con0(S_BOOL);
    against(f->body, ret, in(why));
  }
  cur = save;
}

static void type_fn(Fn *f) {
  cur_module = f->module; set_cur_file(f->src_file);
  cur = f; ndq = 0;
  TT **sl = slots_of(f);
  for (int i = 0; i < f->nparams; i++) unify(sl[i], conv(f->ptypes[i], NULL));
  for (int i = 0; i < f->nreq; i++) against(f->requires[i], con0(S_BOOL), "a 'requires' is a Bool");
  for (int i = 0; i < f->nens; i++) against(f->ensures[i], con0(S_BOOL), "an 'ensures' is a Bool");
  if (f->decreases) against(f->decreases, con0(S_INT), "a 'decreases' is an Int");
  for (int i = 0; i < f->nex; i++) against(f->examples[i], con0(S_BOOL), "an example is a Bool, usually 'call(...) == expected'");
  type_body(f);
  settle_all();
  cur = NULL;
}

void type_program(void) {
  S_INT = in("Int"); S_BOOL = in("Bool"); S_TEXT = in("Text"); S_UNIT = in("Unit"); S_LIST = in("List");
  T_ERR = mk(K_ERR);
  ntabs = 0;
  for (int i = 0; i < prog.nconsts; i++) {
    Fn *c = prog.consts[i];
    cur_module = c->module; set_cur_file(c->src_file);
    cur = c; ndq = 0;
    char why[300]; snprintf(why, sizeof why, "'%s' is declared %s", c->name, show(conv(c->ret, NULL)));
    if (c->body) against(c->body, conv(c->ret, NULL), in(why));
    settle_all();
  }
  for (int i = 0; i < prog.nlaws; i++) type_fn(prog.laws[i]);
  for (int i = 0; i < prog.nfns; i++) if (!prog.fns[i]->is_extern) type_fn(prog.fns[i]);
  for (int i = 0; i < prog.ntests; i++) type_fn(prog.tests[i]);
  (void)nerr_here; (void)infer_block; (void)known;
  cur_module = NULL; set_cur_file(prog.file);
}

/* Rule S19: a measure that check worked out is typed like one written out. */
void type_measure(Fn *f) {
  cur_module = f->module; set_cur_file(f->src_file);
  cur = f; ndq = 0;
  TT **sl = slots_of(f);
  for (int i = 0; i < f->nparams; i++) unify(sl[i], conv(f->ptypes[i], NULL));
  against(f->decreases, con0(S_INT), "a 'decreases' is an Int");
  settle_all();
  cur = NULL;
}
