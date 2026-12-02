/* Logic hashes. Two spellings of the same meaning get the same hash.
   The rewrites are listed in GRAMMAR.md section 10. */
#include "ref.h"
#include <string.h>
#include <stdlib.h>

static uint64_t m64(uint64_t h, uint64_t x, uint64_t k) {
  h ^= x + k + (h << 6) + (h >> 2);
  h *= 0xff51afd7ed558ccdull; h ^= h >> 33;
  h *= 0xc4ceb9fe1a85ec53ull; h ^= h >> 29;
  return h;
}
/* two 64-bit lanes, each fed every bit of x, the high lane also fed the new low one */
static hv mix(hv h, hv x) {
  uint64_t hl = (uint64_t)h, hh = (uint64_t)(h >> 64), xl = (uint64_t)x, xh = (uint64_t)(x >> 64);
  uint64_t lo = m64(hl, xl ^ (xh << 32 | xh >> 32), 0x9e3779b97f4a7c15ull);
  uint64_t hi = m64(hh ^ lo, xh ^ (xl << 17 | xl >> 47), 0x7f4a7c159e3779b9ull);
  return (hv)hi << 64 | lo;
}
static hv hs(const char *s) {
  uint64_t a = 1469598103934665603ull, b = 0x6c62272e07bb0142ull;
  while (*s) { unsigned char c = (unsigned char)*s++; a = (a ^ c) * 1099511628211ull; b = (b ^ c) * 0x100000001b3ull; b ^= b >> 31; }
  return mix((hv)b << 64 | a, 0);
}
char *hv_hex(hv h, char out[33]) {
  static const char d[] = "0123456789abcdef";
  for (int i = 31; i >= 0; i--) { out[i] = d[(int)(h & 15)]; h >>= 4; }
  out[32] = 0; return out;
}
int hv_parse(const char *s, hv *out) {
  hv h = 0; int n = 0;
  for (; n < 32; n++, s++) {
    int v = *s >= '0' && *s <= '9' ? *s - '0' : *s >= 'a' && *s <= 'f' ? *s - 'a' + 10 : -1;
    if (v < 0) return 0;
    h = h << 4 | (hv)v;
  }
  *out = h; return 1;
}
static hv T1(const char *tag, hv a) { return mix(hs(tag), a); }
static hv T2(const char *tag, hv a, hv b) { return mix(mix(hs(tag), a), b); }
static hv T3(const char *tag, hv a, hv b, hv c) { return mix(mix(mix(hs(tag), a), b), c); }

typedef struct {
  hv *maps[64]; int nmaps;
  int loops;
  const char *home;          /* module of the function being hashed: its own laws don't apply there */
  hv *lawmap; int in_law;   /* hashing a law's left side: its names live in lawmap */
  int tag_off;               /* a law's applied parameter stands for a lambda one level in */
} HS;
static hv *CM(HS *s) { return s->in_law ? s->lawmap : s->maps[s->nmaps - 1]; }

static Fn *stack[256]; static int nstack;
static int rec_low = 1 << 30;

static hv H(HS *s, Node *n, int neg);
static hv fn_hash_inner(Fn *f);
static int *param_rank(Fn *f);

/* Round 5: user records and variants are hashed by shape. A constructor is its position in
   its type, with the type's constructor count and its own field count; a field is its
   position in its record. The names never reach the output of a program (they appear only
   in failure reports), so leaving them out keeps "same hash, same behaviour". */
int is_std_module(const char *s);
/* Types a standard module declares (text.Order, text.Split) and the prelude's keep their
   names: every program means the same thing by them. */
