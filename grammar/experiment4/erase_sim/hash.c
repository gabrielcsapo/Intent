/* Logic hashes. Two spellings of the same meaning get the same hash.
   The rewrites are listed in GRAMMAR.md section 10. */
#include "ref.h"
#include <string.h>
#include <stdlib.h>

static uint64_t mix(uint64_t h, uint64_t x) {
  h ^= x + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
  h *= 0xff51afd7ed558ccdull; h ^= h >> 33;
  h *= 0xc4ceb9fe1a85ec53ull; h ^= h >> 29;
  return h;
}
static uint64_t hs(const char *s) { uint64_t h = 1469598103934665603ull; while (*s) h = (h ^ (unsigned char)*s++) * 1099511628211ull; return h; }
static uint64_t T1(const char *tag, uint64_t a) { return mix(hs(tag), a); }
static uint64_t T2(const char *tag, uint64_t a, uint64_t b) { return mix(mix(hs(tag), a), b); }
static uint64_t T3(const char *tag, uint64_t a, uint64_t b, uint64_t c) { return mix(mix(mix(hs(tag), a), b), c); }

typedef struct {
  uint64_t *maps[64]; int nmaps;
  int loops;
} HS;

static Fn *stack[256]; static int nstack;
static int rec_low = 1 << 30;

static uint64_t H(HS *s, Node *n, int neg);
static int user_ctor(Ctor *c) { return c && c->owner && strcmp(c->owner->name,"Option") && strcmp(c->owner->name,"Result") && strcmp(c->owner->name,"Order") && strcmp(c->owner->name,"Split"); }
static uint64_t cname(Ctor *c, const char *name) { return user_ctor(c) ? T2("uctor", (uint64_t)c->index, (uint64_t)c->nfields) : hs(name); }
static uint64_t fname(Ctor *c, int idx, const char *name) { return (c && idx >= 0 && user_ctor(c)) ? T1("fidx", (uint64_t)idx) : hs(name); }

static uint64_t fn_hash_inner(Fn *f);
static int *param_rank(Fn *f);

static int neg_cmp(int op) {
  switch (op) { case OP_EQ: return OP_NE; case OP_NE: return OP_EQ; case OP_LT: return OP_GE; case OP_LE: return OP_GT; case OP_GT: return OP_LE; case OP_GE: return OP_LT; }
  return op;
}
static const char *opname(int op) {
  static const char *names[] = {"+", "-", "*", "==", "!=", "<", "<=", ">", ">=", "and", "or", "++"};
  return names[op];
}
static int is_lit_bool(Node *n, int *v) { if (n->kind == N_BOOL) { *v = (int)n->ival; return 1; } return 0; }
static int is_lit_int(Node *n, int64_t k) { return n->kind == N_INT && n->ival == k; }

static int is_show_call(Node *n) {
  if (n->kind != N_CALL || n->kids[0]->kind != N_QNAME || n->nkids != 2) return 0;
  return (!strcmp(n->kids[0]->name, "int") || !strcmp(n->kids[0]->name, "bool")) && !strcmp(n->kids[0]->name2, "to_text");
}

