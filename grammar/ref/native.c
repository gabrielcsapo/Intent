/* The native build: every function body compiled to LLVM IR, built with clang, and loaded
   before the program runs (rule S18). Only a build made with -DINTENT_NATIVE does this.

   A compiled body takes the same steps as the evaluator, in the same order: the same parts
   first (rule S1), the same levels counted (rule S6), the same values counted, shared, moved
   and freed (rule S17), the same checks with the same messages. Arithmetic, comparisons,
   branches, matches on numbers, blocks and loops are compiled inline; everything else calls
   the helper in eval.c that does that step (irt_*). A node the compiler doesn't handle is
   handed to the evaluator whole, so every program runs, and the two can't drift apart: the
   determinism harness runs each program both ways and compares every byte. */
#include "ref.h"
#include <stdlib.h>
#include <string.h>
#include <stddef.h>

#ifndef INTENT_NATIVE
void native_load(void) {}
#else
#include <dlfcn.h>
#include <errno.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/wait.h>

#define MAXD 4000000
_Static_assert(MAXD == MAX_DEPTH, "keep in step with MAX_DEPTH");
_Static_assert(sizeof(Value) == 16 && offsetof(Value, i) == 8, "Value is { i32, i64 }");
_Static_assert(V_UNIT == 0 && V_BOOL == 1 && V_INT == 2 && V_TEXT == 3 && V_LIST == 4 && V_RANGE == 5 && V_HANDLE == 9, "tags");
_Static_assert(sizeof(Hdr) == 16 && offsetof(Hdr, rc) == 0, "Hdr");

typedef struct { char t[40], p[40]; } V;   /* a value in the IR: its tag (i32) and payload (i64) */

static FILE *B, *A;          /* the body being written; its allocas, which go in the entry block */
static int ntmp, nlbl;
static Node **nt; static int nnt, cap_nt;   /* every node the IR refers to, by index into @NT */
static int *nt_hash; static int cap_hash;
static int n_inline, n_fallback;
static int out_t, parts_t, parts_max;
static Fn *cur_f;                 /* the function whose body is being written */
static Fn **fs; static int nf;    /* every compiled body, by number */
static int preg[32], preg_t[32];  /* a parameter of Int or Bool type: its tag, and the alloca that holds it */
static int *lreg, *lreg_t;        /* by slot: a let whose value is always an Int or Bool (its tag), and its alloca */
int irt_type_tag(Type *t, Fn *f);
/* eval.c's tc, the pending last-step call */
typedef struct { Fn *fn; Frame *env; Value args[32]; int n; } TailCall;   /* only for its offsets */   /* one result slot and one parts buffer per body: each is read back at once, so calls can share them (rule S6: less stack per level) */

static int node_index(Node *n) {
  if (nnt * 2 >= cap_hash) {
    int nc = cap_hash ? cap_hash * 2 : 1024;
    int *nh = malloc(sizeof(int) * nc); for (int i = 0; i < nc; i++) nh[i] = -1;
    for (int i = 0; i < nnt; i++) { size_t h = ((uintptr_t)nt[i] >> 4) & (nc - 1); while (nh[h] >= 0) h = (h + 1) & (nc - 1); nh[h] = i; }
    free(nt_hash); nt_hash = nh; cap_hash = nc;
  }
  size_t h = ((uintptr_t)n >> 4) & (cap_hash - 1);
  while (nt_hash[h] >= 0) { if (nt[nt_hash[h]] == n) return nt_hash[h]; h = (h + 1) & (cap_hash - 1); }
  if (nnt == cap_nt) { cap_nt = cap_nt ? cap_nt * 2 : 1024; nt = realloc(nt, sizeof(Node *) * cap_nt); }
  nt[nnt] = n; nt_hash[h] = nnt;
  return nnt++;
}
static int tmp(void) { return ++ntmp; }
static int lbl(void) { return ++nlbl; }
static void label(int l) { fprintf(B, "L%d:\n", l); }
static void br(int l) { fprintf(B, "  br label %%L%d\n", l); }
static int nd(Node *n) {   /* the node's address, loaded from the table */
  int t = tmp(); fprintf(B, "  %%t%d = load ptr, ptr getelementptr inbounds (ptr, ptr @NT, i64 %d)\n", t, node_index(n)); return t;
}
static int alloca_v(int n) { int t = tmp(); fprintf(A, "  %%t%d = alloca %%V, i32 %d, align 8\n", t, n > 0 ? n : 1); return t; }
static V vc(int tag, long long p) { V v; snprintf(v.t, sizeof v.t, "%d", tag); snprintf(v.p, sizeof v.p, "%lld", p); return v; }
static V vload(int ptr) {
  V v; int a = tmp(), b = tmp(), g = tmp();
  fprintf(B, "  %%t%d = load i32, ptr %%t%d, align 8\n  %%t%d = getelementptr inbounds i8, ptr %%t%d, i64 8\n  %%t%d = load i64, ptr %%t%d, align 8\n", a, ptr, g, ptr, b, g);
  snprintf(v.t, sizeof v.t, "%%t%d", a); snprintf(v.p, sizeof v.p, "%%t%d", b); return v;
}
static void vstore(int ptr, V v) {
  int g = tmp();
  fprintf(B, "  store i32 %s, ptr %%t%d, align 8\n  %%t%d = getelementptr inbounds i8, ptr %%t%d, i64 8\n  store i64 %s, ptr %%t%d, align 8\n", v.t, ptr, g, ptr, v.p, g);
}
static int vat(int base, int i) { int t = tmp(); fprintf(B, "  %%t%d = getelementptr inbounds %%V, ptr %%t%d, i64 %d\n", t, base, i); return t; }
static void dup_v(V v) { fprintf(B, "  call void @vdup(i32 %s, i64 %s)\n", v.t, v.p); }
static void drop_v(V v) { fprintf(B, "  call void @vdrop(i32 %s, i64 %s)\n", v.t, v.p); }
static int frame_up(int depth) {   /* %fr walked up 'depth' parents; returns a ptr temp */
  int cur = tmp(); fprintf(B, "  %%t%d = getelementptr inbounds i8, ptr %%fr, i64 0\n", cur);
  for (int i = 0; i < depth; i++) { int t = tmp(); fprintf(B, "  %%t%d = load ptr, ptr %%t%d, align 8\n", t, cur); cur = t; }
  return cur;
}
static int slot_ptr(int frame, int slot) {
  int t = tmp(); fprintf(B, "  %%t%d = getelementptr inbounds i8, ptr %%t%d, i64 %zu\n", t, frame, offsetof(Frame, slots) + sizeof(Value) * (size_t)slot); return t;
}
static void slot_set(int slot, V v) {   /* eval.c's slot_set on this call's frame */
  int p = slot_ptr(frame_up(0), slot);
  V old = vload(p); vstore(p, v); drop_v(old);
}
/* if (cond) { call fail(...); unreachable } */
static void fail_if(const char *cond, const char *call) {
  int f = lbl(), k = lbl();
  fprintf(B, "  br i1 %s, label %%L%d, label %%L%d\n", cond, f, k);
  label(f); fprintf(B, "  %s\n  unreachable\n", call);
  label(k);
}
static void want(V v, int tag, Node *at) {   /* want_int / want_bool */
  int c = tmp(); fprintf(B, "  %%t%d = icmp ne i32 %s, %d\n", c, v.t, tag);
  int a = nd(at);
  char cond[32], call[200]; snprintf(cond, sizeof cond, "%%t%d", c);
  snprintf(call, sizeof call, "call void @%s(ptr %%t%d, i32 %s, i64 %s)", tag == V_INT ? "irt_int_fail" : "irt_bool_fail", a, v.t, v.p);
  fail_if(cond, call);
}
static int truthy(V v) {   /* (int)v.i != 0, as an i1 */
  int a = tmp(), b = tmp();
  fprintf(B, "  %%t%d = trunc i64 %s to i32\n  %%t%d = icmp ne i32 %%t%d, 0\n", a, v.p, b, a);
  return b;
}
static V vbool(int i1) { V v; int z = tmp(); fprintf(B, "  %%t%d = zext i1 %%t%d to i64\n", z, i1); snprintf(v.t, sizeof v.t, "1"); snprintf(v.p, sizeof v.p, "%%t%d", z); return v; }
static V vint(const char *p) { V v; snprintf(v.t, sizeof v.t, "2"); snprintf(v.p, sizeof v.p, "%s", p); return v; }

static V emit_in(Node *n, const char *tail);
static V emit_block(Node *n, const char *tail);

static int is_short_cat(Node *n) {   /* eval_node's '[x] ++ rest' case */
  return n->kind == N_BIN && n->ival == OP_CAT && n->kids[0]->kind == N_LIST && n->kids[0]->nkids >= 1 && n->kids[0]->nkids <= 4 && !n->kids[0]->effectful;
}
static int compiled(Node *n) {   /* nodes with a case below; others go to the evaluator whole */
  switch (n->kind) {
  case N_BOOL: case N_UNIT: case N_NOT: case N_NEG: case N_IF: case N_MATCH: case N_DO:
  case N_FIELD: case N_LIST: case N_INTERP: case N_RANGE: case N_IS: return 1;
  case N_BIN: case N_UPDATE: return 1;
  case N_FOR: return n->kids[2]->kind == N_DO;
  case N_CALL: return n->nkids - 1 <= 32;
  case N_CTOR: case N_RECORD: return n->ctor && n->ctor->nfields > 0;
  default: return 0;
  }
}