static int user_type(TypeDecl *td) {
  return td && !td->prelude && !(td->module && is_std_module(td->module));
}
static hv cname(Ctor *c, const char *name) {
  if (!c || !user_type(c->owner)) return hs(name);
  return T3("uctor", (hv)c->index, (hv)c->owner->nctors, (hv)c->nfields);
}
static hv fname(Ctor *c, int idx, const char *name) {
  return (c && idx >= 0 && user_type(c->owner)) ? T1("fidx", (hv)idx) : hs(name);
}
/* the one record that has every field set in a 'with' update, or NULL */
static Ctor *update_record(Node *n) {
  Ctor *found = NULL;
  for (int t = 0; t < prog.ntypes; t++) {
    TypeDecl *td = prog.types[t];
    if (!td->is_record) continue;
    Ctor *c = td->ctors[0]; int ok = 1;
    for (int i = 1; i < n->nkids && ok; i++) {
      int hit = 0;
      for (int k = 0; k < c->nfields; k++) if (c->fnames[k] == n->kids[i]->name) hit = 1;
      ok = hit;
    }
    if (ok) { if (found) return NULL; found = c; }
  }
  return found;
}
static int field_pos(Ctor *c, const char *name) {
  if (c) for (int k = 0; k < c->nfields; k++) if (c->fnames[k] == name) return k;
  return -1;
}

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

/* A primitive is named by its qualified name; anything else by its logic hash. A law that
   says one function's call is another's (par_map(xs, f) is map(xs, f)) names the other. */
static Fn *alias_of(Fn *f) {
  for (int i = 0; i < prog.nlaws; i++) {
    Fn *law = prog.laws[i];
    if (!law->body || law->body->kind != N_BIN || law->body->ival != OP_EQ) continue;
    Node *a = law_lhs(law), *b = law_rhs(law);
    if (a->kind != N_CALL || b->kind != N_CALL || a->nkids != b->nkids || b->kids[0]->fn != f || a->kids[0]->fn == f || !a->kids[0]->fn) continue;
    if (b->kids[0]->kind == N_VAR && b->kids[0]->slot >= 0) continue;
    if (a->kids[0]->kind == N_VAR && a->kids[0]->slot >= 0) continue;
    int ok = b->nkids - 1 == law->nparams;
    for (int k = 1; k < b->nkids && ok; k++) {
      Node *x = a->kids[k], *y = b->kids[k];
      ok = x->kind == N_VAR && y->kind == N_VAR && !x->fn && !y->fn && x->depth == 0 && y->depth == 0 && x->slot == k - 1 && y->slot == k - 1;
    }
    if (ok) return a->kids[0]->fn;
  }
  return NULL;
}
static const char *qname(Fn *f) { return f->module || !prog.module ? f->name : qualify(prog.module, f->name); }
static hv ref_hash(Fn *f) {
  for (int k = 0; k < 4; k++) { Fn *g = alias_of(f); if (!g) break; f = g; }
  if (f->is_extern && f->symbol) {
    if (!f->prim) { int bi = find_primitive(f->symbol); f->prim = bi >= 0 ? bi + 1 : -1; }
    if (f->prim > 0) return T1("builtin", hs(qname(f)));
  }
  return T1("fnref", fn_hash_inner(f));
}

/* Laws: code shaped like a law's right side hashes as its left side. */
static hv applied_hash(HS *s, LawBind *b, int m) {
  Node *e = b->node[m];
  int nb = b->nb[m];
  if (e->kind == N_CALL && e->nkids - 1 == nb) {   /* eta, as for a lambda */
    int ok = 1;
    for (int j = 0; j < nb; j++) { Node *a = e->kids[j + 1]; if (!(a->kind == N_VAR && !a->fn && a->depth == 0 && a->slot == b->bslot[m][j])) ok = 0; }
    Node *callee = e->kids[0];
    if (ok && callee->fn && !callee->is_const && (callee->kind == N_QNAME || callee->kind == N_VAR)) return ref_hash(callee->fn);
  }
  hv *map = CM(s), keep[4];
  for (int j = 0; j < nb; j++) if (b->bslot[m][j] >= 0) { keep[j] = map[b->bslot[m][j]]; map[b->bslot[m][j]] = T2("lparam", (hv)(s->nmaps + s->tag_off), (hv)j); }
  s->tag_off++;
  hv h = T2("lambda", (hv)nb, H(s, e, 0));
  s->tag_off--;
  for (int j = 0; j < nb; j++) if (b->bslot[m][j] >= 0) map[b->bslot[m][j]] = keep[j];
  return h;
}
static Fn *law_bind_hashes(HS *s, Node *n, hv *vals) {
  if (s->in_law || !prog.nlaws) return NULL;
  LawBind b;
  Fn *law = law_match(n, s->home, 0, &b);
  if (!law) return NULL;
  for (int i = 0; i < law->nparams && i < 16; i++)
    vals[i] = !b.node[i] ? 0 : b.miller[i] ? applied_hash(s, &b, i) : H(s, b.node[i], 0);
  return law;
}
typedef struct Cat Cat;
static void cat_add(HS *s, Cat *c, Node *p);
static hv law_apply(HS *s, Fn *law, hv *vals, Cat *c) {
  hv *m = calloc(law->nslots + 2, sizeof(hv));
  for (int i = 0; i < law->nparams && i < 16; i++) m[i] = vals[i];
  hv *save = s->lawmap; int save_in = s->in_law;
  s->lawmap = m; s->in_law = 1;
  hv h = 0;
  if (c) cat_add(s, c, law_lhs(law)); else h = H(s, law_lhs(law), 0);
  s->lawmap = save; s->in_law = save_in;
  free(m);
  return h;
}