/* Concatenation: flatten ++ chains and interpolations into parts. */
typedef struct { uint64_t parts[256]; int n; char lit[4096]; size_t litn; int has_lit; Node *lists[64]; int nlists; } Cat;
static void cat_flush(Cat *c) {
  if (c->has_lit && c->litn) c->parts[c->n++] = T1("lit", hs(xstrndup(c->lit, c->litn)));
  c->litn = 0; c->has_lit = 0;
}
static void cat_add(HS *s, Cat *c, Node *p) {
  if (p->kind == N_BIN && p->ival == OP_CAT) { cat_add(s, c, p->kids[0]); cat_add(s, c, p->kids[1]); return; }
  if (p->kind == N_INTERP) { for (int i = 0; i < p->nkids; i++) cat_add(s, c, p->kids[i]); return; }
  if (p->kind == N_TEXT) {
    size_t l = strlen(p->name);
    if (c->litn + l < sizeof c->lit) { memcpy(c->lit + c->litn, p->name, l); c->litn += l; }
    c->has_lit = 1;
    return;
  }
  cat_flush(c);
  if (c->n >= 250) return;
  if (p->kind == N_LIST) {   /* adjacent list literals merge: [a] ++ [b] is [a, b] */
    uint64_t h = 0;
    for (int i = 0; i < p->nkids; i++) h = mix(h, H(s, p->kids[i], 0));
    c->parts[c->n++] = T2("items", (uint64_t)p->nkids, h);
    return;
  }
  if (is_show_call(p)) c->parts[c->n++] = T1("show", H(s, p->kids[1], 0));
  else c->parts[c->n++] = T1("show", H(s, p, 0));
}
static uint64_t cat_hash(HS *s, Node *n) {
  Cat *c = calloc(1, sizeof(Cat));
  cat_add(s, c, n);
  cat_flush(c);
  /* merge adjacent list-literal parts */
  uint64_t h = hs("concat");
  for (int i = 0; i < c->n; i++) h = mix(h, c->parts[i]);
  if (c->n == 1) h = c->parts[0];
  free(c);
  return h;
}

static uint64_t pat_hash(HS *s, Node *p, uint64_t subject) {
  switch (p->kind) {
  case P_WILD: return hs("any");
  case P_BIND: if (p->slot >= 0) s->maps[s->nmaps - 1][p->slot] = subject; return hs("any");
  case P_INT: return T1("pint", (uint64_t)p->ival);
  case P_TEXT: return T1("ptext", hs(p->name));
  case P_BOOL: return T1("pbool", (uint64_t)p->ival);
  case P_CTOR: {
    uint64_t h = T1("pctor", cname(p->ctor, p->name));
    for (int i = 0; i < p->nkids; i++) h = mix(h, pat_hash(s, p->kids[i], T3("proj", subject, cname(p->ctor, p->name), (uint64_t)i)));
    return h;
  }
  case P_LIST: {
    uint64_t h = T2("plist", (uint64_t)p->nkids, p->name2 != NULL);
    for (int i = 0; i < p->nkids; i++) h = mix(h, pat_hash(s, p->kids[i], T2("at", subject, (uint64_t)i)));
    if (p->name2 && p->slot2 >= 0) s->maps[s->nmaps - 1][p->slot2] = T2("from", subject, (uint64_t)p->nkids);
    return h;
  }
  default: return 0;
  }
}

static int cmp_u64(const void *a, const void *b) { uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b; return x < y ? -1 : x > y; }

static uint64_t if_hash(uint64_t cpos, uint64_t cneg, uint64_t a, uint64_t b) {
  /* if c then a else b == if not c then b else a: pick the smaller condition hash */
  return cpos < cneg ? T3("if", cpos, a, b) : T3("if", cneg, b, a);
}

static uint64_t match_hash(HS *s, Node *n) {
  Node *subj = n->kids[0];
  /* match over Bool with both literals is an if */
  if (n->nkids == 3 && n->kids[1]->kids[0]->kind == P_BOOL && n->kids[2]->kids[0]->kind == P_BOOL) {
    Node *t = n->kids[1]->kids[0]->ival ? n->kids[1] : n->kids[2];
    Node *f = n->kids[1]->kids[0]->ival ? n->kids[2] : n->kids[1];
    return if_hash(H(s, subj, 0), H(s, subj, 1), H(s, t->kids[1], 0), H(s, f->kids[1], 0));
  }
  uint64_t sh = H(s, subj, 0);
  int nc = n->nkids - 1;
  uint64_t *cases = malloc(sizeof(uint64_t) * nc);
  int sortable = 1;
  for (int i = 0; i < nc; i++) {
    Node *c = n->kids[i + 1];
    Node *p = c->kids[0];
    if (p->kind != P_CTOR) sortable = 0;
    for (int j = 0; j < i; j++) if (n->kids[j + 1]->kids[0]->kind == P_CTOR && p->kind == P_CTOR && n->kids[j + 1]->kids[0]->name == p->name) sortable = 0;
    uint64_t ph = pat_hash(s, p, sh);
    cases[i] = T2("case", ph, H(s, c->kids[1], 0));
  }
  if (sortable) qsort(cases, nc, sizeof(uint64_t), cmp_u64);
  uint64_t h = T1("match", sh);
  for (int i = 0; i < nc; i++) h = mix(h, cases[i]);
  free(cases);
  return h;
}

