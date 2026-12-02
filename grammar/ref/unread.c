/* Rule 17 (round 4): a Result whose error nobody reads is an Option.
   Round 3's attempts wrote the same parser with Err("bad request line") in one
   and Err("malformed request line") in another, though every caller matched
   Err(_). The text was dead data, and it split the hash.

   The analysis follows Result values through "cells": a function's result, a
   parameter, or a local bound with let. A use of a value reads its error unless it is
   - the subject of a match whose Err cases are all Err(_), with no catch-all name,
   - the left side of 'is', or one side of '== Ok(...)' / '!= Ok(...)',
   - 'let x = try f(...)', the function's own result, an argument, or a let binding:
     these pass the value on to another cell, which is read only if that cell is.
   Anything else (a field of a record, an element of a list, a value inside a lambda,
   the function passed as a value, '== Err(...)' in an example) reads it. "Unread" is
   then the least fixed point over these edges. Only a function's result is reported:
   a parameter becomes an Option when the function that produces it does. */
#include "ref.h"
#include <stdlib.h>
#include <string.h>

typedef struct { Fn *f; int slot; int read; } Cell;   /* slot -1: the result */
static Cell *cells; static int ncells, capcells;
typedef struct { int from, to; } Edge;               /* from is read if to is */
static Edge *edges; static int nedges, capedges;

enum { C_READ, C_DROP, C_PASS };
typedef struct { int kind; int target; } Ctx;
static const Ctx READ = {C_READ, -1}, DROP = {C_DROP, -1};

static int cell(Fn *f, int slot) {
  if (!f) return -1;
  for (int i = 0; i < ncells; i++) if (cells[i].f == f && cells[i].slot == slot) return i;
  if (ncells == capcells) { capcells = capcells ? capcells * 2 : 64; cells = realloc(cells, sizeof(Cell) * capcells); }
  cells[ncells] = (Cell){f, slot, 0};
  return ncells++;
}
static Ctx pass_to(int target) { Ctx c = {C_PASS, target}; return target < 0 ? READ : c; }

/* the value of cell `from` is used in context c */
static void use(int from, Ctx c) {
  if (from < 0 || c.kind == C_DROP) return;
  if (c.kind == C_READ || c.target < 0) { cells[from].read = 1; return; }
  if (nedges == capedges) { capedges = capedges ? capedges * 2 : 64; edges = realloc(edges, sizeof(Edge) * capedges); }
  edges[nedges++] = (Edge){from, c.target};
}

static int match_reads_err(Node *m) {
  for (int i = 1; i < m->nkids; i++) {
    Node *p = m->kids[i]->kids[0];
    if (p->kind == P_BIND) return 1;
    if (p->kind == P_CTOR && p->ctor == ctor_err)
      for (int k = 0; k < p->nkids; k++) if (p->kids[k]->kind != P_WILD) return 1;
  }
  return 0;
}

static void walk(Node *n, Fn *owner, Ctx ctx);

static void walk(Node *n, Fn *owner, Ctx ctx) {
  if (!n) return;
  switch (n->kind) {
  case N_CALL:
    if (n->fn && !n->fn->is_lambda) {
      use(cell(n->fn, -1), ctx);
      for (int i = 1; i < n->nkids; i++)
        walk(n->kids[i], owner, i - 1 < n->fn->nparams ? pass_to(cell(n->fn, i - 1)) : READ);
    } else {
      for (int i = 0; i < n->nkids; i++) walk(n->kids[i], owner, READ);
    }
    return;
  case N_VAR:
    if (n->slot >= 0) { if (n->depth == 0) use(cell(owner, n->slot), ctx); }
    else if (n->fn && !n->is_const) cells[cell(n->fn, -1)].read = 1;   /* passed as a value */
    return;
  case N_RESULT:
    use(cell(owner, -1), ctx);   /* an ensures that looks at the error */
    return;
  case N_IS: walk(n->kids[0], owner, DROP); return;
  case N_BIN:
    if ((n->ival == OP_EQ || n->ival == OP_NE) && n->nkids == 2)
      for (int k = 0; k < 2; k++) {
        Node *o = n->kids[1 - k];
        if (o->kind == N_CTOR && o->ctor == ctor_ok) { walk(n->kids[k], owner, DROP); walk(o, owner, READ); return; }
      }
    for (int i = 0; i < n->nkids; i++) walk(n->kids[i], owner, READ);
    return;
  case N_IF:
    walk(n->kids[0], owner, READ);
    walk(n->kids[1], owner, ctx);
    walk(n->kids[2], owner, ctx);
    return;
  case N_MATCH:
    walk(n->kids[0], owner, match_reads_err(n) ? READ : DROP);
    for (int i = 1; i < n->nkids; i++) walk(n->kids[i]->kids[1], owner, ctx);
    return;
  case N_DO:
    for (int i = 0; i < n->nkids; i++) {
      Node *s = n->kids[i];
      int last = i == n->nkids - 1;
      if (s->kind == N_LET) {
        if (s->ival) walk(s->kids[0], owner, pass_to(cell(owner, -1)));   /* try: an Err leaves as our result */
        else walk(s->kids[0], owner, s->slot >= 0 ? pass_to(cell(owner, s->slot)) : DROP);
      } else walk(s, owner, last ? ctx : READ);
    }
    return;
  case N_LAMBDA:
    if (n->fn && n->fn->body) walk(n->fn->body, NULL, READ);
    return;
  default:
    for (int i = 0; i < n->nkids; i++) walk(n->kids[i], owner, READ);
  }
}

static int returns_result(Fn *f) { return f && f->ret && f->ret->kind == TY_NAMED && f->ret->name == in("Result"); }

void check_unread_errors(void) {
  if (!find_fn(in("main"))) return;   /* a library's callers live elsewhere */
  ncells = 0; nedges = 0;
  for (int i = 0; i < prog.nfns; i++) {
    Fn *f = prog.fns[i];
    if (f->is_extern) continue;
    walk(f->body, f, pass_to(cell(f, -1)));
    for (int k = 0; k < f->nreq; k++) walk(f->requires[k], f, READ);
    for (int k = 0; k < f->nens; k++) walk(f->ensures[k], f, READ);
    if (f->decreases) walk(f->decreases, f, READ);
    for (int k = 0; k < f->nex; k++) walk(f->examples[k], NULL, READ);
  }
  for (int i = 0; i < prog.ntests; i++) walk(prog.tests[i]->body, NULL, READ);
  for (int i = 0; i < prog.nconsts; i++) walk(prog.consts[i]->body, NULL, READ);
  for (int changed = 1; changed;) {
    changed = 0;
    for (int e = 0; e < nedges; e++)
      if (cells[edges[e].to].read && !cells[edges[e].from].read) { cells[edges[e].from].read = 1; changed = 1; }
  }
  for (int i = 0; i < prog.nfns; i++) {
    Fn *f = prog.fns[i];
    if (f->is_extern || !returns_result(f)) continue;
    if (!cells[cell(f, -1)].read)
      error_at(f->line, 1,
               "nothing reads the error that '%s' returns: every use matches Err(_), tests it with 'is', or passes it on "
               "where it is never read. Return Option and use None for failure ('try' works on Option too)",
               f->name);
  }
}