static V emit_var(Node *n) {   /* read_var */
  int rt = 0, ra = 0;
  if (n->depth == 0 && cur_f && n->slot < cur_f->nparams && n->slot < 32 && preg[n->slot]) { rt = preg[n->slot]; ra = preg_t[n->slot]; }
  else if (n->depth == 0 && lreg && n->slot <= cur_f->nslots && lreg[n->slot]) { rt = lreg[n->slot]; ra = lreg_t[n->slot]; }
  if (rt) {
    /* An Int or Bool parameter (call_fn checked its type), or a let that is always one: each
       slot belongs to one name, nothing but a move changes it (contract clauses never move),
       and the value holds no reference, so it is read from a register; a move still clears
       the slot, for whatever reads the frame later. */
    V v; int t = tmp(); fprintf(B, "  %%t%d = load i64, ptr %%t%d, align 8\n", t, ra);
    snprintf(v.t, sizeof v.t, "%d", rt); snprintf(v.p, sizeof v.p, "%%t%d", t);
    if (n->move) vstore(slot_ptr(frame_up(0), n->slot), vc(V_UNIT, 0));
    return v;
  }
  int p = slot_ptr(frame_up(n->depth), n->slot);
  V v = vload(p);
  if (n->move) vstore(p, vc(V_UNIT, 0)); else dup_v(v);
  return v;
}
static int out_slot(void) { return out_t; }
static int fb_kind[64];
static V emit_fallback(Node *n, const char *tail) {   /* eval_in on the whole node */
  int o = out_slot(), a = nd(n);
  fprintf(B, "  call void @irt_eval(ptr %%t%d, ptr %%t%d, ptr %%fr, i32 %s)\n", o, a, tail);
  n_fallback++; fb_kind[n->kind & 63]++;
  return vload(o);
}
/* eval_parts: the pure parts in written order, then the one with an effect */
static void emit_parts(Node **kids, int n, V *out, int field) {
  int eff = -1;
  for (int i = 0; i < n; i++) {
    Node *k = field ? kids[i]->kids[0] : kids[i];
    if (k->effectful && eff < 0) { eff = i; continue; }
    out[i] = emit_in(k, "0");
  }
  if (eff >= 0) out[eff] = emit_in(field ? kids[eff]->kids[0] : kids[eff], "0");
}
static int parts_array(Node **kids, int n, int field) {   /* the parts, stored in the body's parts buffer */
  V vs[n > 0 ? n : 1];
  emit_parts(kids, n, vs, field);
  int arr = parts_t; if (n > parts_max) parts_max = n;
  for (int i = 0; i < n; i++) vstore(vat(arr, i), vs[i]);
  return arr;
}
static V res_load(int r) { return vload(r); }

static V emit_bin(Node *n) {
  int op = (int)n->ival;
  if (op == OP_AND || op == OP_OR) {
    int r = alloca_v(1);
    V a = emit_in(n->kids[0], "0"); want(a, V_BOOL, n->kids[0]);
    int c = truthy(a), short_l = lbl(), long_l = lbl(), join = lbl();
    if (op == OP_AND) fprintf(B, "  br i1 %%t%d, label %%L%d, label %%L%d\n", c, long_l, short_l);
    else fprintf(B, "  br i1 %%t%d, label %%L%d, label %%L%d\n", c, short_l, long_l);
    label(short_l); { int p = vat(r, 0); vstore(p, vc(V_BOOL, op == OP_OR)); } br(join);
    label(long_l);
    V b = emit_in(n->kids[1], "0"); want(b, V_BOOL, n->kids[1]);
    { int t = truthy(b); V bv = vbool(t); vstore(vat(r, 0), bv); } br(join);
    label(join);
    return res_load(r);
  }
  if (is_short_cat(n)) {   /* the items in order, then the rest (they have no effect) */
    Node *ln = n->kids[0];
    V it[4]; for (int i = 0; i < ln->nkids; i++) it[i] = emit_in(ln->kids[i], "0");
    V b = emit_in(n->kids[1], "0");
    int arr = parts_t; if (ln->nkids > parts_max) parts_max = ln->nkids;
    for (int i = 0; i < ln->nkids; i++) vstore(vat(arr, i), it[i]);
    int o = out_slot(), at = nd(n);
    fprintf(B, "  call void @irt_short_cat(ptr %%t%d, ptr %%t%d, ptr %%t%d, i32 %s, i64 %s)\n", o, at, arr, b.t, b.p);
    return vload(o);
  }
  V ab[2]; emit_parts(n->kids, 2, ab, 0);
  V a = ab[0], b = ab[1];
  { int s = nd(n); fprintf(B, "  store ptr %%t%d, ptr @cmp_site, align 8\n", s); }
  switch (op) {
  case OP_ADD: case OP_SUB: case OP_MUL: {
    want(a, V_INT, n); want(b, V_INT, n);
    const char *f = op == OP_ADD ? "sadd" : op == OP_SUB ? "ssub" : "smul";
    int s = tmp(), v = tmp(), o = tmp();
    fprintf(B, "  %%t%d = call {i64, i1} @llvm.%s.with.overflow.i64(i64 %s, i64 %s)\n  %%t%d = extractvalue {i64, i1} %%t%d, 0\n  %%t%d = extractvalue {i64, i1} %%t%d, 1\n", s, f, a.p, b.p, v, s, o, s);
    int at = nd(n); char cond[32], call[100]; snprintf(cond, sizeof cond, "%%t%d", o); snprintf(call, sizeof call, "call void @irt_ovf(ptr %%t%d)", at);
    fail_if(cond, call);
    char p[32]; snprintf(p, sizeof p, "%%t%d", v); return vint(p);
  }
  case OP_EQ: case OP_NE: {
    int r = alloca_v(1);
    int e1 = tmp(), t1 = tmp(), t2 = tmp(), fast = tmp(), quick = lbl(), slow = lbl(), join = lbl();
    fprintf(B, "  %%t%d = icmp eq i32 %s, %s\n  %%t%d = sub i32 %s, 1\n  %%t%d = icmp ult i32 %%t%d, 2\n  %%t%d = and i1 %%t%d, %%t%d\n  br i1 %%t%d, label %%L%d, label %%L%d\n",
            e1, a.t, b.t, t1, a.t, t2, t1, fast, e1, t2, fast, quick, slow);
    label(quick); { int c = tmp(); fprintf(B, "  %%t%d = icmp %s i64 %s, %s\n", c, op == OP_EQ ? "eq" : "ne", a.p, b.p); vstore(vat(r, 0), vbool(c)); } br(join);
    label(slow); { int e = tmp(), c = tmp(); fprintf(B, "  %%t%d = call i32 @irt_eq(i32 %s, i64 %s, i32 %s, i64 %s)\n  %%t%d = icmp %s i32 %%t%d, 0\n", e, a.t, a.p, b.t, b.p, c, op == OP_EQ ? "ne" : "eq", e); vstore(vat(r, 0), vbool(c)); } br(join);
    label(join);
    return res_load(r);
  }
  case OP_LT: case OP_LE: case OP_GT: case OP_GE: {
    int x = tmp(), y = tmp(), z = tmp(), at = nd(n);
    fprintf(B, "  %%t%d = icmp ne i32 %s, 2\n  %%t%d = icmp ne i32 %s, 2\n  %%t%d = or i1 %%t%d, %%t%d\n", x, a.t, y, b.t, z, x, y);
    char cond[32], call[100]; snprintf(cond, sizeof cond, "%%t%d", z); snprintf(call, sizeof call, "call void @irt_cmp_fail(ptr %%t%d)", at);
    fail_if(cond, call);
    int c = tmp(); fprintf(B, "  %%t%d = icmp %s i64 %s, %s\n", c, op == OP_LT ? "slt" : op == OP_LE ? "sle" : op == OP_GT ? "sgt" : "sge", a.p, b.p);
    return vbool(c);
  }
  case OP_CAT: {
    int o = out_slot(), at = nd(n);
    fprintf(B, "  call void @irt_cat(ptr %%t%d, ptr %%t%d, i32 %s, i64 %s, i32 %s, i64 %s)\n", o, at, a.t, a.p, b.t, b.p);
    return vload(o);
  }
  }
  return vc(V_UNIT, 0);
}

static V emit_match(Node *n, const char *tail) {
  V v = emit_in(n->kids[0], "0");
  int r = alloca_v(1), join = lbl();
  int all = 0;   /* a case that always matches: the rest can't be reached */
  for (int i = 1; i < n->nkids && !all; i++) {
    Node *p = n->kids[i]->kids[0];
    int hit = lbl(), miss = lbl();
    if (p->kind == P_WILD) { all = 1; br(hit); }
    else if (p->kind == P_INT || p->kind == P_BOOL) {   /* match_pat makes no temporaries for these */
      int a = tmp(), b = tmp(), c = tmp();
      fprintf(B, "  %%t%d = icmp eq i32 %s, %d\n  %%t%d = icmp eq i64 %s, %lld\n  %%t%d = and i1 %%t%d, %%t%d\n  br i1 %%t%d, label %%L%d, label %%L%d\n",
              a, v.t, p->kind == P_INT ? V_INT : V_BOOL, b, v.p, (long long)p->ival, c, a, b, c, hit, miss);
    } else {
      int pa = nd(p), h = tmp(), c = tmp();
      fprintf(B, "  %%t%d = call i32 @irt_match(ptr %%t%d, i32 %s, i64 %s, ptr %%fr)\n  %%t%d = icmp ne i32 %%t%d, 0\n  br i1 %%t%d, label %%L%d, label %%L%d\n", h, pa, v.t, v.p, c, h, c, hit, miss);
    }
    label(hit);
    drop_v(v);
    V x = emit_in(n->kids[i]->kids[1], tail);
    vstore(vat(r, 0), x); br(join);
    label(miss);
  }
  if (!all) { int a = nd(n); fprintf(B, "  call void @irt_nomatch(ptr %%t%d, i32 %s, i64 %s)\n", a, v.t, v.p); }
  fprintf(B, "  unreachable\n");
  label(join);
  return res_load(r);
}