static uint64_t block_hash(HS *s, Node *n) {
  uint64_t items = hs("do"); int nitems = 0;
  uint64_t *map = s->maps[s->nmaps - 1];
  for (int i = 0; i < n->nkids; i++) {
    Node *st = n->kids[i];
    int last = i == n->nkids - 1;
    if (st->kind == N_LET) {
      uint64_t v = H(s, st->kids[0], 0);
      if (st->ival) {                         /* try: an exit point in the sequence */
        uint64_t it = T1("try", v);
        items = mix(items, it); nitems++;
        if (st->slot >= 0) map[st->slot] = T2("unwrap", it, (uint64_t)nitems);
      } else if (st->kids[0]->effectful) {    /* an effect happens here, in order */
        uint64_t it = T1("eff", v);
        items = mix(items, it); nitems++;
        if (st->slot >= 0) map[st->slot] = T2("ret", it, (uint64_t)nitems);
        else items = mix(items, hs("drop"));
      } else if (st->slot >= 0) {
        map[st->slot] = v;                    /* a pure let is just a name for its node */
      }
      continue;
    }
    uint64_t v = H(s, st, 0);
    if (last) return nitems ? mix(items, T1("value", v)) : v;
    items = mix(items, T1("stmt", v)); nitems++;
  }
  return items;
}

static uint64_t lambda_hash(HS *s, Node *n) {
  Fn *f = n->fn;
  Node *b = f->body;
  /* eta: fn (x) -> T = g(x) is g */
  if (b->kind == N_CALL && b->nkids - 1 == f->nparams) {
    int ok = 1;
    for (int i = 0; i < f->nparams; i++) { Node *a = b->kids[i + 1]; if (!(a->kind == N_VAR && a->depth == 0 && a->slot == i)) ok = 0; }
    Node *callee = b->kids[0];
    if (ok && (callee->kind == N_QNAME || (callee->kind == N_VAR && callee->fn && !callee->is_const))) {
      if (callee->kind == N_QNAME) return T1("builtin", hs(callee->name2 && !strcmp(callee->name2, "par_map") ? "list.map" : xstrndup(node_src(callee), strlen(node_src(callee)))));
      return T1("fnref", fn_hash_inner(callee->fn));
    }
  }
  if (s->nmaps == 64) return 0;
  uint64_t *map = calloc(f->nslots + 2, sizeof(uint64_t));
  for (int i = 0; i < f->nparams; i++) map[i] = T2("lparam", (uint64_t)s->nmaps, (uint64_t)i);
  s->maps[s->nmaps++] = map;
  uint64_t h = T2("lambda", (uint64_t)f->nparams, H(s, b, 0));
  s->nmaps--;
  free(map);
  return h;
}

static uint64_t builtin_name_hash(Node *q) {
  if (!strcmp(q->name, "list") && !strcmp(q->name2, "par_map")) return T1("builtin", hs("list.map"));
  char buf[128]; snprintf(buf, sizeof buf, "%s.%s", q->name, q->name2);
  return T1("builtin", hs(buf));
}