/* Concatenation: flatten ++ chains and interpolations into parts. */
struct Cat { hv parts[256]; int n; char lit[4096]; size_t litn; int has_lit; Node *lists[64]; int nlists; };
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
    hv h = 0;
    for (int i = 0; i < p->nkids; i++) h = mix(h, H(s, p->kids[i], 0));
    c->parts[c->n++] = T2("items", (hv)p->nkids, h);
    return;
  }
  hv vals[16];
  Fn *law = law_bind_hashes(s, p, vals);
  if (law) {   /* a law whose left side is text joins this text: to_text(n) is "{n}" */
    Node *a = law_lhs(law);
    if (a->kind == N_INTERP || (a->kind == N_BIN && a->ival == OP_CAT)) { law_apply(s, law, vals, c); return; }
    c->parts[c->n++] = T1("show", law_apply(s, law, vals, NULL));
    return;
  }
  c->parts[c->n++] = T1("show", H(s, p, 0));
}
static hv cat_hash(HS *s, Node *n) {
  Cat *c = calloc(1, sizeof(Cat));
  cat_add(s, c, n);
  cat_flush(c);
  /* merge adjacent list-literal parts */
  hv h = hs("concat");
  for (int i = 0; i < c->n; i++) h = mix(h, c->parts[i]);
  if (c->n == 1) h = c->parts[0];
  free(c);
  return h;
}

static hv pat_hash(HS *s, Node *p, hv subject) {
  switch (p->kind) {
  case P_WILD: return hs("any");
  case P_BIND: if (p->slot >= 0) CM(s)[p->slot] = subject; return hs("any");
  case P_INT: return T1("pint", (hv)p->ival);
  case P_TEXT: return T1("ptext", hs(p->name));
  case P_BOOL: return T1("pbool", (hv)p->ival);
  case P_CTOR: {
    hv h = T1("pctor", cname(p->ctor, p->name));
    for (int i = 0; i < p->nkids; i++) h = mix(h, pat_hash(s, p->kids[i], T3("proj", subject, cname(p->ctor, p->name), (hv)i)));
    return h;
  }
  case P_LIST: {
    hv h = T2("plist", (hv)p->nkids, p->name2 != NULL);
    for (int i = 0; i < p->nkids; i++) h = mix(h, pat_hash(s, p->kids[i], T2("at", subject, (hv)i)));
    if (p->name2 && p->slot2 >= 0) CM(s)[p->slot2] = T2("from", subject, (hv)p->nkids);
    return h;
  }
  default: return 0;
  }
}

static int cmp_u64(const void *a, const void *b) { hv x = *(const hv *)a, y = *(const hv *)b; return x < y ? -1 : x > y; }

static hv if_hash(hv cpos, hv cneg, hv a, hv b) {
  /* if c then a else b == if not c then b else a: pick the smaller condition hash */
  return cpos < cneg ? T3("if", cpos, a, b) : T3("if", cneg, b, a);
}