static void steps_add(const char *helper, int ptr_t);
static V emit_for(Node *n) {
  V src, acc0 = vc(V_UNIT, 0);
  if (n->kids[1] && n->kids[0]->effectful) { acc0 = emit_in(n->kids[1], "0"); src = emit_in(n->kids[0], "0"); }
  else { src = emit_in(n->kids[0], "0"); if (n->kids[1]) acc0 = emit_in(n->kids[1], "0"); }
  Node *body = n->kids[2];
  int acc = alloca_v(1); vstore(vat(acc, 0), acc0);
  int idx = tmp(); fprintf(A, "  %%t%d = alloca i64, align 8\n", idx);
  /* a range walks lo..hi, a list 0..len; one body serves both */
  int isr = tmp(), isl = tmp(), ok = tmp(), sp = tmp();
  fprintf(B, "  %%t%d = icmp eq i32 %s, 5\n  %%t%d = icmp eq i32 %s, 4\n  %%t%d = or i1 %%t%d, %%t%d\n  %%t%d = inttoptr i64 %s to ptr\n", isr, src.t, isl, src.t, ok, isr, isl, sp, src.p);
  { int a = nd(n->kids[0]); char cond[32], call[200]; int nok = tmp();
    fprintf(B, "  %%t%d = xor i1 %%t%d, true\n", nok, ok);
    snprintf(cond, sizeof cond, "%%t%d", nok); snprintf(call, sizeof call, "call void @irt_for_fail(ptr %%t%d, i32 %s, i64 %s)", a, src.t, src.p);
    fail_if(cond, call); }
  { int lo = tmp(), st = tmp();
    fprintf(B, "  %%t%d = load i64, ptr %%t%d, align 8\n  %%t%d = select i1 %%t%d, i64 %%t%d, i64 0\n  store i64 %%t%d, ptr %%t%d, align 8\n", lo, sp, st, isr, lo, st, idx); }
  int head = lbl(), bodyl = lbl(), done = lbl();
  br(head); label(head);
  int i = tmp(), hp = tmp(), hi = tmp(), lp = tmp(), len = tmp(), end = tmp(), c = tmp();
  fprintf(B, "  %%t%d = load i64, ptr %%t%d, align 8\n", i, idx);
  fprintf(B, "  %%t%d = getelementptr inbounds i8, ptr %%t%d, i64 %zu\n  %%t%d = load i64, ptr %%t%d, align 8\n", hp, sp, offsetof(Range, hi), hi, hp);
  fprintf(B, "  %%t%d = getelementptr inbounds i8, ptr %%t%d, i64 %zu\n  %%t%d = load i64, ptr %%t%d, align 8\n", lp, sp, offsetof(List, len), len, lp);
  fprintf(B, "  %%t%d = select i1 %%t%d, i64 %%t%d, i64 %%t%d\n  %%t%d = icmp slt i64 %%t%d, %%t%d\n  br i1 %%t%d, label %%L%d, label %%L%d\n", end, isr, hi, len, c, i, end, c, bodyl, done);
  label(bodyl);
  { int a = nd(n); steps_add("step_fail_for", a); }   /* rule S20 */
  if (n->slot >= 0) {
    int item = alloca_v(1), rl = lbl(), ll = lbl(), j = lbl();
    fprintf(B, "  br i1 %%t%d, label %%L%d, label %%L%d\n", isr, rl, ll);
    label(rl); { char p[32]; snprintf(p, sizeof p, "%%t%d", i); vstore(vat(item, 0), vint(p)); } br(j);
    label(ll); {
      int bp = tmp(), op = tmp(), off = tmp(), it = tmp(), k = tmp(), e = tmp();
      fprintf(B, "  %%t%d = load ptr, ptr %%t%d, align 8\n", bp, sp);                         /* l->buf */
      fprintf(B, "  %%t%d = getelementptr inbounds i8, ptr %%t%d, i64 %zu\n  %%t%d = load i64, ptr %%t%d, align 8\n", op, sp, offsetof(List, off), off, op);
      fprintf(B, "  %%t%d = load ptr, ptr %%t%d, align 8\n", it, bp);                         /* buf->items */
      fprintf(B, "  %%t%d = add i64 %%t%d, %%t%d\n  %%t%d = getelementptr inbounds %%V, ptr %%t%d, i64 %%t%d\n", k, off, i, e, it, k);
      V x = vload(e); dup_v(x); vstore(vat(item, 0), x);
    } br(j);
    label(j);
    slot_set(n->slot, vload(item));
  }
  if (n->name2) slot_set(n->slot2, vload(acc));
  V r = emit_block(body, "0");
  if (n->name2) vstore(vat(acc, 0), r);
  else {
    int z = tmp(), a = nd(body); fprintf(B, "  %%t%d = icmp ne i32 %s, 0\n", z, r.t);
    char cond[32], call[100]; snprintf(cond, sizeof cond, "%%t%d", z); snprintf(call, sizeof call, "call void @irt_forbody_fail(ptr %%t%d)", a);
    fail_if(cond, call);
  }
  { int i1 = tmp(); fprintf(B, "  %%t%d = add i64 %%t%d, 1\n  store i64 %%t%d, ptr %%t%d, align 8\n", i1, i, i1, idx); }
  br(head);
  label(done);
  if (n->slot >= 0) slot_set(n->slot, vc(V_UNIT, 0));
  if (n->name2) slot_set(n->slot2, vc(V_UNIT, 0));
  drop_v(src);
  return vload(acc);
}

static int fn_index(Fn *f) { for (int k = 0; k < nf; k++) if (fs[k] == f) return k; return -1; }
static int fn_ptr(int k) {   /* the Fn's address, loaded from @FT */
  int t = tmp(); fprintf(B, "  %%t%d = load ptr, ptr getelementptr inbounds (ptr, ptr @FT, i64 %d)\n", t, k); return t;
}
/* call_fn's steps can be taken in the IR (emit_direct) when the frame can live on the stack,
   the body has no 'try', and the call can't check contracts: the caller, which is the
   function being compiled (cur_fn while its body runs), is in the callee's recursion group,
   or the callee has none (rule S12). */
static int direct_ok(Fn *f) {
  return f && !f->is_extern && !f->is_lambda && f->body && !f->heap_frame && !f->has_try && f->nparams <= 32 && fn_index(f) >= 0;
}
static int direct_call(Fn *f) {
  return direct_ok(f) && cur_f && (cur_f->group == f->group || (!f->nreq && !f->nens));
}
/* int.floor_div and friends: two Ints with a divisor that can't fail are worked out here;
   anything else goes to the builtin, which gives the error */
