/* Rule S17: last uses. Before a program runs, each name read in a function body is marked
   when it is that name's last use on every path that reaches it. The evaluator moves the
   value out of its slot there instead of sharing it, so a value only one name held has one
   reference, and dict.put, '++' on text and 'with' can change it in place. Nothing a program
   can see depends on this: a value with one reference is one nothing else can look at.

   The analysis is backward liveness over the tree, in exactly the order the evaluator works
   (eval_parts puts the part with an effect last). A name is never moved when something may
   read its slot later than the analysis can see:
   - a closure made in this function reads it (closures keep the frame, not the values);
   - it is a parameter of a function with an ensures, which reads the parameters afterwards;
   - it is read in a loop body but bound outside the loop (the next step reads it again).
   Tests, laws, examples, constants and contract clauses are left alone: their names are
   always shared. */
#include "ref.h"
#include <stdlib.h>
#include <string.h>

typedef struct { int ns; char *cap; int fixed; } Ctx;   /* fixed: slots below it never move */

/* slots of this function read by closures made inside it, at any depth */
static void captures(Node *n, int level, char *cap, int ns) {
  if (!n) return;
  if (n->kind == N_LAMBDA) { if (n->fn) captures(n->fn->body, level + 1, cap, ns); return; }
  if (n->kind == N_VAR && n->slot >= 0 && !n->is_const && level > 0 && n->depth == level && n->slot < ns) cap[n->slot] = 1;
  for (int i = 0; i < n->nkids; i++) captures(n->kids[i], level, cap, ns);
}

/* every name read at depth 0 under n, outside closures: no moves, just liveness */
static void reads(Ctx *c, Node *n, char *live) {
  if (!n || n->kind == N_LAMBDA) return;
  if (n->kind == N_VAR && n->slot >= 0 && !n->is_const && n->depth == 0) { n->move = 0; if (n->slot < c->ns) live[n->slot] = 1; }
  for (int i = 0; i < n->nkids; i++) reads(c, n->kids[i], live);
}

static void pat_binds(Node *p, char *live, int ns) {   /* a pattern's names are dead before it */
  if (!p) return;
  if (p->kind == P_BIND && p->slot >= 0 && p->slot < ns) live[p->slot] = 0;
  if (p->kind == P_LIST && p->name2 && p->slot2 >= 0 && p->slot2 < ns) live[p->slot2] = 0;
  for (int i = 0; i < p->nkids; i++) pat_binds(p->kids[i], live, ns);
}

static void walk(Ctx *c, Node *n, char *live, const char *allow);

/* the parts of one expression, in eval_parts order, walked backward */
static Node *part(Node **kids, int i, int field) { return field ? kids[i]->kids[0] : kids[i]; }
static void walk_parts(Ctx *c, Node **kids, int n, int field, char *live, const char *allow) {
  int eff = -1;
  for (int i = 0; i < n; i++) if (kids[i] && part(kids, i, field)->effectful) { eff = i; break; }
  if (eff >= 0) walk(c, part(kids, eff, field), live, allow);
  for (int i = n - 1; i >= 0; i--) if (i != eff && kids[i]) walk(c, part(kids, i, field), live, allow);
}

static char *copy_set(Ctx *c, const char *s) { char *r = malloc(c->ns + 1); memcpy(r, s, c->ns + 1); return r; }
static void union_into(Ctx *c, char *dst, const char *s) { for (int i = 0; i <= c->ns; i++) dst[i] |= s[i]; }

/* the slots a loop body binds: its lets, its patterns, its inner loops' names */
static void binds(Node *n, char *d, int ns) {
  if (!n || n->kind == N_LAMBDA) return;
  if (n->kind == N_LET && n->slot >= 0 && n->slot < ns) d[n->slot] = 1;
  if (n->kind == P_BIND && n->slot >= 0 && n->slot < ns) d[n->slot] = 1;
  if (n->kind == P_LIST && n->name2 && n->slot2 >= 0 && n->slot2 < ns) d[n->slot2] = 1;
  if (n->kind == N_FOR) { if (n->slot >= 0 && n->slot < ns) d[n->slot] = 1; if (n->name2 && n->slot2 >= 0 && n->slot2 < ns) d[n->slot2] = 1; }
  for (int i = 0; i < n->nkids; i++) binds(n->kids[i], d, ns);
}