static hv match_hash(HS *s, Node *n) {
  Node *subj = n->kids[0];
  /* match over Bool with both literals is an if */
  if (n->nkids == 3 && n->kids[1]->kids[0]->kind == P_BOOL && n->kids[2]->kids[0]->kind == P_BOOL) {
    Node *t = n->kids[1]->kids[0]->ival ? n->kids[1] : n->kids[2];
    Node *f = n->kids[1]->kids[0]->ival ? n->kids[2] : n->kids[1];
    return if_hash(H(s, subj, 0), H(s, subj, 1), H(s, t->kids[1], 0), H(s, f->kids[1], 0));
  }
  hv sh = H(s, subj, 0);
  int nc = n->nkids - 1;
  hv *cases = malloc(sizeof(hv) * nc);
  int sortable = 1;
  for (int i = 0; i < nc; i++) {
    Node *c = n->kids[i + 1];
    Node *p = c->kids[0];
    if (p->kind != P_CTOR) sortable = 0;
    for (int j = 0; j < i; j++) if (n->kids[j + 1]->kids[0]->kind == P_CTOR && p->kind == P_CTOR && n->kids[j + 1]->kids[0]->name == p->name) sortable = 0;
    hv ph = pat_hash(s, p, sh);
    cases[i] = T2("case", ph, H(s, c->kids[1], 0));
  }
  if (sortable) qsort(cases, nc, sizeof(hv), cmp_u64);
  hv h = T1("match", sh);
  for (int i = 0; i < nc; i++) h = mix(h, cases[i]);
  free(cases);
  return h;
}

static hv block_hash(HS *s, Node *n) {
  hv items = hs("do"); int nitems = 0;
  hv *map = CM(s);
  for (int i = 0; i < n->nkids; i++) {
    Node *st = n->kids[i];
    int last = i == n->nkids - 1;
    if (st->kind == N_LET) {
      hv v = H(s, st->kids[0], 0);
      if (st->ival) {                         /* try: an exit point in the sequence */
        hv it = T1("try", v);
        items = mix(items, it); nitems++;
        if (st->slot >= 0) map[st->slot] = T2("unwrap", it, (hv)nitems);
      } else if (st->kids[0]->effectful) {    /* an effect happens here, in order */
        hv it = T1("eff", v);
        items = mix(items, it); nitems++;
        if (st->slot >= 0) map[st->slot] = T2("ret", it, (hv)nitems);
        else items = mix(items, hs("drop"));
      } else if (!node_total(st->kids[0])) {  /* rule S2: it runs here, and may fail here */
        hv it = T1("pure", v);
        items = mix(items, it); nitems++;
        if (st->slot >= 0) map[st->slot] = T2("ret", it, (hv)nitems);
        else items = mix(items, hs("drop"));
      } else if (st->slot >= 0) {
        map[st->slot] = v;                    /* a let that can't fail is just a name for its node */
      }
      continue;
    }
    hv v = H(s, st, 0);
    if (last) return nitems ? mix(items, T1("value", v)) : v;
    items = mix(items, T1("stmt", v)); nitems++;
  }
  return items;
}

static hv lambda_hash(HS *s, Node *n) {
  Fn *f = n->fn;
  Node *b = f->body;
  /* eta: fn (x) -> T = g(x) is g */
  if (b->kind == N_CALL && b->nkids - 1 == f->nparams) {
    int ok = 1;
    for (int i = 0; i < f->nparams; i++) { Node *a = b->kids[i + 1]; if (!(a->kind == N_VAR && a->depth == 0 && a->slot == i)) ok = 0; }
    Node *callee = b->kids[0];
    if (ok && callee->fn && (callee->kind == N_QNAME || (callee->kind == N_VAR && !callee->is_const))) return ref_hash(callee->fn);
  }
  if (s->nmaps == 64) return 0;
  hv *map = calloc(f->nslots + 2, sizeof(hv));
  for (int i = 0; i < f->nparams; i++) map[i] = T2("lparam", (hv)(s->nmaps + s->tag_off), (hv)i);
  s->maps[s->nmaps++] = map;
  hv h = T2("lambda", (hv)f->nparams, H(s, b, 0));
  s->nmaps--;
  free(map);
  return h;
}