static int int_bi[7];
static int int_op(int bi) { if (bi < 0) return -1; for (int i = 0; i < 7; i++) if (int_bi[i] == bi) return i; return -1; }
static V emit_int_builtin(Node *n, int op, V *a, int nargs, const char *tail) {
  int r = alloca_v(1), fast = lbl(), slow = lbl(), join = lbl();
  { int s = nd(n); fprintf(B, "  store ptr %%t%d, ptr @cmp_site, align 8\n", s); }   /* irt_call sets it before the builtin */
  int ok = tmp(); fprintf(B, "  %%t%d = icmp eq i32 %s, 2\n", ok, a[0].t);
  if (nargs == 2) { int o2 = tmp(), o3 = tmp(); fprintf(B, "  %%t%d = icmp eq i32 %s, 2\n  %%t%d = and i1 %%t%d, %%t%d\n", o2, a[1].t, o3, ok, o2); ok = o3; }
  if (op <= 3) {   /* divisions: not by zero, not INT64_MIN by -1 */
    int z = tmp(), m = tmp(), m1 = tmp(), mm = tmp(), bad = tmp(), g = tmp(), ok2 = tmp();
    fprintf(B, "  %%t%d = icmp eq i64 %s, 0\n  %%t%d = icmp eq i64 %s, -9223372036854775808\n  %%t%d = icmp eq i64 %s, -1\n  %%t%d = and i1 %%t%d, %%t%d\n  %%t%d = or i1 %%t%d, %%t%d\n  %%t%d = xor i1 %%t%d, true\n  %%t%d = and i1 %%t%d, %%t%d\n",
            z, a[1].p, m, a[0].p, m1, a[1].p, mm, m, m1, bad, z, mm, g, bad, ok2, ok, g);
    ok = ok2;
  } else if (op == 6) {   /* abs: not INT64_MIN */
    int m = tmp(), g = tmp(), ok2 = tmp();
    fprintf(B, "  %%t%d = icmp eq i64 %s, -9223372036854775808\n  %%t%d = xor i1 %%t%d, true\n  %%t%d = and i1 %%t%d, %%t%d\n", m, a[0].p, g, m, ok2, ok, g);
    ok = ok2;
  }
  fprintf(B, "  br i1 %%t%d, label %%L%d, label %%L%d\n", ok, fast, slow);
  label(fast);
  {
    const char *x = a[0].p, *y = nargs == 2 ? a[1].p : "0";
    int res = tmp();
    switch (op) {
    case 0: {   /* floor_div */
      int q = tmp(), rm = tmp(), nz = tmp(), sx = tmp(), sy = tmp(), d = tmp(), adj = tmp(), ad = tmp();
      fprintf(B, "  %%t%d = sdiv i64 %s, %s\n  %%t%d = srem i64 %s, %s\n  %%t%d = icmp ne i64 %%t%d, 0\n  %%t%d = icmp slt i64 %s, 0\n  %%t%d = icmp slt i64 %s, 0\n  %%t%d = xor i1 %%t%d, %%t%d\n  %%t%d = and i1 %%t%d, %%t%d\n  %%t%d = zext i1 %%t%d to i64\n  %%t%d = sub i64 %%t%d, %%t%d\n",
              q, x, y, rm, x, y, nz, rm, sx, x, sy, y, d, sx, sy, adj, nz, d, ad, adj, res, q, ad);
      break; }
    case 1: {   /* floor_mod */
      int rm = tmp(), nz = tmp(), sr = tmp(), sy = tmp(), d = tmp(), adj = tmp(), ad = tmp();
      fprintf(B, "  %%t%d = srem i64 %s, %s\n  %%t%d = icmp ne i64 %%t%d, 0\n  %%t%d = icmp slt i64 %%t%d, 0\n  %%t%d = icmp slt i64 %s, 0\n  %%t%d = xor i1 %%t%d, %%t%d\n  %%t%d = and i1 %%t%d, %%t%d\n  %%t%d = select i1 %%t%d, i64 %s, i64 0\n  %%t%d = add i64 %%t%d, %%t%d\n",
              rm, x, y, nz, rm, sr, rm, sy, y, d, sr, sy, adj, nz, d, ad, adj, y, res, rm, ad);
      break; }
    case 2: fprintf(B, "  %%t%d = sdiv i64 %s, %s\n", res, x, y); break;   /* trunc_div */
    case 3: fprintf(B, "  %%t%d = srem i64 %s, %s\n", res, x, y); break;   /* trunc_rem */
    case 4: case 5: { int c = tmp(); fprintf(B, "  %%t%d = icmp sgt i64 %s, %s\n  %%t%d = select i1 %%t%d, i64 %s, i64 %s\n", c, x, y, res, c, op == 4 ? x : y, op == 4 ? y : x); break; }   /* max, min */
    case 6: { int c = tmp(), ng = tmp(); fprintf(B, "  %%t%d = icmp slt i64 %s, 0\n  %%t%d = sub i64 0, %s\n  %%t%d = select i1 %%t%d, i64 %%t%d, i64 %s\n", c, x, ng, x, res, c, ng, x); break; }   /* abs */
    }
    char p[32]; snprintf(p, sizeof p, "%%t%d", res); vstore(vat(r, 0), vint(p));
  }
  br(join);
  label(slow);
  {
    int args = parts_t; if (nargs > parts_max) parts_max = nargs;
    for (int i = 0; i < nargs; i++) vstore(vat(args, i), a[i]);
    int o = out_slot(), at = nd(n);
    fprintf(B, "  call void @irt_call(ptr %%t%d, ptr %%t%d, ptr %%t%d, i32 %s)\n", o, at, args, tail);
    vstore(vat(r, 0), vload(o));
  }
  br(join);
  label(join);
  return res_load(r);
}

static V emit_call(Node *n, const char *tail) {
  Node *callee = n->kids[0];
  int nargs = n->nkids - 1;
  if (callee->kind == N_QNAME && int_op(callee->bi) >= 0 && nargs == (int_op(callee->bi) == 6 ? 1 : 2)) {
    V vs[2]; emit_parts(n->kids + 1, nargs, vs, 0);
    return emit_int_builtin(n, int_op(callee->bi), vs, nargs, tail);
  }
  if (callee->kind != N_QNAME && n->fn && !n->fn->is_extern && fn_index(n->fn) >= 0 && (strcmp(tail, "0") || direct_call(n->fn))) {
    /* irt_call's steps: a last step hands the call to call_fn's trampoline (tc); any other
       call is made directly when it can be (emit_direct), else through irt_call */
    Fn *f = n->fn; int k = fn_index(f);
    V vs[nargs > 0 ? nargs : 1]; emit_parts(n->kids + 1, nargs, vs, 0);
    int o = out_slot(), r = alloca_v(1), join = lbl();
    if (strcmp(tail, "0")) {
      int yes = lbl(), no = lbl(), c = tmp();
      fprintf(B, "  %%t%d = icmp ne i32 %s, 0\n  br i1 %%t%d, label %%L%d, label %%L%d\n", c, tail, c, yes, no);
      label(yes);
      int fp = fn_ptr(k), ep = tmp(), np = tmp();
      fprintf(B, "  store ptr %%t%d, ptr @tc, align 8\n  %%t%d = getelementptr inbounds i8, ptr @tc, i64 %zu\n  store ptr null, ptr %%t%d, align 8\n  %%t%d = getelementptr inbounds i8, ptr @tc, i64 %zu\n  store i32 %d, ptr %%t%d, align 4\n",
              fp, ep, offsetof(TailCall, env), ep, np, offsetof(TailCall, n), nargs, np);
      for (int i = 0; i < nargs; i++) { int ap = tmp(); fprintf(B, "  %%t%d = getelementptr inbounds i8, ptr @tc, i64 %zu\n", ap, offsetof(TailCall, args) + sizeof(Value) * (size_t)i); vstore(ap, vs[i]); }
      vstore(vat(r, 0), vc(99, 0)); br(join);
      label(no);
    }
    if (direct_call(f)) {
      fprintf(B, "  call void @intent_direct_%d(ptr %%t%d", k, o);
      for (int i = 0; i < nargs; i++) fprintf(B, ", i32 %s, i64 %s", vs[i].t, vs[i].p);
      fprintf(B, ")\n");
    } else {
      int args = parts_t; if (nargs > parts_max) parts_max = nargs;
      for (int i = 0; i < nargs; i++) vstore(vat(args, i), vs[i]);
      int a = nd(n);
      fprintf(B, "  call void @irt_call(ptr %%t%d, ptr %%t%d, ptr %%t%d, i32 0)\n", o, a, args);
    }
    vstore(vat(r, 0), vload(o)); br(join);
    label(join);
    return res_load(r);
  }
  if (callee->kind == N_QNAME || n->fn) {
    int args = parts_array(n->kids + 1, nargs, 0);
    int o = out_slot(), a = nd(n);
    fprintf(B, "  call void @irt_call(ptr %%t%d, ptr %%t%d, ptr %%t%d, i32 %s)\n", o, a, args, tail);
    return vload(o);
  }
  V fv; int args = parts_t;
  V vs[nargs > 0 ? nargs : 1];
  if (callee->effectful) { emit_parts(n->kids + 1, nargs, vs, 0); fv = emit_in(callee, "0"); }
  else { fv = emit_in(callee, "0"); emit_parts(n->kids + 1, nargs, vs, 0); }
  if (nargs > parts_max) parts_max = nargs;
  for (int i = 0; i < nargs; i++) vstore(vat(args, i), vs[i]);   /* after the callee, which may use the buffer too */
  int o = out_slot(), a = nd(n);
  fprintf(B, "  call void @irt_call_value(ptr %%t%d, ptr %%t%d, i32 %s, i64 %s, ptr %%t%d, i32 %s)\n", o, a, fv.t, fv.p, args, tail);
  return vload(o);
}

static V emit_block(Node *n, const char *tail) {   /* eval_block: counts no level of its own */
  for (int i = 0; i < n->nkids; i++) {
    Node *s = n->kids[i];
    int last = i == n->nkids - 1;
    if (s->kind == N_LET) {
      V v = emit_in(s->kids[0], "0");
      if (s->ival) {
        int o = out_slot(), a = nd(s);
        fprintf(B, "  call void @irt_try(ptr %%t%d, ptr %%t%d, i32 %s, i64 %s)\n", o, a, v.t, v.p);
        v = vload(o);
      }
      if (s->slot >= 0) {
        slot_set(s->slot, v);
        if (lreg && s->slot <= cur_f->nslots && (!strcmp(v.t, "1") || !strcmp(v.t, "2"))) {   /* its value has this tag on every run */
          if (!lreg[s->slot]) { lreg[s->slot] = atoi(v.t); lreg_t[s->slot] = tmp(); fprintf(A, "  %%t%d = alloca i64, align 8\n", lreg_t[s->slot]); }
          if (lreg[s->slot] == atoi(v.t)) fprintf(B, "  store i64 %s, ptr %%t%d, align 8\n", v.p, lreg_t[s->slot]);
        }
      } else drop_v(v);
      continue;
    }
    if (last) return emit_in(s, tail);
    V v = emit_in(s, "0");
    int z = tmp(), a = nd(s); fprintf(B, "  %%t%d = icmp ne i32 %s, 0\n", z, v.t);
    char cond[32], call[200]; snprintf(cond, sizeof cond, "%%t%d", z); snprintf(call, sizeof call, "call void @irt_unit_fail(ptr %%t%d, i32 %s, i64 %s)", a, v.t, v.p);
    fail_if(cond, call);
  }
  return vc(V_UNIT, 0);
}