static uint64_t H(HS *s, Node *n, int neg) {
  if (!n) return hs("none");
  switch (n->kind) {
  case N_NOT: return H(s, n->kids[0], !neg);
  case N_IS: return T2(neg ? "is_not" : "is", hs(n->name), H(s, n->kids[0], 0));
  case N_BOOL: return T1("bool", (uint64_t)(n->ival ^ neg));
  case N_BIN: {
    int op = (int)n->ival;
    Node *a = n->kids[0], *b = n->kids[1];
    if (op == OP_AND || op == OP_OR) {
      if (neg) op = op == OP_AND ? OP_OR : OP_AND;   /* De Morgan keeps the evaluation order */
      return T3(opname(op), H(s, a, neg), H(s, b, neg), 0);
    }
    if (op == OP_EQ || op == OP_NE) {
      int bv;
      int flip = op == OP_NE;
      if (is_lit_bool(b, &bv)) return H(s, a, neg ^ flip ^ !bv);
      if (is_lit_bool(a, &bv)) return H(s, b, neg ^ flip ^ !bv);
    }
    if (op >= OP_EQ && op <= OP_GE) {
      if (neg) op = neg_cmp(op);
      uint64_t ha = H(s, a, 0), hb = H(s, b, 0);
      if (op == OP_GT) { op = OP_LT; uint64_t t = ha; ha = hb; hb = t; }
      else if (op == OP_GE) { op = OP_LE; uint64_t t = ha; ha = hb; hb = t; }
      if ((op == OP_EQ || op == OP_NE) && ha > hb) { uint64_t t = ha; ha = hb; hb = t; }
      return T3(opname(op), ha, hb, 0);
    }
    if (neg) return T1("not", H(s, n, 0));
    if (op == OP_CAT) return cat_hash(s, n);
    if (op == OP_ADD) {
      if (is_lit_int(b, 0)) return H(s, a, 0);
      if (is_lit_int(a, 0)) return H(s, b, 0);
    }
    if (op == OP_MUL) {
      if (is_lit_int(b, 1)) return H(s, a, 0);
      if (is_lit_int(a, 1)) return H(s, b, 0);
    }
    if (op == OP_SUB && b->kind == N_INT && b->ival != INT64_MIN) {
      /* x - k is x + (-k) */
      if (b->ival == 0) return H(s, a, 0);
      uint64_t ha = H(s, a, 0), hk = T1("int", (uint64_t)(-b->ival));
      return T3("+", ha < hk ? ha : hk, ha < hk ? hk : ha, 0);
    }
    uint64_t ha = H(s, a, 0), hb = H(s, b, 0);
    if ((op == OP_ADD || op == OP_MUL) && ha > hb) { uint64_t t = ha; ha = hb; hb = t; }
    return T3(opname(op), ha, hb, 0);
  }
  default: break;
  }
  if (neg) return T1("not", H(s, n, 0));
  switch (n->kind) {
  case N_INT: return T1("int", (uint64_t)n->ival);
  case N_TEXT: return T1("lit", hs(n->name));
  case N_INTERP: return cat_hash(s, n);
  case N_UNIT: return hs("unit");
  case N_RESULT: return hs("result");
  case N_VAR:
    if (n->slot >= 0) {
      int lvl = s->nmaps - 1 - n->depth;
      if (lvl < 0) return 0;
      return s->maps[lvl][n->slot];
    }
    if (n->is_const) return T1("const", hs(n->fn->name));
    return T1("fnref", fn_hash_inner(n->fn));
  case N_QNAME: return builtin_name_hash(n);
  case N_NEG: {
    Node *x = n->kids[0];
    if (x->kind == N_NEG) return H(s, x->kids[0], 0);
    if (x->kind == N_INT) return T1("int", (uint64_t)(-x->ival));
    return T1("neg", H(s, x, 0));
  }
  case N_CTOR: case N_RECORD: {
    uint64_t h = T1("ctor", cname(n->ctor, n->name));
    for (int i = 0; i < n->nkids; i++) h = mix(h, H(s, n->kind == N_RECORD ? n->kids[i]->kids[0] : n->kids[i], 0));
    return h;
  }
  case N_LIST: {
    uint64_t h = 0;
    for (int i = 0; i < n->nkids; i++) h = mix(h, H(s, n->kids[i], 0));
    return T2("items", (uint64_t)n->nkids, h);
  }
  case N_FIELD: return T2("field", H(s, n->kids[0], 0), fname(n->ctor, n->field_index, n->name));
  case N_UPDATE: {
    uint64_t f[64]; int k = 0;
    for (int i = 1; i < n->nkids && k < 64; i++) f[k++] = T2("set", hs(n->kids[i]->name), H(s, n->kids[i]->kids[0], 0));
    qsort(f, k, sizeof(uint64_t), cmp_u64);
    uint64_t h = T1("with", H(s, n->kids[0], 0));
    for (int i = 0; i < k; i++) h = mix(h, f[i]);
    return h;
  }
  case N_CALL: {
    Node *callee = n->kids[0];
    if (is_show_call(n)) return T1("show", H(s, n->kids[1], 0));
    if (callee->kind == N_QNAME && !strcmp(callee->name, "option") && !strcmp(callee->name2, "unwrap_or") && n->nkids == 3) {
      /* option.unwrap_or(o, d) is: match o case Some(v) then v case None then d end */
      uint64_t sh = H(s, n->kids[1], 0);
      uint64_t c[2];
      c[0] = T2("case", mix(T1("pctor", hs("Some")), hs("any")), T3("proj", sh, hs("Some"), 0));
      c[1] = T2("case", T1("pctor", hs("None")), H(s, n->kids[2], 0));
      qsort(c, 2, sizeof(uint64_t), cmp_u64);
      return mix(mix(T1("match", sh), c[0]), c[1]);
    }
    uint64_t h;
    if (callee->kind == N_QNAME) h = builtin_name_hash(callee);
    else if (n->fn) h = T1("fnref", fn_hash_inner(n->fn));
    else h = H(s, callee, 0);
    h = T1("call", h);
    if (callee->kind != N_QNAME && n->fn && n->fn->nparams == n->nkids - 1 && n->nkids - 1 <= 64) {
      int *rank = param_rank(n->fn);
      uint64_t args[64];
      for (int i = 1; i < n->nkids; i++) args[rank[i - 1]] = H(s, n->kids[i], 0);
      for (int i = 0; i < n->nkids - 1; i++) h = mix(h, args[i]);
    } else {
      for (int i = 1; i < n->nkids; i++) h = mix(h, H(s, n->kids[i], 0));
    }
    return h;
  }
  case N_IF: {
    Node *c = n->kids[0], *a = n->kids[1], *b = n->kids[2];
    int av, bv;
    if (is_lit_bool(a, &av) && is_lit_bool(b, &bv) && av != bv) return H(s, c, !av);
    return if_hash(H(s, c, 0), H(s, c, 1), H(s, a, 0), H(s, b, 0));
  }
  case N_MATCH: return match_hash(s, n);
  case N_DO: return block_hash(s, n);
  case N_FOR: {
    uint64_t src = H(s, n->kids[0], 0);
    uint64_t init = n->kids[1] ? H(s, n->kids[1], 0) : hs("each");
    int d = s->loops++;
    uint64_t *map = s->maps[s->nmaps - 1];
    map[n->slot] = T1("loopvar", (uint64_t)d);
    if (n->slot2 >= 0) map[n->slot2] = T1("acc", (uint64_t)d);
    uint64_t body = H(s, n->kids[2], 0);
    s->loops--;
    return T3("for", src, init, body);
  }
  case N_LAMBDA: return lambda_hash(s, n);
  case N_RANGE: return T3(n->ival ? "range=" : "range<", H(s, n->kids[0], 0), H(s, n->kids[1], 0), 0);
  default: return T1("node", (uint64_t)n->kind);
  }
}