static hv builtin_name_hash(Node *q) {
  if (q->fn) return ref_hash(q->fn);
  char buf[128]; snprintf(buf, sizeof buf, "%s.%s", q->name, q->name2);
  return T1("builtin", hs(buf));
}

static hv H(HS *s, Node *n, int neg) {
  if (!n) return hs("none");
  switch (n->kind) {
  case N_NOT: return H(s, n->kids[0], !neg);
  case N_IS: return T2(neg ? "is_not" : "is", hs(n->name), H(s, n->kids[0], 0));
  case N_BOOL: return T1("bool", (hv)(n->ival ^ neg));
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
      hv ha = H(s, a, 0), hb = H(s, b, 0);
      if (op == OP_GT) { op = OP_LT; hv t = ha; ha = hb; hb = t; }
      else if (op == OP_GE) { op = OP_LE; hv t = ha; ha = hb; hb = t; }
      if ((op == OP_EQ || op == OP_NE) && ha > hb) { hv t = ha; ha = hb; hb = t; }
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
      hv ha = H(s, a, 0), hk = T1("int", (hv)(-b->ival));
      return T3("+", ha < hk ? ha : hk, ha < hk ? hk : ha, 0);
    }
    hv ha = H(s, a, 0), hb = H(s, b, 0);
    if ((op == OP_ADD || op == OP_MUL) && ha > hb) { hv t = ha; ha = hb; hb = t; }
    return T3(opname(op), ha, hb, 0);
  }
  default: break;
  }
  if (neg) return T1("not", H(s, n, 0));
  if (!s->in_law && prog.nlaws && n->kind != N_VAR && n->kind != N_INT && n->kind != N_TEXT) {
    hv vals[16];
    Fn *law = law_bind_hashes(s, n, vals);
    if (law) return law_apply(s, law, vals, NULL);
  }
  switch (n->kind) {
  case N_INT: return T1("int", (hv)n->ival);
  case N_TEXT: return T1("lit", hs(n->name));
  case N_INTERP: return cat_hash(s, n);
  case N_UNIT: return hs("unit");
  case N_RESULT: return hs("result");
  case N_VAR:
    if (n->slot >= 0 && s->in_law && n->depth == 0) return s->lawmap[n->slot];
    if (n->slot >= 0) {
      int lvl = s->nmaps - 1 - n->depth;
      if (lvl < 0) return 0;
      return s->maps[lvl][n->slot];
    }
    if (n->is_const) return T1("const", fn_hash_inner(n->fn));
    return ref_hash(n->fn);
  case N_QNAME: return builtin_name_hash(n);
  case N_NEG: {
    Node *x = n->kids[0];
    if (x->kind == N_NEG) return H(s, x->kids[0], 0);
    if (x->kind == N_INT) return T1("int", (hv)(-x->ival));
    return T1("neg", H(s, x, 0));
  }
  case N_CTOR: case N_RECORD: {
    hv h = T1("ctor", cname(n->ctor, n->name));
    for (int i = 0; i < n->nkids; i++) h = mix(h, H(s, n->kind == N_RECORD ? n->kids[i]->kids[0] : n->kids[i], 0));
    return h;
  }
  case N_LIST: {
    hv h = 0;
    for (int i = 0; i < n->nkids; i++) h = mix(h, H(s, n->kids[i], 0));
    return T2("items", (hv)n->nkids, h);
  }
  case N_FIELD: return T2("field", H(s, n->kids[0], 0), fname(n->ctor, n->field_index, n->name));
  case N_UPDATE: {
    hv f[64]; int k = 0;
    Ctor *rc = n->ctor ? n->ctor : update_record(n);   /* rule S13 found the record */
    for (int i = 1; i < n->nkids && k < 64; i++) f[k++] = T2("set", fname(rc, field_pos(rc, n->kids[i]->name), n->kids[i]->name), H(s, n->kids[i]->kids[0], 0));
    qsort(f, k, sizeof(hv), cmp_u64);
    hv h = T1("with", H(s, n->kids[0], 0));
    for (int i = 0; i < k; i++) h = mix(h, f[i]);
    return h;
  }
  case N_CALL: {
    Node *callee = n->kids[0];
    Fn *cf = callee->kind == N_QNAME ? callee->fn : n->fn;
    hv h = cf ? ref_hash(cf) : H(s, callee, 0);
    h = T1("call", h);
    if (cf && cf->nparams == n->nkids - 1 && n->nkids - 1 <= 64) {
      int *rank = param_rank(cf);
      hv args[64];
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
    hv src = H(s, n->kids[0], 0);
    hv init = n->kids[1] ? H(s, n->kids[1], 0) : hs("each");
    int d = s->loops++;
    hv *map = CM(s);
    if (n->slot >= 0) map[n->slot] = T1("loopvar", (hv)d);
    if (n->slot2 >= 0) map[n->slot2] = T1("acc", (hv)d);
    hv body = H(s, n->kids[2], 0);
    s->loops--;
    return T3("for", src, init, body);
  }
  case N_LAMBDA: return lambda_hash(s, n);
  case N_RANGE: return T3(n->ival ? "range=" : "range<", H(s, n->kids[0], 0), H(s, n->kids[1], 0), 0);
  default: return T1("node", (hv)n->kind);
  }
}