static V emit_node(Node *n, const char *tail) {   /* eval_node, after the level is counted */
  switch (n->kind) {
  case N_BOOL: return vc(V_BOOL, n->ival);
  case N_UNIT: return vc(V_UNIT, 0);
  case N_BIN: return emit_bin(n);
  case N_NOT: {
    V a = emit_in(n->kids[0], "0"); want(a, V_BOOL, n);
    int t = truthy(a), x = tmp(); fprintf(B, "  %%t%d = xor i1 %%t%d, true\n", x, t);
    return vbool(x);
  }
  case N_NEG: {
    V a = emit_in(n->kids[0], "0"); want(a, V_INT, n);
    int s = tmp(), v = tmp(), o = tmp(), at = nd(n);
    fprintf(B, "  %%t%d = call {i64, i1} @llvm.ssub.with.overflow.i64(i64 0, i64 %s)\n  %%t%d = extractvalue {i64, i1} %%t%d, 0\n  %%t%d = extractvalue {i64, i1} %%t%d, 1\n", s, a.p, v, s, o, s);
    char cond[32], call[120]; snprintf(cond, sizeof cond, "%%t%d", o); snprintf(call, sizeof call, "call void @irt_neg_ovf(ptr %%t%d, i64 %s)", at, a.p);
    fail_if(cond, call);
    char p[32]; snprintf(p, sizeof p, "%%t%d", v); return vint(p);
  }
  case N_IF: {
    V c = emit_in(n->kids[0], "0"); want(c, V_BOOL, n->kids[0]);
    int t = truthy(c), r = alloca_v(1), yes = lbl(), no = lbl(), join = lbl();
    fprintf(B, "  br i1 %%t%d, label %%L%d, label %%L%d\n", t, yes, no);
    label(yes); { V x = emit_in(n->kids[1], tail); vstore(vat(r, 0), x); } br(join);
    label(no); { V x = emit_in(n->kids[2], tail); vstore(vat(r, 0), x); } br(join);
    label(join);
    return res_load(r);
  }
  case N_MATCH: return emit_match(n, tail);
  case N_DO: return emit_block(n, tail);
  case N_FOR: return emit_for(n);
  case N_CALL: return emit_call(n, tail);
  case N_UPDATE: {   /* eval_update: the record, then the new fields, unless the record has the effect */
    int eff0 = n->kids[0]->effectful, nf = n->nkids - 1;
    V o = vc(V_UNIT, 0), vs[nf > 0 ? nf : 1];
    if (!eff0) o = emit_in(n->kids[0], "0");
    if (nf > 0) emit_parts(n->kids + 1, nf, vs, 1);
    if (eff0) o = emit_in(n->kids[0], "0");
    int arr = parts_t; if (nf > parts_max) parts_max = nf;
    for (int i = 0; i < nf; i++) vstore(vat(arr, i), vs[i]);
    int out = out_slot(), a = nd(n);
    fprintf(B, "  call void @irt_update(ptr %%t%d, ptr %%t%d, i32 %s, i64 %s, ptr %%t%d)\n", out, a, o.t, o.p, arr);
    return vload(out);
  }
  case N_FIELD: {
    V o = emit_in(n->kids[0], "0");
    int out = out_slot(), a = nd(n);
    fprintf(B, "  call void @irt_field(ptr %%t%d, ptr %%t%d, i32 %s, i64 %s)\n", out, a, o.t, o.p);
    return vload(out);
  }
  case N_CTOR: case N_RECORD: {
    int f = parts_array(n->kids, n->nkids, n->kind == N_RECORD);
    int out = out_slot(), a = nd(n);
    fprintf(B, "  call void @irt_ctor(ptr %%t%d, ptr %%t%d, ptr %%t%d)\n", out, a, f);
    return vload(out);
  }
  case N_LIST: {
    int f = parts_array(n->kids, n->nkids, 0), out = out_slot();
    fprintf(B, "  call void @irt_list(ptr %%t%d, ptr %%t%d, i64 %d)\n", out, f, n->nkids);
    return vload(out);
  }
  case N_INTERP: {
    int f = parts_array(n->kids, n->nkids, 0), out = out_slot(), a = nd(n);
    fprintf(B, "  call void @irt_interp(ptr %%t%d, ptr %%t%d, ptr %%t%d)\n", out, a, f);
    return vload(out);
  }
  case N_RANGE: {
    int f = parts_array(n->kids, 2, 0), out = out_slot(), a = nd(n);
    fprintf(B, "  call void @irt_range(ptr %%t%d, ptr %%t%d, ptr %%t%d)\n", out, a, f);
    return vload(out);
  }
  case N_IS: {
    V v = emit_in(n->kids[0], "0");
    int a = nd(n), r = tmp(), c = tmp();
    fprintf(B, "  %%t%d = call i32 @irt_is(ptr %%t%d, i32 %s, i64 %s)\n  %%t%d = icmp ne i32 %%t%d, 0\n", r, a, v.t, v.p, c, r);
    return vbool(c);
  }
  default: return vc(V_UNIT, 0);
  }
}

/* eval_in: names and numbers count no level; every other node counts one around its steps */
static V emit_in(Node *n, const char *tail) {
  if (n->kind == N_VAR && n->slot >= 0) return emit_var(n);
  if (n->kind == N_INT) return vc(V_INT, n->ival);
  if (!compiled(n)) return emit_fallback(n, tail);
  n_inline++;
  int d0 = tmp(), d1 = tmp(), c = tmp(), a = nd(n);
  fprintf(B, "  %%t%d = load i32, ptr @call_depth, align 4\n  %%t%d = add i32 %%t%d, 1\n  store i32 %%t%d, ptr @call_depth, align 4\n  %%t%d = icmp sgt i32 %%t%d, %d\n",
          d0, d1, d0, d1, c, d1, MAXD);
  char cond[32], call[100]; snprintf(cond, sizeof cond, "%%t%d", c); snprintf(call, sizeof call, "call void @irt_depth_fail(ptr %%t%d)", a);
  fail_if(cond, call);
  V r = emit_node(n, tail);
  int e0 = tmp(), e1 = tmp();
  fprintf(B, "  %%t%d = load i32, ptr @call_depth, align 4\n  %%t%d = sub i32 %%t%d, 1\n  store i32 %%t%d, ptr @call_depth, align 4\n", e0, e1, e0, e1);
  return r;
}

static const char *prelude_ir =
  "%V = type { i32, i64 }\n"
  "@call_depth = external thread_local(initialexec) global i32\n"
  "@cmp_site = external thread_local(initialexec) global ptr\n"
  "declare void @irt_eval(ptr, ptr, ptr, i32)\n"
  "declare void @irt_depth_fail(ptr) noreturn\n"
  "declare void @irt_int_fail(ptr, i32, i64) noreturn\n"
  "declare void @irt_bool_fail(ptr, i32, i64) noreturn\n"
  "declare void @irt_ovf(ptr) noreturn\n"
  "declare void @irt_neg_ovf(ptr, i64) noreturn\n"
  "declare void @irt_cmp_fail(ptr) noreturn\n"
  "declare i32 @irt_eq(i32, i64, i32, i64)\n"
  "declare void @irt_cat(ptr, ptr, i32, i64, i32, i64)\n"
  "declare void @irt_short_cat(ptr, ptr, ptr, i32, i64)\n"
  "declare void @irt_update(ptr, ptr, i32, i64, ptr)\n"
  "declare void @irt_call(ptr, ptr, ptr, i32)\n"
  "declare void @irt_call_value(ptr, ptr, i32, i64, ptr, i32)\n"
  "declare void @irt_field(ptr, ptr, i32, i64)\n"
  "declare void @irt_ctor(ptr, ptr, ptr)\n"
  "declare void @irt_list(ptr, ptr, i64)\n"
  "declare void @irt_interp(ptr, ptr, ptr)\n"
  "declare void @irt_range(ptr, ptr, ptr)\n"
  "declare i32 @irt_is(ptr, i32, i64)\n"
  "declare i32 @irt_match(ptr, i32, i64, ptr)\n"
  "declare void @irt_nomatch(ptr, i32, i64) noreturn\n"
  "declare void @irt_try(ptr, ptr, i32, i64)\n"
  "declare void @irt_unit_fail(ptr, i32, i64) noreturn\n"
  "declare void @irt_for_fail(ptr, i32, i64) noreturn\n"
  "declare void @irt_forbody_fail(ptr) noreturn\n"
  "declare void @step_fail_for(ptr) noreturn\n"
  "declare void @step_fail_call(ptr) noreturn\n"
  "@g_steps = external thread_local(initialexec) global i64\n"
  "@step_budget = external global i64\n"
  "declare void @rc_release(ptr)\n"
  "@cur_fn = external thread_local(initialexec) global ptr\n"
  "@cur_effects = external thread_local(initialexec) global i32\n"
  "@stat_calls = external thread_local(initialexec) global i64\n"
  "@tc = external thread_local(initialexec) global i8\n"
  "declare void @irt_check_arg(ptr, i32, i32, i64)\n"
  "declare void @irt_check_ret(ptr, i32, i64)\n"
  "declare void @irt_call_depth_fail(ptr) noreturn\n"
  "declare void @irt_drop_slots(ptr)\n"
  "declare void @irt_tail_resume(ptr, ptr, ptr, i32)\n"
  "declare void @irt_measure(ptr, ptr, ptr)\n"
  "@fm_zero = internal global [4 x i64] zeroinitializer\n"
  "@dec_m = external thread_local(initialexec) global i64\n"
  "@dec_fresh = external thread_local(initialexec) global i32\n"
  "declare void @llvm.memset.p0.i64(ptr, i8, i64, i1)\n"
  "declare {i64, i1} @llvm.sadd.with.overflow.i64(i64, i64)\n"
  "declare {i64, i1} @llvm.ssub.with.overflow.i64(i64, i64)\n"
  "declare {i64, i1} @llvm.smul.with.overflow.i64(i64, i64)\n"
  /* vdup and vdrop: ref.h's vdup and drop (rc_inc, rc_dec), word for word */
  "define internal void @vdup(i32 %t, i64 %p) alwaysinline {\n"
  "  %a = sub i32 %t, 3\n  %h = icmp ult i32 %a, 7\n  br i1 %h, label %heap, label %done\n"
  "heap:\n  %o = inttoptr i64 %p to ptr\n  %hd = getelementptr inbounds i8, ptr %o, i64 -16\n"
  "  %rc = load atomic i32, ptr %hd monotonic, align 4\n  %pos = icmp sgt i32 %rc, 0\n  br i1 %pos, label %inc, label %neg\n"
  "inc:\n  %r1 = add i32 %rc, 1\n  store i32 %r1, ptr %hd, align 4\n  br label %done\n"
  "neg:\n  %ng = icmp slt i32 %rc, 0\n  br i1 %ng, label %at, label %done\n"
  "at:\n  %x = atomicrmw sub ptr %hd, i32 1 monotonic, align 4\n  br label %done\n"
  "done:\n  ret void\n}\n"
  "define internal void @vdrop(i32 %t, i64 %p) alwaysinline {\n"
  "  %a = sub i32 %t, 3\n  %h = icmp ult i32 %a, 7\n  br i1 %h, label %heap, label %done\n"
  "heap:\n  %o = inttoptr i64 %p to ptr\n  %hd = getelementptr inbounds i8, ptr %o, i64 -16\n"
  "  %rc = load atomic i32, ptr %hd monotonic, align 4\n  %gt = icmp sgt i32 %rc, 1\n  br i1 %gt, label %dec, label %other\n"
  "dec:\n  %r1 = sub i32 %rc, 1\n  store i32 %r1, ptr %hd, align 4\n  br label %done\n"
  "other:\n  %nz = icmp ne i32 %rc, 0\n  br i1 %nz, label %rel, label %done\n"
  "rel:\n  call void @rc_release(ptr %o)\n  br label %done\n"
  "done:\n  ret void\n}\n";