/* Round 4: parameter order is not part of the hash. Parameters are put in a
   canonical order by type (a stable sort, so two parameters of the same type keep
   the order they were written in, because swapping those can change meaning), and
   every call hashes its arguments in that same order. format_line(show, c, w, name)
   and format_line(c, show, w, name) are then one program. Externs keep C's order. */
static uint64_t type_key(Type *t) {
  if (!t) return 0;
  uint64_t h = t->kind == TY_FN ? T1("tfn", (uint64_t)t->effects) : hs(t->name);
  for (int i = 0; i < t->nargs; i++) h = mix(h, type_key(t->args[i]));
  if (t->ret) h = mix(h, type_key(t->ret));
  return h;
}
static int *param_rank(Fn *f) {
  if (f->prank) return f->prank;
  int n = f->nparams;
  int *order = malloc(sizeof(int) * (n ? n : 1)), *rank = malloc(sizeof(int) * (n ? n : 1));
  uint64_t *key = malloc(sizeof(uint64_t) * (n ? n : 1));
  for (int i = 0; i < n; i++) { order[i] = i; key[i] = f->is_extern || f->is_lambda ? (uint64_t)i : type_key(f->ptypes[i]); }
  for (int i = 1; i < n; i++)   /* insertion sort: stable */
    for (int j = i; j > 0 && key[order[j - 1]] > key[order[j]]; j--) { int t = order[j]; order[j] = order[j - 1]; order[j - 1] = t; }
  for (int i = 0; i < n; i++) rank[order[i]] = i;
  free(order); free(key);
  f->prank = rank;
  return rank;
}