/* live: the slots read after n, on entry; the slots read from n on, on return */
static void walk(Ctx *c, Node *n, char *live, const char *allow) {
  if (!n) return;
  switch (n->kind) {
  case N_INT: case N_TEXT: case N_BOOL: case N_UNIT: case N_QNAME: case N_RESULT: case N_LAMBDA: return;
  case N_VAR: {
    n->move = 0;
    if (n->slot < 0 || n->is_const || n->depth != 0 || n->slot >= c->ns) return;
    int s = n->slot;
    if (!live[s] && !c->cap[s] && s >= c->fixed && (!allow || allow[s])) n->move = 1;
    live[s] = 1;
    return;
  }
  case N_INTERP: case N_LIST: case N_RANGE: walk_parts(c, n->kids, n->nkids, 0, live, allow); return;
  case N_CTOR: walk_parts(c, n->kids, n->nkids, 0, live, allow); return;
  case N_RECORD: walk_parts(c, n->kids, n->nkids, 1, live, allow); return;
  case N_FIELD: case N_NOT: case N_NEG: case N_IS: walk(c, n->kids[0], live, allow); return;
  case N_UPDATE: {
    int eff0 = n->kids[0]->effectful;
    if (eff0) { walk(c, n->kids[0], live, allow); walk_parts(c, n->kids + 1, n->nkids - 1, 1, live, allow); }
    else { walk_parts(c, n->kids + 1, n->nkids - 1, 1, live, allow); walk(c, n->kids[0], live, allow); }
    return;
  }
  case N_CALL: {
    Node *callee = n->kids[0];
    int nargs = n->nkids - 1;
    if (callee->kind == N_QNAME || n->fn) { walk_parts(c, n->kids + 1, nargs, 0, live, allow); return; }
    if (callee->effectful) { walk(c, callee, live, allow); walk_parts(c, n->kids + 1, nargs, 0, live, allow); }
    else { walk_parts(c, n->kids + 1, nargs, 0, live, allow); walk(c, callee, live, allow); }
    return;
  }
  case N_BIN: {
    if (n->ival == OP_AND || n->ival == OP_OR) {   /* the right side may not run */
      char *r = copy_set(c, live);
      walk(c, n->kids[1], r, allow);
      union_into(c, live, r); free(r);
      walk(c, n->kids[0], live, allow);
      return;
    }
    walk_parts(c, n->kids, 2, 0, live, allow);
    return;
  }
  case N_IF: {
    char *a = copy_set(c, live);
    walk(c, n->kids[1], a, allow);
    walk(c, n->kids[2], live, allow);
    union_into(c, live, a); free(a);
    walk(c, n->kids[0], live, allow);
    return;
  }
  case N_MATCH: {
    char *all = calloc(c->ns + 1, 1);
    for (int i = 1; i < n->nkids; i++) {
      Node *arm = n->kids[i];
      char *a = copy_set(c, live);
      walk(c, arm->kids[1], a, allow);
      pat_binds(arm->kids[0], a, c->ns);
      union_into(c, all, a); free(a);
    }
    memcpy(live, all, c->ns + 1); free(all);
    walk(c, n->kids[0], live, allow);
    return;
  }
  case N_DO:
    for (int i = n->nkids - 1; i >= 0; i--) {
      Node *s = n->kids[i];
      if (s->kind == N_LET) {
        if (s->slot >= 0 && s->slot < c->ns) live[s->slot] = 0;
        walk(c, s->kids[0], live, allow);
      } else walk(c, s, live, allow);
    }
    return;
  case N_FOR: {
    /* the body runs again after itself: the slots it binds are dead at its end, and every
       other slot it reads is live there, so only the loop's own names can move inside it */
    Node *body = n->kids[2];
    char *own = calloc(c->ns + 1, 1);
    binds(body, own, c->ns);
    if (n->slot >= 0 && n->slot < c->ns) own[n->slot] = 1;
    if (n->name2 && n->slot2 >= 0 && n->slot2 < c->ns) own[n->slot2] = 1;
    if (allow) for (int i = 0; i <= c->ns; i++) own[i] &= allow[i];
    char *end = copy_set(c, live);
    char *outer = calloc(c->ns + 1, 1);
    reads(c, body, outer);   /* fills in liveness only; the walk below sets the marks */
    for (int i = 0; i < c->ns; i++) if (outer[i] && !own[i]) end[i] = 1;
    for (int i = 0; i < c->ns; i++) if (own[i]) end[i] = 0;
    walk(c, body, end, own);
    if (n->slot >= 0 && n->slot < c->ns) end[n->slot] = 0;
    if (n->name2 && n->slot2 >= 0 && n->slot2 < c->ns) end[n->slot2] = 0;
    union_into(c, live, end);
    free(end); free(outer); free(own);
    Node *src = n->kids[0], *init = n->kids[1];
    if (init && src->effectful) { walk(c, src, live, allow); walk(c, init, live, allow); }
    else { if (init) walk(c, init, live, allow); walk(c, src, live, allow); }
    return;
  }
  default: {   /* anything else: its names are read, never moved */
    reads(c, n, live);
    return;
  }
  }
}

static void own_fn(Fn *f) {
  if (!f || !f->body || f->is_extern || f->is_test || f->is_law || f->is_const) return;
  Ctx c;
  c.ns = f->nslots + 1;
  c.cap = calloc(c.ns + 1, 1);
  c.fixed = f->nens ? f->nparams : 0;
  captures(f->body, 0, c.cap, c.ns);
  char *live = calloc(c.ns + 1, 1);
  walk(&c, f->body, live, NULL);
  free(live); free(c.cap);
}

void own_program(void) {
  for (int i = 0; i < prog.nfns; i++) own_fn(prog.fns[i]);
  for (int i = 0; i < prog.nlambdas; i++) own_fn(prog.lambdas[i]);
}