/* check_val_type(v, t, f) for a parameter (i >= 0) or the result (i < 0): its error if not */
static void type_check(Fn *f, int k, Type *t, int i, V v) {
  int want = irt_type_tag(t, f);
  if (want == -1) return;
  char cond[64], call[200]; int c = -1;
  if (want >= 0) { c = tmp(); fprintf(B, "  %%t%d = icmp ne i32 %s, %d\n", c, v.t, want); }
  else if (want == -2) { int a = tmp(), b = tmp(); c = tmp(); fprintf(B, "  %%t%d = icmp ne i32 %s, 4\n  %%t%d = icmp ne i32 %s, 5\n  %%t%d = and i1 %%t%d, %%t%d\n", a, v.t, b, v.t, c, a, b); }
  int fp = fn_ptr(k);
  if (i >= 0) snprintf(call, sizeof call, "call void @irt_check_arg(ptr %%t%d, i32 %d, i32 %s, i64 %s)", fp, i, v.t, v.p);
  else snprintf(call, sizeof call, "call void @irt_check_ret(ptr %%t%d, i32 %s, i64 %s)", fp, v.t, v.p);
  if (c < 0) { fprintf(B, "  %s\n", call); return; }   /* a type check_val_type works out at run time */
  snprintf(cond, sizeof cond, "%%t%d", c);
  /* the helper checks again and gives the error */
  int bad = lbl(), ok = lbl();
  fprintf(B, "  br i1 %s, label %%L%d, label %%L%d\n", cond, bad, ok);
  label(bad); fprintf(B, "  %s\n", call); br(ok);
  label(ok);
}
static void depth_add(int units, int k) {
  int d0 = tmp(), d1 = tmp(), c = tmp();
  fprintf(B, "  %%t%d = load i32, ptr @call_depth, align 4\n  %%t%d = add i32 %%t%d, %d\n  store i32 %%t%d, ptr @call_depth, align 4\n  %%t%d = icmp sgt i32 %%t%d, %d\n", d0, d1, d0, units, d1, c, d1, MAXD);
  char cond[32], call[100]; snprintf(cond, sizeof cond, "%%t%d", c);
  int fp = fn_ptr(k); snprintf(call, sizeof call, "call void @irt_call_depth_fail(ptr %%t%d)", fp);
  fail_if(cond, call);
}
static void depth_sub(int units) {
  int e0 = tmp(), e1 = tmp();
  fprintf(B, "  %%t%d = load i32, ptr @call_depth, align 4\n  %%t%d = sub i32 %%t%d, %d\n  store i32 %%t%d, ptr @call_depth, align 4\n", e0, e1, e0, units, e1);
}
/* rule S20: one step, and past the budget the helper fails, as the evaluator does */
static void steps_add(const char *helper, int ptr_t) {
  int s0 = tmp(), s1 = tmp(), b = tmp(), c = tmp();
  fprintf(B, "  %%t%d = load i64, ptr @g_steps, align 8\n  %%t%d = add i64 %%t%d, 1\n  store i64 %%t%d, ptr @g_steps, align 8\n"
             "  %%t%d = load i64, ptr @step_budget, align 8\n  %%t%d = icmp sgt i64 %%t%d, %%t%d\n", s0, s1, s0, s1, b, c, s1, b);
  char cond[32], call[100]; snprintf(cond, sizeof cond, "%%t%d", c); snprintf(call, sizeof call, "call void @%s(ptr %%t%d)", helper, ptr_t);
  fail_if(cond, call);
}
static void count_call(void) {
  int a = tmp(), b = tmp();
  fprintf(B, "  %%t%d = load i64, ptr @stat_calls, align 8\n  %%t%d = add i64 %%t%d, 1\n  store i64 %%t%d, ptr @stat_calls, align 8\n", a, b, a, b);
}
static void drop_slots(int frame, int n) {   /* frame_release on a frame on the stack */
  if (n > 8) { fprintf(B, "  call void @irt_drop_slots(ptr %%t%d)\n", frame); return; }
  for (int i = 0; i < n; i++) drop_v(vload(slot_ptr(frame, i)));
}
/* A body may go round again instead of returning its own last-step call: when the call is
   to the function itself with no closure frame, call_fn's next step would check no contract
   (caller and callee are one group), push no waiting ensures (there is none), count the same
   levels, and check the same effects; so the frame is released, the arguments checked and
   put in it, and the call counted, as call_fn does, and the body starts again. */
static int self_loop_ok(Fn *f) { return direct_ok(f) && !f->nens; }

/* Rule S19's measure step, inline for a measure of Int parameters, literals and + - *
   (eval.c's fast_measure): when it works out with no overflow and goes down from the
   call before, store it; otherwise irt_measure does call_fn's step, failing as it does.
   args are the parameters' values; dm and df the loaded dec_m and dec_fresh. */