static uint64_t hash_with_params(Fn *f, Node **nodes, int count, uint64_t seed, int self_hash) {
  HS s; memset(&s, 0, sizeof s);
  uint64_t *map = calloc(f->nslots + 2, sizeof(uint64_t));
  int *rank = param_rank(f);
  for (int i = 0; i < f->nparams; i++) map[i] = T1("param", (uint64_t)rank[i]);
  s.maps[0] = map; s.nmaps = 1;
  uint64_t h = seed;
  (void)self_hash;
  for (int i = 0; i < count; i++) h = mix(h, H(&s, nodes[i], 0));
  free(map);
  return h;
}

static uint64_t fn_hash_inner(Fn *f) {
  if (f->hash_state == 2) return f->hash;
  if (f->hash_state == 1) {
    for (int i = nstack - 1; i >= 0; i--) if (stack[i] == f) { if (i < rec_low) rec_low = i; return T1("rec", (uint64_t)(nstack - 1 - i)); }
    return hs("rec?");
  }
  if (f->is_extern) { f->hash = T1("extern", hs(f->symbol)); f->hash_state = 2; return f->hash; }
  if (nstack == 256) return hs("deep");
  f->hash_state = 1;
  int me = nstack;
  int saved_low = rec_low; rec_low = 1 << 30;
  stack[nstack++] = f;
  uint64_t h = hash_with_params(f, &f->body, 1, T2("fn", (uint64_t)f->nparams, (uint64_t)f->effects), 1);
  nstack--;
  /* A function that only refers back to itself has a context-free hash and is cached.
     One inside a larger cycle is hashed relative to the cycle's entry. */
  if (rec_low >= me) { f->hash = h; f->hash_state = 2; rec_low = saved_low; }
  else { f->hash_state = 0; if (saved_low < rec_low) rec_low = saved_low; }
  return h;
}

uint64_t fn_logic_hash(Fn *f) { nstack = 0; rec_low = 1 << 30; return fn_hash_inner(f); }

uint64_t fn_spec_hash(Fn *f) {
  uint64_t h = hash_with_params(f, f->requires, f->nreq, hs("requires"), 0);
  h = mix(h, hash_with_params(f, f->ensures, f->nens, hs("ensures"), 0));
  h = mix(h, hash_with_params(f, f->examples, f->nex, hs("examples"), 0));
  return h;
}