/* Round 4: parameter order is not part of the hash. Parameters are put in a
   canonical order by type (a stable sort, so two parameters of the same type keep
   the order they were written in, because swapping those can change meaning), and
   every call hashes its arguments in that same order. format_line(show, c, w, name)
   and format_line(c, show, w, name) are then one program. Externs keep C's order. */
static hv type_key(Type *t) {
  if (!t) return 0;
  hv h;
  TypeDecl *td = t->kind == TY_NAMED ? find_type(t->name) : NULL;
  if (t->kind == TY_FN) h = T1("tfn", (hv)t->effects);
  else if (td && user_type(td)) {   /* shape: constructor and field counts, not names */
    h = T2("shape", (hv)td->is_record, (hv)td->nctors);
    for (int i = 0; i < td->nctors; i++) h = mix(h, (hv)td->ctors[i]->nfields);
  } else h = hs(t->name);
  for (int i = 0; i < t->nargs; i++) h = mix(h, type_key(t->args[i]));
  if (t->ret) h = mix(h, type_key(t->ret));
  return h;
}
static int *param_rank(Fn *f) {
  if (f->prank) return f->prank;
  int n = f->nparams;
  int *order = malloc(sizeof(int) * (n ? n : 1)), *rank = malloc(sizeof(int) * (n ? n : 1));
  hv *key = malloc(sizeof(hv) * (n ? n : 1));
  for (int i = 0; i < n; i++) { order[i] = i; key[i] = f->is_extern || f->is_lambda ? (hv)i : type_key(f->ptypes[i]); }
  for (int i = 1; i < n; i++)   /* insertion sort: stable */
    for (int j = i; j > 0 && key[order[j - 1]] > key[order[j]]; j--) { int t = order[j]; order[j] = order[j - 1]; order[j - 1] = t; }
  for (int i = 0; i < n; i++) rank[order[i]] = i;
  free(order); free(key);
  f->prank = rank;
  return rank;
}

static hv hash_with_params(Fn *f, Node **nodes, int count, hv seed, int self_hash) {
  HS s; memset(&s, 0, sizeof s);
  hv *map = calloc(f->nslots + 2, sizeof(hv));
  int *rank = param_rank(f);
  for (int i = 0; i < f->nparams; i++) map[i] = T1("param", (hv)rank[i]);
  s.maps[0] = map; s.nmaps = 1;
  s.home = f->module ? f->module : prog.module;
  hv h = seed;
  (void)self_hash;
  for (int i = 0; i < count; i++) h = mix(h, H(&s, nodes[i], 0));
  free(map);
  return h;
}