static int fm_val(Node *n, Fn *f, V *args, char *out, char *bad) {
  char a[40], b[40];
  switch (n->kind) {
  case N_INT: snprintf(out, 40, "%lld", (long long)n->ival); return 1;
  case N_VAR: {
    if (n->slot < 0 || n->slot >= f->nparams || n->depth != 0 || n->move) return 0;
    int c = tmp(), o = tmp();
    fprintf(B, "  %%t%d = icmp ne i32 %s, %d\n  %%t%d = or i1 %s, %%t%d\n", c, args[n->slot].t, V_INT, o, bad, c);
    snprintf(bad, 40, "%%t%d", o); snprintf(out, 40, "%s", args[n->slot].p); return 1;
  }
  case N_NEG: case N_BIN: {
    const char *op;
    if (n->kind == N_NEG) { op = "ssub"; snprintf(a, sizeof a, "0"); if (!fm_val(n->kids[0], f, args, b, bad)) return 0; }
    else {
      if (n->ival != OP_ADD && n->ival != OP_SUB && n->ival != OP_MUL) return 0;
      op = n->ival == OP_ADD ? "sadd" : n->ival == OP_SUB ? "ssub" : "smul";
      if (!fm_val(n->kids[0], f, args, a, bad) || !fm_val(n->kids[1], f, args, b, bad)) return 0;
    }
    int s = tmp(), v = tmp(), ov = tmp(), o = tmp();
    fprintf(B, "  %%t%d = call {i64, i1} @llvm.%s.with.overflow.i64(i64 %s, i64 %s)\n  %%t%d = extractvalue {i64, i1} %%t%d, 0\n  %%t%d = extractvalue {i64, i1} %%t%d, 1\n  %%t%d = or i1 %s, %%t%d\n",
            s, op, a, b, v, s, ov, s, o, bad, ov);
    snprintf(bad, 40, "%%t%d", o); snprintf(out, 40, "%%t%d", v); return 1;
  }
  case N_CALL: {   /* length(xs) of a List parameter: a range's hi - lo (0 if empty), a list's len */
    Node *x = n->kids[1];
    int ta = tmp(), tb = tmp(), okk = tmp(), sp0 = tmp(), sp = tmp(), nok = tmp(), o = tmp(), hp = tmp(), lp = tmp(), lo = tmp(), hi = tmp(), ln = tmp(), d = tmp(), gt = tmp(), rl = tmp(), v = tmp();
    V a0 = args[x->slot];
    fprintf(B, "  %%t%d = icmp eq i32 %s, %d\n  %%t%d = icmp eq i32 %s, %d\n  %%t%d = or i1 %%t%d, %%t%d\n  %%t%d = inttoptr i64 %s to ptr\n  %%t%d = select i1 %%t%d, ptr %%t%d, ptr @fm_zero\n",
            ta, a0.t, V_RANGE, tb, a0.t, V_LIST, okk, ta, tb, sp0, a0.p, sp, okk, sp0);
    fprintf(B, "  %%t%d = xor i1 %%t%d, true\n  %%t%d = or i1 %s, %%t%d\n", nok, okk, o, bad, nok);
    fprintf(B, "  %%t%d = getelementptr inbounds i8, ptr %%t%d, i64 %zu\n  %%t%d = getelementptr inbounds i8, ptr %%t%d, i64 %zu\n  %%t%d = load i64, ptr %%t%d, align 8\n  %%t%d = load i64, ptr %%t%d, align 8\n  %%t%d = load i64, ptr %%t%d, align 8\n",
            hp, sp, offsetof(Range, hi), lp, sp, offsetof(List, len), lo, sp, hi, hp, ln, lp);
    fprintf(B, "  %%t%d = sub i64 %%t%d, %%t%d\n  %%t%d = icmp sgt i64 %%t%d, %%t%d\n  %%t%d = select i1 %%t%d, i64 %%t%d, i64 0\n  %%t%d = select i1 %%t%d, i64 %%t%d, i64 %%t%d\n",
            d, hi, lo, gt, hi, lo, rl, gt, d, v, ta, rl, ln);
    snprintf(bad, 40, "%%t%d", o); snprintf(out, 40, "%%t%d", v); return 1;
  }
  default: return 0;
  }
}
static int fm_is_length(Node *n, Fn *f) {   /* length(xs) of a parameter, as eval.c's fast_measure takes it */
  Node *x = n->nkids == 2 ? n->kids[1] : NULL;
  if (!is_length_call(n) || !x || x->kind != N_VAR) return 0;
  return x->slot >= 0 && x->slot < f->nparams && x->depth == 0 && !x->move;
}
static int fm_ok(Node *n, Fn *f) {   /* fm_val would emit it (checked first, so nothing is emitted for nothing) */
  switch (n->kind) {
  case N_INT: return 1;
  case N_VAR: return n->slot >= 0 && n->slot < f->nparams && n->depth == 0 && !n->move;
  case N_NEG: return fm_ok(n->kids[0], f);
  case N_BIN: return (n->ival == OP_ADD || n->ival == OP_SUB || n->ival == OP_MUL) && fm_ok(n->kids[0], f) && fm_ok(n->kids[1], f);
  case N_CALL: return fm_is_length(n, f);
  default: return 0;
  }
}
static void measure_inline(Fn *f, V *args, int fp, int fr0, int caller, int dm, int df) {
  if (!fm_ok(f->decreases, f)) { fprintf(B, "  call void @irt_measure(ptr %%t%d, ptr %%t%d, ptr %%t%d)\n", fp, fr0, caller); return; }
  char m[40], bad[40] = "false";
  fm_val(f->decreases, f, args, m, bad);
  int c0 = tmp(), c1 = tmp(), c2 = tmp(), c3 = tmp(), nb = tmp(), k1 = tmp(), k2 = tmp(), k3 = tmp(), ok = tmp();
  int fast = lbl(), slow = lbl(), join = lbl();
  fprintf(B, "  %%t%d = icmp eq ptr %%t%d, %%t%d\n  %%t%d = icmp eq i32 %%t%d, 0\n  %%t%d = icmp sge i64 %s, 0\n  %%t%d = icmp slt i64 %s, %%t%d\n  %%t%d = xor i1 %s, true\n",
          c0, caller, fp, c1, df, c2, m, c3, m, dm, nb, bad);
  fprintf(B, "  %%t%d = and i1 %%t%d, %%t%d\n  %%t%d = and i1 %%t%d, %%t%d\n  %%t%d = and i1 %%t%d, %%t%d\n  %%t%d = and i1 %%t%d, %%t%d\n  br i1 %%t%d, label %%L%d, label %%L%d\n",
          k1, c0, c1, k2, k1, c2, k3, k2, c3, ok, k3, nb, ok, fast, slow);
  label(fast);
  fprintf(B, "  store i64 %s, ptr @dec_m, align 8\n  store i32 0, ptr @dec_fresh, align 4\n", m);
  br(join);
  label(slow);
  fprintf(B, "  call void @irt_measure(ptr %%t%d, ptr %%t%d, ptr %%t%d)\n", fp, fr0, caller);
  br(join);
  label(join);
}

static void emit_fn(Fn *f, int k, FILE *out) {
  char *bb = NULL, *ab = NULL; size_t bl = 0, al = 0;
  B = open_memstream(&bb, &bl); A = open_memstream(&ab, &al);
  ntmp = 0; nlbl = 0; out_t = tmp(); parts_t = tmp(); parts_max = 1;
  cur_f = f;
  lreg = calloc((size_t)f->nslots + 2, sizeof(int)); lreg_t = calloc((size_t)f->nslots + 2, sizeof(int));
  for (int i = 0; i < 32; i++) preg[i] = 0;
  for (int i = 0; i < f->nparams && i < 32; i++) {
    int w = irt_type_tag(f->ptypes[i], f);
    if (w == V_INT || w == V_BOOL) { preg[i] = w; preg_t[i] = tmp(); fprintf(A, "  %%t%d = alloca i64, align 8\n", preg_t[i]); }
  }
  fprintf(B, "L0:\n");
  for (int i = 0; i < f->nparams && i < 32; i++) if (preg[i]) {
    int p = slot_ptr(frame_up(0), i), g = tmp(), x = tmp();
    fprintf(B, "  %%t%d = getelementptr inbounds i8, ptr %%t%d, i64 8\n  %%t%d = load i64, ptr %%t%d, align 8\n  store i64 %%t%d, ptr %%t%d, align 8\n", g, p, x, g, x, preg_t[i]);
  }
  V r = emit_in(f->body, "%tail");
  if (self_loop_ok(f)) {
    int again = lbl(), done = lbl();
    int a = tmp(), b = tmp(), e = tmp(), fe = tmp(), fn = tmp(), c1 = tmp(), c2 = tmp(), c3 = tmp(), c4 = tmp(), fp = fn_ptr(k);
    fprintf(B, "  %%t%d = icmp eq i32 %s, 99\n  %%t%d = load ptr, ptr @tc, align 8\n  %%t%d = getelementptr inbounds i8, ptr @tc, i64 %zu\n  %%t%d = load ptr, ptr %%t%d, align 8\n  %%t%d = getelementptr inbounds i8, ptr @tc, i64 %zu\n",
            a, r.t, fn, fe, offsetof(TailCall, env), e, fe, b, offsetof(TailCall, n));
    fprintf(B, "  %%t%d = icmp eq ptr %%t%d, %%t%d\n  %%t%d = icmp eq ptr %%t%d, null\n  %%t%d = and i1 %%t%d, %%t%d\n  %%t%d = and i1 %%t%d, %%t%d\n  br i1 %%t%d, label %%L%d, label %%L%d\n",
            c1, fn, fp, c2, e, c3, c1, c2, c4, a, c3, c4, again, done);
    label(again);
    int fr0 = frame_up(0);
    drop_slots(fr0, f->nslots + 1);
    V av[32];
    for (int i = 0; i < f->nparams; i++) {   /* call_fn: the arguments' types, then a new frame with them */
      int ap = tmp(); fprintf(B, "  %%t%d = getelementptr inbounds i8, ptr @tc, i64 %zu\n", ap, offsetof(TailCall, args) + sizeof(Value) * (size_t)i);
      av[i] = vload(ap);
    }
    count_call();
    steps_add("step_fail_call", fp);   /* rule S20 */
    for (int i = 0; i < f->nparams; i++) type_check(f, k, f->ptypes[i], i, av[i]);
    { int sp = slot_ptr(fr0, 0); fprintf(B, "  call void @llvm.memset.p0.i64(ptr %%t%d, i8 0, i64 %zu, i1 false)\n", sp, sizeof(Value) * (size_t)(f->nslots + 1)); }
    for (int i = 0; i < f->nparams; i++) vstore(slot_ptr(fr0, i), av[i]);
    if (f->decreases) {   /* rule S19, as call_fn's next step */
      int dm = tmp(), df = tmp();
      fprintf(B, "  %%t%d = load i64, ptr @dec_m, align 8\n  %%t%d = load i32, ptr @dec_fresh, align 4\n", dm, df);
      measure_inline(f, av, fp, fr0, fp, dm, df);
    }
    br(0);
    label(done);
  }
  fprintf(B, "  store i32 %s, ptr %%out, align 8\n  %%rp = getelementptr inbounds i8, ptr %%out, i64 8\n  store i64 %s, ptr %%rp, align 8\n  ret void\n", r.t, r.p);
  fprintf(A, "  %%t%d = alloca %%V, align 8\n  %%t%d = alloca %%V, i32 %d, align 8\n", out_t, parts_t, parts_max);
  fclose(B); fclose(A);
  fprintf(out, "define void @intent_body_%d(ptr %%out, ptr %%fr, i32 %%tail) {\nentry:\n%s  br label %%L0\n%s}\n", k, ab, bb);
  free(bb); free(ab);
  cur_f = NULL; free(lreg); free(lreg_t); lreg = lreg_t = NULL;
}

/* call_fn's steps for a call that checks no contract, in the same order (see direct_ok) */
static void emit_direct(Fn *f, int k, FILE *out) {
  char *bb = NULL; size_t bl = 0;
  B = open_memstream(&bb, &bl);
  ntmp = 0; nlbl = 0;
  int units = 1 + (f->nslots + 7) / 8, ns = f->nslots + 1;
  size_t sz = sizeof(Frame) + sizeof(Value) * (size_t)ns;
  fprintf(B, "  %%fr = alloca i8, i64 %zu, align 16\n", sz);
  int se = tmp(), of = tmp();
  fprintf(B, "  %%t%d = load i32, ptr @cur_effects, align 4\n  %%t%d = load ptr, ptr @cur_fn, align 8\n", se, of);
  depth_add(units, k);
  count_call();
  steps_add("step_fail_call", fn_ptr(k));
  for (int i = 0; i < f->nparams; i++) { V a; snprintf(a.t, sizeof a.t, "%%a%dt", i); snprintf(a.p, sizeof a.p, "%%a%dp", i); type_check(f, k, f->ptypes[i], i, a); }
  int fp = fn_ptr(k);
  fprintf(B, "  call void @llvm.memset.p0.i64(ptr %%fr, i8 0, i64 %zu, i1 false)\n", sz);
  { int p = tmp(), q = tmp(); fprintf(B, "  %%t%d = getelementptr inbounds i8, ptr %%fr, i64 %zu\n  store ptr %%t%d, ptr %%t%d, align 8\n  %%t%d = getelementptr inbounds i8, ptr %%fr, i64 %zu\n  store i32 %d, ptr %%t%d, align 4\n",
                                 p, offsetof(Frame, fn), fp, p, q, offsetof(Frame, n), ns, q); }
  int fr0 = tmp(); fprintf(B, "  %%t%d = getelementptr inbounds i8, ptr %%fr, i64 0\n", fr0);
  for (int i = 0; i < f->nparams; i++) { V a; snprintf(a.t, sizeof a.t, "%%a%dt", i); snprintf(a.p, sizeof a.p, "%%a%dp", i); vstore(slot_ptr(fr0, i), a); }
  int sm = 0, sf = 0;
  if (f->decreases) {   /* rule S19: call_fn's measure step, after its requires (none is checked here) */
    sm = tmp(); sf = tmp();
    fprintf(B, "  %%t%d = load i64, ptr @dec_m, align 8\n  %%t%d = load i32, ptr @dec_fresh, align 4\n", sm, sf);
    V av[32];
    for (int i = 0; i < f->nparams; i++) { snprintf(av[i].t, sizeof av[i].t, "%%a%dt", i); snprintf(av[i].p, sizeof av[i].p, "%%a%dp", i); }
    measure_inline(f, av, fp, fr0, of, sm, sf);
  }
  fprintf(B, "  store i32 %u, ptr @cur_effects, align 4\n  store ptr %%t%d, ptr @cur_fn, align 8\n", f->effects, fp);
  fprintf(B, "  call void @intent_body_%d(ptr %%out, ptr %%fr, i32 1)\n  store ptr %%t%d, ptr @cur_fn, align 8\n", k, of);
  int op = tmp(); fprintf(B, "  %%t%d = getelementptr inbounds i8, ptr %%out, i64 0\n", op);
  V r = vload(op);
  int tl = lbl(), fin = lbl(), c = tmp();
  fprintf(B, "  %%t%d = icmp eq i32 %s, 99\n  br i1 %%t%d, label %%L%d, label %%L%d\n", c, r.t, c, tl, fin);
  label(tl);
  fprintf(B, "  call void @irt_tail_resume(ptr %%out, ptr %%t%d, ptr %%fr, i32 %%t%d)\n", fp, se);
  if (f->decreases) fprintf(B, "  store i64 %%t%d, ptr @dec_m, align 8\n  store i32 %%t%d, ptr @dec_fresh, align 4\n", sm, sf);
  fprintf(B, "  ret void\n");
  label(fin);
  type_check(f, k, f->ret, -1, r);
  drop_slots(fr0, ns);
  if (f->decreases) fprintf(B, "  store i64 %%t%d, ptr @dec_m, align 8\n  store i32 %%t%d, ptr @dec_fresh, align 4\n", sm, sf);
  fprintf(B, "  store i32 %%t%d, ptr @cur_effects, align 4\n", se);
  depth_sub(units);
  fprintf(B, "  ret void\n");
  fclose(B);
  fprintf(out, "define internal void @intent_direct_%d(ptr %%out", k);
  for (int i = 0; i < f->nparams; i++) fprintf(out, ", i32 %%a%dt, i64 %%a%dp", i, i);
  fprintf(out, ") noinline {\nentry:\n%s}\n", bb);
  free(bb);
}

static uint64_t fnv(const char *s, size_t n) { uint64_t h = 1469598103934665603ULL; for (size_t i = 0; i < n; i++) { h ^= (unsigned char)s[i]; h *= 1099511628211ULL; } return h; }
static void mkdirs(char *p) { for (char *s = p + 1; *s; s++) if (*s == '/') { *s = 0; mkdir(p, 0755); *s = '/'; } mkdir(p, 0755); }
__attribute__((noreturn)) static void nfail(const char *msg, const char *x) { fprintf(stderr, "intent: native build: %s%s\n", msg, x ? x : ""); exit(2); }

void native_load(void) {
  nf = 0; fs = malloc(sizeof(Fn *) * (size_t)(prog.nfns + prog.nlambdas + 1));
  static const char *const int_names[7] = { "floor_div", "floor_mod", "trunc_div", "trunc_rem", "max", "min", "abs" };
  for (int i = 0; i < 7; i++) int_bi[i] = find_builtin("int", int_names[i]);
  for (int i = 0; i < prog.nfns; i++) if (!prog.fns[i]->is_extern && prog.fns[i]->body) fs[nf++] = prog.fns[i];
  for (int i = 0; i < prog.nlambdas; i++) if (!prog.lambdas[i]->is_extern && prog.lambdas[i]->body) fs[nf++] = prog.lambdas[i];
  char *ir = NULL; size_t irl = 0; FILE *o = open_memstream(&ir, &irl);
  fprintf(o, "; Intent native build: %d function bodies\n%s", nf, prelude_ir);
  for (int k = 0; k < nf; k++) emit_fn(fs[k], k, o);
  for (int k = 0; k < nf; k++) if (direct_ok(fs[k])) emit_direct(fs[k], k, o);
  fprintf(o, "@NT = global [%d x ptr] zeroinitializer, align 8\n", nnt > 0 ? nnt : 1);
  fprintf(o, "@FT = global [%d x ptr] zeroinitializer, align 8\n", nf > 0 ? nf : 1);
  fclose(o);
  /* built once per program text: the cache is keyed by the IR, which names no addresses */
  char dir[4096];
  const char *c = getenv("INTENT_NATIVE_CACHE"), *x = getenv("XDG_CACHE_HOME"), *h = getenv("HOME");
  if (c && *c) snprintf(dir, sizeof dir, "%s", c);
  else if (x && *x) snprintf(dir, sizeof dir, "%s/intent-native", x);
  else if (h && *h) snprintf(dir, sizeof dir, "%s/.cache/intent-native", h);
  else snprintf(dir, sizeof dir, "/tmp/intent-native-%d", (int)getuid());
  mkdirs(dir);
  char so[4400]; snprintf(so, sizeof so, "%s/%016llx.so", dir, (unsigned long long)fnv(ir, irl));
  if (access(so, R_OK)) {
    char ll[4400], tso[4400];
    snprintf(ll, sizeof ll, "%s/%016llx.%d.ll", dir, (unsigned long long)fnv(ir, irl), (int)getpid());
    snprintf(tso, sizeof tso, "%s/%016llx.%d.so", dir, (unsigned long long)fnv(ir, irl), (int)getpid());
    FILE *w = fopen(ll, "w"); if (!w) nfail("can't write ", ll);
    fwrite(ir, 1, irl, w); fclose(w);
    const char *cc = getenv("INTENT_CLANG"); if (!cc || !*cc) cc = "clang";
    pid_t pid = fork();
    if (pid == 0) {
      dup2(2, 1);
      execlp(cc, cc, "-O2", "-shared", "-fPIC", "-Wno-override-module", "-x", "ir", ll, "-o", tso, (char *)NULL);
      _exit(127);
    }
    int st = 0; if (pid < 0 || waitpid(pid, &st, 0) < 0 || !WIFEXITED(st) || WEXITSTATUS(st)) nfail("clang couldn't build ", ll);
    unlink(ll);
    if (rename(tso, so)) nfail("can't save ", so);
  }
  void *lib = dlopen(so, RTLD_NOW | RTLD_LOCAL);
  if (!lib) nfail("can't load: ", dlerror());
  void **tab = dlsym(lib, "NT"); if (!tab) nfail("no node table in ", so);
  memcpy(tab, nt, sizeof(Node *) * (size_t)nnt);
  void **ftab = dlsym(lib, "FT"); if (!ftab) nfail("no function table in ", so);
  memcpy(ftab, fs, sizeof(Fn *) * (size_t)nf);
  for (int k = 0; k < nf; k++) {
    char name[40]; snprintf(name, sizeof name, "intent_body_%d", k);
    void *p = dlsym(lib, name); if (!p) nfail("missing ", name);
    fs[k]->native = (void (*)(struct Value *, struct Frame *, int))p;
  }
  if (getenv("INTENT_NATIVE_STATS")) fprintf(stderr, "native: %d bodies, %d nodes compiled, %d left to the evaluator", nf, n_inline, n_fallback);
    if (getenv("INTENT_NATIVE_STATS")) { for (int k = 0; k < 64; k++) if (fb_kind[k]) fprintf(stderr, " [kind %d: %d]", k, fb_kind[k]); fprintf(stderr, "\n"); }
  free(ir); free(fs); fs = NULL; nf = 0;
}
#endif