static hv fn_hash_inner(Fn *f) {
  if (f->hash_state == 2) return f->hash;
  if (f->hash_state == 1) {
    for (int i = nstack - 1; i >= 0; i--) if (stack[i] == f) { if (i < rec_low) rec_low = i; return T1("rec", (hv)(nstack - 1 - i)); }
    return hs("rec?");
  }
  if (f->is_extern) { f->hash = T1("extern", hs(f->symbol)); f->hash_state = 2; return f->hash; }
  if (nstack == 256) return hs("deep");
  f->hash_state = 1;
  int me = nstack;
  int saved_low = rec_low; rec_low = 1 << 30;
  stack[nstack++] = f;
  hv h = hash_with_params(f, &f->body, 1, T2("fn", (hv)f->nparams, (hv)f->effects), 1);
  nstack--;
  /* A function that only refers back to itself has a context-free hash and is cached.
     One inside a larger cycle is hashed relative to the cycle's entry. */
  if (rec_low >= me) { f->hash = h; f->hash_state = 2; rec_low = saved_low; }
  else { f->hash_state = 0; if (saved_low < rec_low) rec_low = saved_low; }
  return h;
}

hv fn_logic_hash(Fn *f) { nstack = 0; rec_low = 1 << 30; return fn_hash_inner(f); }

hv measure_hash(Fn *f, Node *m) { return hash_with_params(f, &m, 1, hs("decreases"), 0); }

hv fn_spec_hash(Fn *f) {
  hv h = hash_with_params(f, f->requires, f->nreq, hs("requires"), 0);
  h = mix(h, hash_with_params(f, f->ensures, f->nens, hs("ensures"), 0));
  h = mix(h, hash_with_params(f, f->examples, f->nex, hs("examples"), 0));
  if (f->decreases) h = mix(h, hash_with_params(f, &f->decreases, 1, hs("decreases"), 0));   /* rule S19 */
  return h;
}

/* Rule S15: the contracts a run can check. Every function the target can reach, through its
   body or through a contract, gives the hash of its requires and ensures, tied to its own
   logic hash; the set is sorted, so it doesn't depend on the order functions are reached. */
typedef struct { Fn **v; int n, cap; } FnSet;
static int fnset_add(FnSet *s, Fn *f) {
  for (int i = 0; i < s->n; i++) if (s->v[i] == f) return 0;
  if (s->n == s->cap) { s->cap = s->cap * 2 + 32; s->v = realloc(s->v, sizeof(Fn *) * s->cap); }
  s->v[s->n++] = f; return 1;
}
static void reach_fn(FnSet *s, Fn *f);
static void reach_node(FnSet *s, Node *n) {
  if (!n) return;
  if (n->fn) reach_fn(s, n->fn);
  for (int i = 0; i < n->nkids; i++) reach_node(s, n->kids[i]);
}
static void reach_fn(FnSet *s, Fn *f) {
  if (!f || f->is_extern || !fnset_add(s, f)) return;
  reach_node(s, f->body);
  for (int i = 0; i < f->nreq; i++) reach_node(s, f->requires[i]);
  for (int i = 0; i < f->nens; i++) reach_node(s, f->ensures[i]);
  if (f->decreases) reach_node(s, f->decreases);
}
hv fn_contract_hash(Fn *root) {
  FnSet s = {0};
  reach_fn(&s, root);
  hv *h = malloc(sizeof(hv) * (s.n + 1)); int k = 0;
  for (int i = 0; i < s.n; i++) {
    Fn *f = s.v[i];
    if (!f->nreq && !f->nens && !f->decreases) continue;
    hv c = mix(hash_with_params(f, f->requires, f->nreq, hs("requires"), 0),
                     hash_with_params(f, f->ensures, f->nens, hs("ensures"), 0));
    if (f->decreases) c = mix(c, hash_with_params(f, &f->decreases, 1, hs("decreases"), 0));   /* rule S19: it can stop a run too */
    h[k++] = T2("contract", fn_logic_hash(f), c);
  }
  qsort(h, k, sizeof(hv), cmp_u64);
  hv r = T1("contracts", (hv)k);
  for (int i = 0; i < k; i++) r = mix(r, h[i]);
  free(h); free(s.v);
  return r;
}
