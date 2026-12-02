/* Parser for the round-1 grammar. Rejects forms with two readings. */
#include "ref.h"
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>

Program prog;
static const char *cur_file = "?";
const char *cur_module = NULL;
void set_cur_file(const char *file) { cur_file = file; }
const char *qualify(const char *module, const char *name) {
  if (!module) return name;
  char buf[512]; snprintf(buf, sizeof buf, "%s.%s", module, name);
  return in(buf);
}
Module *find_module(const char *path) {
  for (int i = 0; i < prog.nmods; i++) if (prog.mods[i]->path == path) return prog.mods[i];
  return NULL;
}
Module *add_module(const char *path) {
  Module *m = find_module(path);
  if (m) return m;
  if (prog.nmods == 64) die("too many modules");
  m = xalloc(sizeof(Module));
  m->path = path;
  prog.mods[prog.nmods++] = m;
  return m;
}
static Module *this_module(void) { return cur_module ? find_module(cur_module) : prog.mods[0]; }

void error_at(int line, int col, const char *fmt, ...) {
  va_list ap; va_start(ap, fmt);
  fprintf(stderr, "%s:%d:%d: error: ", cur_file, line, col);
  vfprintf(stderr, fmt, ap);
  fprintf(stderr, "\n");
  va_end(ap);
  prog.errors++;
  if (prog.errors > 20) exit(1);
}
void warn_at(int line, int col, const char *fmt, ...) {
  va_list ap; va_start(ap, fmt);
  fprintf(stderr, "%s:%d:%d: warning: ", cur_file, line, col);
  vfprintf(stderr, fmt, ap);
  fprintf(stderr, "\n");
  va_end(ap);
  prog.warnings++;
}

typedef struct { Tok *t; int n, i; const char *src; int in_ensures; int in_fn; } Parser;
static Parser *P;

#define TOK (P->t[P->i])
#define NEXT (P->t[P->i + 1 < P->n ? P->i + 1 : P->i])

__attribute__((noreturn)) static void fatal(Tok t, const char *fmt, ...) {
  va_list ap; va_start(ap, fmt);
  fprintf(stderr, "%s:%d:%d: error: ", cur_file, t.line, t.col);
  vfprintf(stderr, fmt, ap);
  fprintf(stderr, "\n");
  va_end(ap);
  exit(1);
}

static int is(const char *s) { return (TOK.k == TK_SYM || TOK.k == TK_KW) && TOK.s == in(s); }
static int is_nl(void) { return TOK.k == TK_NL; }
static void skipnl(void) { while (TOK.k == TK_NL) P->i++; }
static Tok adv(void) { Tok t = TOK; if (P->i < P->n - 1) P->i++; return t; }
static const char *show(Tok t) {
  if (t.k == TK_NL) return "a line break";
  if (t.k == TK_EOF) return "the end of the file";
  if (t.k == TK_TEXT) return "a text literal";
  return t.s;
}
static Tok expect(const char *s) {
  if (!is(s)) fatal(TOK, "expected '%s' but found %s", s, show(TOK));
  return adv();
}
static int accept_tok(const char *s) { if (is(s)) { adv(); return 1; } return 0; }
static const char *expect_lid(const char *what) {
  if (TOK.k != TK_LID) fatal(TOK, "expected %s (a lower_snake_case name) but found %s", what, show(TOK));
  return adv().s;
}
static const char *expect_uid(const char *what) {
  if (TOK.k != TK_UID) fatal(TOK, "expected %s (an UpperCamelCase name) but found %s", what, show(TOK));
  return adv().s;
}

/* Binary operators may continue an expression onto the next line. */
static int peek_op(const char *op) {
  if (is(op)) return 1;
  if (TOK.k == TK_NL) {
    Tok n = NEXT;
    if ((n.k == TK_SYM || n.k == TK_KW) && n.s == in(op)) { P->i++; return 1; }
  }
  return 0;
}

static Node *mk(NodeKind k, Tok t) {
  Node *n = xalloc(sizeof(Node));
  n->kind = k; n->line = t.line; n->col = t.col; n->off = t.off; n->end = t.end;
  n->src = P->src; n->depth = -1; n->slot = -1; n->slot2 = -1; n->bi = -1; n->field_index = -1;
  return n;
}
static void finish(Node *n) { int j = P->i - 1; if (j >= 0) n->end = P->t[j].end; }

typedef struct { Node **v; int n, cap; } NodeVec;
static void nv_push(NodeVec *v, Node *x) {
  if (v->n == v->cap) { v->cap = v->cap ? v->cap * 2 : 4; Node **nv = xalloc(sizeof(Node *) * v->cap); if (v->n) memcpy(nv, v->v, sizeof(Node *) * v->n); v->v = nv; }
  v->v[v->n++] = x;
}
static void set_kids(Node *n, NodeVec *v) { n->kids = v->v; n->nkids = v->n; }

const char *node_src(Node *n) {
  if (!n->src || n->end <= n->off) return "?";
  return xstrndup(n->src + n->off, n->end - n->off);
}

/* ---------- types ---------- */
Type *mk_type(const char *name) { Type *t = xalloc(sizeof(Type)); t->kind = TY_NAMED; t->name = in(name); return t; }

static unsigned parse_effect_list(int in_type);
static int type_wrapped;   /* the type being parsed sits directly inside ( ) */
static Type *parse_type(void) {
  int wrapped = type_wrapped; type_wrapped = 0;
  if (is("(")) {
    adv();
    type_wrapped = 1;
    Type *inner = parse_type();
    expect(")");
    if (inner->kind != TY_FN || !inner->effects) fatal(TOK, "parentheses around a type are only for a function type with 'uses'");
    inner->parens = 1;
    return inner;
  }
  Type *t = xalloc(sizeof(Type));
  if (is("fn")) {
    adv(); expect("(");
    Type *args[16]; int n = 0;
    skipnl();
    while (!is(")")) {
      if (n == 16) fatal(TOK, "too many parameters");
      args[n++] = parse_type(); skipnl();
      if (!accept_tok(",")) break;
      skipnl();
    }
    expect(")"); expect("->");
    t->kind = TY_FN; t->ret = parse_type();
    t->args = xalloc(sizeof(Type *) * (n ? n : 1)); memcpy(t->args, args, sizeof(Type *) * n); t->nargs = n;
    if (is("uses")) {
      adv(); t->effects = parse_effect_list(1);
      /* 'fn(Int) -> Int uses console, x: Int' and 'fn() -> fn() -> T uses net'
         each read two ways, so a function type with uses is parenthesized there. */
      if (!wrapped && (is(",") || is(")"))) fatal(TOK, "write a function type with 'uses' inside a list in parentheses: (fn(...) -> ... uses ...)");
    }
    if (t->ret->kind == TY_FN && t->ret->effects && !t->ret->parens)
      fatal(TOK, "a function type that returns a function with 'uses' writes the inner one in parentheses");
    return t;
  }
  t->kind = TY_NAMED;
  if (TOK.k == TK_LID && NEXT.k == TK_SYM && NEXT.s == in(".")) {   /* net.Conn: a type another module declares */
    t->qual = adv().s; adv();
  }
  t->name = expect_uid("a type name");
  if (is("[")) {
    adv();
    Type *args[8]; int n = 0;
    while (!is("]")) { if (n == 8) fatal(TOK, "too many type arguments"); args[n++] = parse_type(); if (!accept_tok(",")) break; }
    expect("]");
    t->args = xalloc(sizeof(Type *) * n); memcpy(t->args, args, sizeof(Type *) * n); t->nargs = n;
  }
  return t;
}

static unsigned parse_effect_list(int in_type) {
  unsigned e = 0;
  for (;;) {
    Tok t = TOK;
    const char *name = expect_lid("an effect name");
    unsigned b = effect_bit(name);
    if (!b) fatal(t, "too many effects in one program (32 at most)");
    if (e & b) fatal(t, "effect '%s' is listed twice", name);
    e |= b;
    if (!is(",")) break;
    /* In a function type inside a parameter list, "uses console, x: Int" must not swallow x. */
    if (in_type && NEXT.k == TK_LID && P->t[P->i + 2].k == TK_SYM && P->t[P->i + 2].s == in(":")) break;
    if (in_type && NEXT.k != TK_LID) break;
    adv();
  }
  return e;
}

/* ---------- expressions ---------- */
static Node *parse_expr(void);
static Node *parse_postfix(void);
static Node *parse_pattern(void);
static Node *parse_block_body(Tok start);

static Node *parse_text_lit(Tok t);

static int is_arith(Node *n) { return n->kind == N_BIN && !n->paren && (n->ival == OP_ADD || n->ival == OP_SUB || n->ival == OP_MUL); }
static void no_bare_not(Node *n, const char *op) {
  if (n->kind == N_NOT && !n->paren)
    error_at(n->line, n->col, "'not' applies to one atom, so 'not a %s b' has two readings; write 'not (a %s b)' or '(not a) %s b'", op, op, op);
}

static Node *parse_primary(void) {
  const char *qual = NULL;
  Tok t = TOK;
  Node *n;
  switch (t.k) {
  case TK_INT: adv(); n = mk(N_INT, t); n->ival = t.i; return n;
  case TK_TEXT: adv(); return parse_text_lit(t);
  case TK_LID:
    adv();
    if (t.s == in("_")) fatal(t, "'_' is only a pattern; it can't be used as a value");
    if (is(".") && NEXT.k == TK_UID && is_module_name(t.s)) {   /* text.Less, text.Split { ... } */
      adv(); qual = t.s;
      Tok u = adv(); u.line = t.line; u.col = t.col; u.off = t.off; t = u;
      goto ctor;
    }
    n = mk(N_VAR, t); n->name = t.s; finish(n); return n;
  case TK_UID: {
    adv();
  ctor:
    if (is("{")) {
      adv();
      n = mk(N_RECORD, t); n->name = t.s; n->qual = qual;
      NodeVec v = {0};
      skipnl();
      while (!is("}")) {
        Tok ft = TOK;
        Node *fi = mk(N_FIELDINIT, ft);
        fi->name = expect_lid("a field name");
        expect(":"); skipnl();
        nv_push(&v, fi);
        fi->kids = xalloc(sizeof(Node *)); fi->kids[0] = parse_expr(); fi->nkids = 1;
        finish(fi);
        skipnl();
        if (!accept_tok(",")) break;
        skipnl();
      }
      expect("}");
      set_kids(n, &v); finish(n); return n;
    }
    n = mk(N_CTOR, t); n->name = t.s; n->qual = qual;
    if (is("(")) {
      adv();
      NodeVec v = {0};
      skipnl();
      while (!is(")")) { nv_push(&v, parse_expr()); skipnl(); if (!accept_tok(",")) break; skipnl(); }
      expect(")");
      set_kids(n, &v);
    }
    finish(n); return n;
  }
  case TK_KW:
    if (t.s == in("true") || t.s == in("false")) { adv(); n = mk(N_BOOL, t); n->ival = t.s == in("true"); return n; }
    if (t.s == in("result")) {
      adv();
      if (!P->in_ensures) error_at(t.line, t.col, "'result' only exists inside an 'ensures' clause");
      n = mk(N_RESULT, t); finish(n); return n;
    }
    if (t.s == in("try"))
      fatal(t, "'try' only appears as 'let name = try call(...)', so every early exit starts a line");
    if (t.s == in("if") || t.s == in("match") || t.s == in("for") || t.s == in("do") || t.s == in("fn"))
      fatal(t, "'%s' starts an expression that must be in parentheses here, so where it ends has one reading", t.s);
    fatal(t, "unexpected '%s'", t.s);
  case TK_SYM:
    if (t.s == in("(")) {
      adv(); skipnl();
      if (is(")")) { adv(); n = mk(N_UNIT, t); finish(n); return n; }
      n = parse_expr(); skipnl(); expect(")");
      n->paren = 1; return n;
    }
    if (t.s == in("[")) {
      adv();
      n = mk(N_LIST, t);
      NodeVec v = {0};
      skipnl();
      while (!is("]")) {
        if (is("..")) fatal(TOK, "'..rest' is only a pattern; to build a list write [a] ++ rest");
        nv_push(&v, parse_expr()); skipnl();
        if (!accept_tok(",")) break;
        skipnl();
      }
      expect("]");
      set_kids(n, &v); finish(n); return n;
    }
    fatal(t, "expected an expression but found '%s'", t.s);
  case TK_NL: fatal(t, "expected an expression but the line ended");
  default: fatal(t, "expected an expression but found %s", show(t));
  }
  return NULL;
}

static Node *parse_postfix(void) {
  Node *n = parse_primary();
  for (;;) {
    Tok t = TOK;
    if (is("(")) {   /* same line by construction: a line break is a token */
      adv();
      Node *c = mk(N_CALL, t); c->line = n->line; c->col = n->col; c->off = n->off;
      NodeVec v = {0};
      nv_push(&v, n);
      skipnl();
      while (!is(")")) { nv_push(&v, parse_expr()); skipnl(); if (!accept_tok(",")) break; skipnl(); }
      expect(")");
      set_kids(c, &v); finish(c);
      n = c;
    } else if (is(".")) {
      adv();
      Tok ft = TOK;
      if (ft.k != TK_LID && ft.k != TK_KW) fatal(ft, "expected a field or member name after '.'");
      adv();
      if (n->kind == N_VAR && !n->paren && is_module_name(n->name)) {
        Node *q = mk(N_QNAME, t); q->line = n->line; q->col = n->col; q->off = n->off;
        q->name = n->name; q->name2 = ft.s; finish(q);
        n = q;
      } else {
        if (ft.k == TK_KW) fatal(ft, "'%s' is a keyword, not a field", ft.s);
        Node *f = mk(N_FIELD, t); f->line = n->line; f->col = n->col; f->off = n->off;
        f->name = ft.s; f->kids = xalloc(sizeof(Node *)); f->kids[0] = n; f->nkids = 1; finish(f);
        n = f;
      }
    } else if (is("with")) {
      adv(); expect("{");
      Node *u = mk(N_UPDATE, t); u->line = n->line; u->col = n->col; u->off = n->off;
      NodeVec v = {0};
      nv_push(&v, n);
      skipnl();
      while (!is("}")) {
        Tok ft = TOK;
        Node *fi = mk(N_FIELDINIT, ft);
        fi->name = expect_lid("a field name");
        expect(":"); skipnl();
        fi->kids = xalloc(sizeof(Node *)); fi->kids[0] = parse_expr(); fi->nkids = 1;
        nv_push(&v, fi);
        skipnl();
        if (!accept_tok(",")) break;
        skipnl();
      }
      expect("}");
      set_kids(u, &v); finish(u);
      n = u;
    } else break;
  }
  return n;
}

static Node *parse_unary(void) {
  Tok t = TOK;
  if (is("-")) {
    adv();
    Node *x = parse_unary();
    if (x->kind == N_INT && !x->paren) { x->ival = -x->ival; x->line = t.line; x->col = t.col; x->off = t.off; return x; }
    Node *n = mk(N_NEG, t); n->kids = xalloc(sizeof(Node *)); n->kids[0] = x; n->nkids = 1; finish(n); return n;
  }
  if (is("not")) {
    adv();
    if (is("-") || is("not")) fatal(TOK, "'not' takes one atom; put the operand in parentheses");
    Node *x = parse_postfix();
    Node *n = mk(N_NOT, t); n->kids = xalloc(sizeof(Node *)); n->kids[0] = x; n->nkids = 1; finish(n); return n;
  }
  return parse_postfix();
}

static Node *bin(int op, Tok t, Node *a, Node *b) {
  Node *n = mk(N_BIN, t);
  n->ival = op; n->line = a->line; n->col = a->col; n->off = a->off;
  n->kids = xalloc(sizeof(Node *) * 2); n->kids[0] = a; n->kids[1] = b; n->nkids = 2;
  finish(n);
  return n;
}

static Node *parse_product(void) {
  Node *a = parse_unary();
  for (;;) {
    if (peek_op("*")) {
      Tok t = adv(); skipnl();
      no_bare_not(a, "*");
      a = bin(OP_MUL, t, a, parse_unary());
    } else if (is("/") || is("%")) {
      Tok t = TOK;
      fatal(t, "'%s' has two readings on negative numbers (-7 %s 2 is %s in Python and %s in C); write %s",
            t.s, t.s, t.s == in("/") ? "-4" : "1", t.s == in("/") ? "-3" : "-1",
            t.s == in("/") ? "int.floor_div(a, b) or int.trunc_div(a, b)" : "int.floor_mod(a, b) or int.trunc_rem(a, b)");
    } else return a;
  }
}

static Node *parse_sum(void) {
  Node *a = parse_product();
  for (;;) {
    int op;
    if (peek_op("+")) op = OP_ADD; else if (peek_op("-")) op = OP_SUB; else return a;
    Tok t = adv(); skipnl();
    no_bare_not(a, op == OP_ADD ? "+" : "-");
    a = bin(op, t, a, parse_product());
  }
}

static Node *parse_concat(void) {
  Node *a = parse_sum();
  while (peek_op("++")) {
    Tok t = adv(); skipnl();
    Node *b = parse_sum();
    if (is_arith(a) || is_arith(b))
      error_at(t.line, t.col, "'++' next to arithmetic has two readings at a glance; put the arithmetic in parentheses");
    a = bin(OP_CAT, t, a, b);
  }
  return a;
}

static int cmp_op(void) {
  const char *ops[] = {"==", "!=", "<", "<=", ">", ">=", "..<", "..=", NULL};
  int codes[] = {OP_EQ, OP_NE, OP_LT, OP_LE, OP_GT, OP_GE, 100, 101};
  for (int i = 0; ops[i]; i++) if (peek_op(ops[i])) return codes[i];
  return -1;
}

static Node *parse_compare(void) {
  Node *a = parse_concat();
  if (is("is")) {
    /* e is Ctor: the one way to ask which constructor a value was built with. */
    Tok t = adv();
    no_bare_not(a, "is");
    Node *r = mk(N_IS, t); r->line = a->line; r->col = a->col; r->off = a->off;
    if (TOK.k == TK_LID && NEXT.k == TK_SYM && NEXT.s == in(".")) { r->qual = adv().s; adv(); }
    r->name = expect_uid("a constructor name after 'is'");
    if (is("(")) fatal(TOK, "'is' takes a bare constructor name; to read its fields, use match");
    r->kids = xalloc(sizeof(Node *)); r->kids[0] = a; r->nkids = 1; finish(r);
    if (cmp_op() >= 0 || is("is")) fatal(TOK, "put the 'is' test in parentheses before comparing it");
    return r;
  }
  int op = cmp_op();
  if (op < 0) return a;
  Tok t = adv(); skipnl();
  no_bare_not(a, t.s);
  Node *b = parse_concat();
  int again = cmp_op();
  if (again >= 0) {
    if (op >= 100 || again >= 100) fatal(TOK, "a range can't be compared directly; put it in parentheses");
    fatal(TOK, "comparisons don't chain; write 'a %s b and b %s c'", t.s, TOK.s);
  }
  if (op >= 100) {
    Node *r = mk(N_RANGE, t); r->ival = op == 101; r->line = a->line; r->col = a->col; r->off = a->off;
    r->kids = xalloc(sizeof(Node *) * 2); r->kids[0] = a; r->kids[1] = b; r->nkids = 2; finish(r);
    return r;
  }
  return bin(op, t, a, b);
}

static Node *parse_logic(void) {
  Node *a = parse_compare();
  int op = -1;
  for (;;) {
    int here;
    if (peek_op("and")) here = OP_AND; else if (peek_op("or")) here = OP_OR; else return a;
    Tok t = TOK;
    if (op >= 0 && here != op)
      fatal(t, "'and' and 'or' can't mix without parentheses; write '(a and b) or c' or 'a and (b or c)'");
    op = here;
    adv(); skipnl();
    a = bin(op, t, a, parse_compare());
  }
}

static Fn *new_fn(const char *name, int line) {
  Fn *f = xalloc(sizeof(Fn));
  f->name = name; f->line = line; f->src_file = cur_file; f->module = cur_module;
  return f;
}

static void parse_params(Fn *f) {
  expect("(");
  const char *names[32]; Type *types[32]; int n = 0;
  skipnl();
  while (!is(")")) {
    if (n == 32) fatal(TOK, "too many parameters");
    names[n] = expect_lid("a parameter name");
    expect(":");
    types[n] = parse_type();
    n++;
    skipnl();
    if (!accept_tok(",")) break;
    skipnl();
  }
  expect(")");
  f->nparams = n;
  f->pnames = xalloc(sizeof(char *) * (n ? n : 1)); memcpy(f->pnames, names, sizeof(char *) * n);
  f->ptypes = xalloc(sizeof(Type *) * (n ? n : 1)); memcpy(f->ptypes, types, sizeof(Type *) * n);
}

static Node *parse_lambda(void) {
  Tok t = expect("fn");
  if (!is("(")) fatal(TOK, "a function inside an expression is written 'fn (x: T) -> U = ...'");
  Fn *f = new_fn(in("lambda"), t.line);
  f->is_lambda = 1;
  parse_params(f);
  expect("->");
  f->ret = parse_type();
  if (is("uses")) { adv(); f->effects = parse_effect_list(0); }
  expect("="); skipnl();
  f->body = parse_expr();
  Node *n = mk(N_LAMBDA, t); n->fn = f; finish(n);
  prog.lambdas = realloc(prog.lambdas, sizeof(Fn *) * (prog.nlambdas + 1));
  prog.lambdas[prog.nlambdas++] = f;
  return n;
}

static Node *parse_block_body(Tok start) {
  /* after 'do': NL { stmt NL } expr NL 'end' */
  Node *blk = mk(N_DO, start);
  NodeVec v = {0};
  skipnl();
  while (!is("end")) {
    if (TOK.k == TK_EOF) fatal(start, "this block has no 'end'");
    Tok t = TOK;
    Node *s;
    if (is("let")) {
      adv();
      s = mk(N_LET, t);
      if (TOK.k == TK_LID) s->name = adv().s;
      else fatal(TOK, "expected a name after 'let'");
      if (is(":")) fatal(TOK, "a let takes its type from its value; write 'let %s = ...'", s->name);
      expect("=");
      skipnl();
      if (is("try")) { adv(); s->ival = 1; }
      s->kids = xalloc(sizeof(Node *)); s->kids[0] = parse_expr(); s->nkids = 1;
      if (s->ival && s->kids[0]->kind != N_CALL)
        error_at(t.line, t.col, "'try' takes a call that returns a Result or an Option");
      finish(s);
    } else {
      s = parse_expr();
    }
    nv_push(&v, s);
    if (is("end")) break;
    if (!is_nl()) fatal(TOK, "expected a line break after this statement but found %s", show(TOK));
    skipnl();
  }
  Tok e = expect("end");
  if (v.n == 0) fatal(e, "an empty block has no value; write ()");
  if (v.v[v.n - 1]->kind == N_LET)
    error_at(v.v[v.n - 1]->line, v.v[v.n - 1]->col, "a block ends with its value; add the value after this let");
  set_kids(blk, &v); finish(blk);
  return blk;
}

static Node *parse_expr(void) {
  Tok t = TOK;
  if (is("if")) {
    adv();
    Node *n = mk(N_IF, t);
    Node *c = parse_expr(); skipnl();
    expect("then"); skipnl();
    Node *a = parse_expr(); skipnl();
    if (!is("else")) fatal(TOK, "every 'if' needs an 'else', so it always has a value");
    adv(); skipnl();
    Node *b = parse_expr();
    n->kids = xalloc(sizeof(Node *) * 3); n->kids[0] = c; n->kids[1] = a; n->kids[2] = b; n->nkids = 3;
    finish(n); return n;
  }
  if (is("match")) {
    adv();
    Node *n = mk(N_MATCH, t);
    NodeVec v = {0};
    nv_push(&v, parse_expr());
    skipnl();
    while (is("case")) {
      Tok ct = adv();
      Node *c = mk(N_CASE, ct);
      Node *pat = parse_pattern();
      if (is("if")) fatal(TOK, "match has no guards; match on the shape, then use 'if' inside the case");
      if (is("=>") || is("->")) fatal(TOK, "a case is written 'case pattern then value'");
      expect("then"); skipnl();
      Node *body = parse_expr();
      c->kids = xalloc(sizeof(Node *) * 2); c->kids[0] = pat; c->kids[1] = body; c->nkids = 2; finish(c);
      nv_push(&v, c);
      skipnl();
    }
    if (v.n == 1) fatal(TOK, "a match needs at least one 'case'");
    expect("end");
    set_kids(n, &v); finish(n); return n;
  }
  if (is("for")) {
    adv();
    Node *n = mk(N_FOR, t);
    n->name = expect_lid("a loop variable");
    expect("in");
    Node *src = parse_expr();
    Node *init = NULL;
    skipnl();
    if (is("fold")) {
      adv();
      n->name2 = expect_lid("an accumulator name");
      expect("=");
      init = parse_expr();
      skipnl();
    }
    Tok d = expect("do");
    Node *body = parse_block_body(d);
    n->kids = xalloc(sizeof(Node *) * 3); n->kids[0] = src; n->kids[1] = init; n->kids[2] = body; n->nkids = 3;
    finish(n); return n;
  }
  if (is("do")) { adv(); return parse_block_body(t); }
  if (is("fn")) return parse_lambda();
  return parse_logic();
}

static Node *parse_pattern(void) {
  Tok t = TOK;
  Node *n;
  const char *qual = NULL;
  if (t.k == TK_LID && NEXT.k == TK_SYM && NEXT.s == in(".")) {   /* text.Less */
    adv(); adv(); qual = t.s;
    if (TOK.k != TK_UID) fatal(TOK, "expected a constructor name after '%s.' in a pattern", t.s);
    Tok u = TOK; u.line = t.line; u.col = t.col; u.off = t.off; t = u;
  }
  if (t.k == TK_LID) {
    adv();
    if (t.s == in("_")) return mk(P_WILD, t);
    n = mk(P_BIND, t); n->name = t.s; return n;
  }
  if (t.k == TK_INT || is("-")) {
    int neg = 0;
    if (is("-")) { adv(); neg = 1; }
    Tok it = TOK;
    if (it.k != TK_INT) fatal(it, "expected a number after '-' in a pattern");
    adv();
    n = mk(P_INT, t); n->ival = neg ? -it.i : it.i; return n;
  }
  if (t.k == TK_TEXT) { adv(); Node *tx = parse_text_lit(t); if (tx->kind != N_TEXT) fatal(t, "a text pattern can't have holes"); n = mk(P_TEXT, t); n->name = tx->name; return n; }
  if (is("true") || is("false")) { adv(); n = mk(P_BOOL, t); n->ival = t.s == in("true"); return n; }
  if (t.k == TK_UID) {
    adv();
    n = mk(P_CTOR, t); n->name = t.s; n->qual = qual;
    if (is("(")) {
      adv();
      NodeVec v = {0};
      while (!is(")")) { nv_push(&v, parse_pattern()); if (!accept_tok(",")) break; }
      expect(")");
      set_kids(n, &v);
    }
    if (is("{")) fatal(TOK, "records are matched by name and read with '.field'; bind it with a name");
    finish(n); return n;
  }
  if (is("[")) {
    adv();
    n = mk(P_LIST, t);
    NodeVec v = {0};
    while (!is("]")) {
      if (is("..")) {
        Tok d = adv();
        if (v.n == 0) fatal(d, "'..rest' needs at least one element before it; '[..rest]' is just 'rest'");
        if (TOK.k != TK_LID) fatal(TOK, "expected a name or _ after '..'");
        Tok r = adv();
        n->name2 = r.s;
        if (!is("]")) fatal(TOK, "'..%s' must be last in a list pattern", r.s);
        break;
      }
      nv_push(&v, parse_pattern());
      if (!accept_tok(",")) break;
    }
    expect("]");
    set_kids(n, &v); finish(n); return n;
  }
  fatal(t, "expected a pattern but found %s", show(t));
  return NULL;
}

/* ---------- text literals and interpolation ---------- */
static Node *parse_text_lit(Tok t) {
  const char *s = t.s;
  size_t n = strlen(s);
  char *buf = xalloc(n + 1); size_t bl = 0;
  NodeVec parts = {0};
  int holes = 0;
  for (size_t i = 0; i < n; i++) {
    char c = s[i];
    if (c == '\\') {
      char e = s[++i];
      switch (e) {
      case 'n': buf[bl++] = '\n'; break;
      case 't': buf[bl++] = '\t'; break;
      case 'r': buf[bl++] = '\r'; break;
      case 'v': buf[bl++] = '\v'; break;
      case 'f': buf[bl++] = '\f'; break;
      case '0': buf[bl++] = '\0'; break;
      case '\\': case '"': case '{': case '}': buf[bl++] = e; break;
      default: error_at(t.line, t.col, "unknown escape '\\%c' in text", e);
      }
      continue;
    }
    if (c == '}') error_at(t.line, t.col, "a lone '}' in text; write '\\}'");
    if (c == '{') {
      size_t j = i + 1;
      while (j < n && s[j] != '}') {
        if (s[j] == '{') error_at(t.line, t.col, "an interpolation hole can't hold braces");
        if (s[j] == '"') { j++; while (j < n && s[j] != '"') { if (s[j] == '\\') j++; j++; } }
        j++;
      }
      if (j >= n) error_at(t.line, t.col, "unclosed '{' in text; write '\\{' for a brace");
      Node *lit = mk(N_TEXT, t); lit->name = intern(buf, bl); bl = 0;
      if (lit->name[0]) nv_push(&parts, lit);
      /* sub-parse the hole */
      char *hole = xstrndup(s + i + 1, j - i - 1);
      int nt; Tok *toks = lex(hole, cur_file, &nt, t.line);
      Parser sub = {toks, nt, 0, hole, P->in_ensures, P->in_fn};
      Parser *save = P; P = &sub;
      Node *e = parse_expr();
      skipnl();
      if (TOK.k != TK_EOF) fatal(TOK, "unexpected %s in an interpolation hole", show(TOK));
      P = save;
      nv_push(&parts, e);
      holes++;
      i = j;
      continue;
    }
    buf[bl++] = c;
  }
  if (!holes) { Node *lit = mk(N_TEXT, t); lit->name = intern(buf, bl); lit->ival = (int64_t)bl; finish(lit); return lit; }
  if (bl) { Node *lit = mk(N_TEXT, t); lit->name = intern(buf, bl); nv_push(&parts, lit); }
  Node *ip = mk(N_INTERP, t); set_kids(ip, &parts); finish(ip);
  return ip;
}

/* ---------- items ---------- */
static void add_fn(Fn ***arr, int *n, Fn *f) { *arr = realloc(*arr, sizeof(Fn *) * (*n + 1)); (*arr)[(*n)++] = f; }

static void parse_clauses(Fn *f, int allow_examples) {
  NodeVec req = {0}, ens = {0}, ex = {0};
  skipnl();
  if (is("uses")) { adv(); f->effects = parse_effect_list(0); skipnl(); }
  while (is("requires")) { adv(); nv_push(&req, parse_expr()); skipnl(); }
  P->in_ensures = 1;
  while (is("ensures")) { adv(); nv_push(&ens, parse_expr()); skipnl(); }
  P->in_ensures = 0;
  if (is("decreases")) {
    f->dec_off = TOK.off; adv(); f->decreases = parse_expr(); skipnl();
    if (is("decreases")) fatal(TOK, "a function has one 'decreases': one Int that every call of its recursion goes down by, at least 1");
  }
  while (allow_examples && is("example")) { adv(); nv_push(&ex, parse_expr()); skipnl(); }
  if (is("uses") || is("requires") || is("ensures") || is("decreases") || is("example"))
    fatal(TOK, "clauses come in the order uses, requires, ensures, decreases, example; move this '%s' up", TOK.s);
  f->requires = req.v; f->nreq = req.n;
  f->ensures = ens.v; f->nens = ens.n;
  f->examples = ex.v; f->nex = ex.n;
}

static void end_item(void) {
  if (TOK.k != TK_NL && TOK.k != TK_EOF) fatal(TOK, "expected the end of the line but found %s", show(TOK));
  skipnl();
}

static int parsing_prelude;
static void parse_type_decl(void) {
  Tok t = expect("type");
  TypeDecl *td = xalloc(sizeof(TypeDecl));
  td->line = t.line; td->off = t.off; td->module = cur_module; td->prelude = parsing_prelude; td->file = cur_file;
  td->name = expect_uid("a type name");
  td->qname = qualify(cur_module, td->name);
  if (is("[")) {
    adv();
    const char *ps[8]; int n = 0;
    while (!is("]")) { ps[n++] = expect_uid("a type parameter"); if (!accept_tok(",")) break; }
    expect("]");
    td->tparams = xalloc(sizeof(char *) * n); memcpy(td->tparams, ps, sizeof(char *) * n); td->ntparams = n;
  }
  Ctor *cs[64]; int nc = 0;
  if (TOK.k == TK_NL || TOK.k == TK_EOF) {
    /* type Dict[K, V]: no constructors here; the module's primitives make and read its values */
    td->opaque = 1;
    td->rt = opaque_rt(cur_module ? cur_module : prog.module, td->name);
    td->ctors = xalloc(sizeof(Ctor *));
    prog.types = realloc(prog.types, sizeof(TypeDecl *) * (prog.ntypes + 1));
    prog.types[prog.ntypes++] = td;
    end_item();
    return;
  }
  expect("="); skipnl();
  if (is("{")) {
    adv();
    Ctor *c = xalloc(sizeof(Ctor));
    c->name = td->name; c->owner = td; c->index = 0;
    const char *fn_[64]; Type *ft[64]; int nf = 0;
    skipnl();
    while (!is("}")) {
      Tok ft_ = TOK;
      fn_[nf] = expect_lid("a field name");
      for (int i = 0; i < nf; i++) if (fn_[i] == fn_[nf]) error_at(ft_.line, ft_.col, "field '%s' is declared twice", fn_[nf]);
      expect(":"); ft[nf] = parse_type(); nf++;
      skipnl();
      if (!accept_tok(",")) break;
      skipnl();
    }
    expect("}");
    if (nf == 0) error_at(t.line, t.col, "a record needs at least one field; use a constructor with no fields for a marker");
    c->fnames = xalloc(sizeof(char *) * (nf ? nf : 1)); memcpy(c->fnames, fn_, sizeof(char *) * nf);
    c->ftypes = xalloc(sizeof(Type *) * (nf ? nf : 1)); memcpy(c->ftypes, ft, sizeof(Type *) * nf);
    c->nfields = nf;
    td->is_record = 1;
    cs[nc++] = c;
  } else {
    if (is("|")) adv();
    for (;;) {
      skipnl();
      Tok ct = TOK;
      Ctor *c = xalloc(sizeof(Ctor));
      c->name = expect_uid("a constructor name"); c->owner = td; c->index = nc;
      if (c->name == td->name && 0) {}
      if (is("(")) {
        adv();
        const char *fn_[16]; Type *ft[16]; int nf = 0;
        while (!is(")")) {
          if (TOK.k == TK_UID) fatal(TOK, "constructor fields are named: write '%s(name: Type)'", c->name);
          fn_[nf] = expect_lid("a field name"); expect(":"); ft[nf] = parse_type(); nf++;
          if (!accept_tok(",")) break;
        }
        expect(")");
        c->fnames = xalloc(sizeof(char *) * (nf ? nf : 1)); memcpy(c->fnames, fn_, sizeof(char *) * nf);
        c->ftypes = xalloc(sizeof(Type *) * (nf ? nf : 1)); memcpy(c->ftypes, ft, sizeof(Type *) * nf);
        c->nfields = nf;
      }
      if (nc == 64) fatal(ct, "too many constructors");
      cs[nc++] = c;
      if (!peek_op("|")) break;
      adv();
    }
  }
  td->ctors = xalloc(sizeof(Ctor *) * nc); memcpy(td->ctors, cs, sizeof(Ctor *) * nc); td->nctors = nc;
  prog.types = realloc(prog.types, sizeof(TypeDecl *) * (prog.ntypes + 1));
  prog.types[prog.ntypes++] = td;
  if (!td->is_record)
    for (int i = 0; i < nc; i++) {
      prog.ctors = realloc(prog.ctors, sizeof(Ctor *) * (prog.nctors + 1));
      prog.ctors[prog.nctors++] = cs[i];
    }
  end_item();
}

static void parse_fn_decl(void) {
  Tok t = expect("fn");
  Fn *f = new_fn(qualify(cur_module, expect_lid("a function name")), t.line);
  f->off = t.off;
  if (is("[")) {
    adv();
    const char *ps[8]; int n = 0;
    while (!is("]")) { ps[n++] = expect_uid("a type parameter"); if (!accept_tok(",")) break; }
    expect("]");
    f->tparams = xalloc(sizeof(char *) * n); memcpy(f->tparams, ps, sizeof(char *) * n); f->ntparams = n;
  }
  parse_params(f);
  if (!is("->")) fatal(TOK, "every function states its result type: write '-> Type' (use '-> Unit' for none)");
  adv();
  f->ret = parse_type();
  parse_clauses(f, 1);
  expect("="); skipnl();
  P->in_fn = 1;
  f->body = parse_expr();
  P->in_fn = 0;
  add_fn(&prog.fns, &prog.nfns, f);
  end_item();
}

static void parse_extern(void) {
  Tok t = expect("extern");
  expect("fn");
  Fn *f = new_fn(qualify(cur_module, expect_lid("a function name")), t.line);
  f->is_extern = 1; f->off = t.off;
  if (is("[")) {
    adv();
    const char *ps[8]; int n = 0;
    while (!is("]")) { ps[n++] = expect_uid("a type parameter"); if (!accept_tok(",")) break; }
    expect("]");
    f->tparams = xalloc(sizeof(char *) * n); memcpy(f->tparams, ps, sizeof(char *) * n); f->ntparams = n;
  }
  parse_params(f);
  expect("->");
  f->ret = parse_type();
  parse_clauses(f, 1);
  expect("=");
  Tok s = TOK;
  if (s.k != TK_TEXT) fatal(s, "an extern names its symbol as text: = \"strlen\"");
  adv();
  f->symbol = s.s;
  add_fn(&prog.fns, &prog.nfns, f);
  end_item();
}

static void parse_const(void) {
  Tok t = expect("const");
  Fn *f = new_fn(qualify(cur_module, expect_lid("a constant name")), t.line);
  f->is_const = 1; f->off = t.off;
  expect(":");
  f->ret = parse_type();
  expect("="); skipnl();
  f->body = parse_expr();
  add_fn(&prog.consts, &prog.nconsts, f);
  end_item();
}

static void parse_test(void) {
  Tok t = expect("test");
  Tok name = TOK;
  if (name.k != TK_TEXT) fatal(name, "a test is named with text: test \"what it checks\" = ...");
  adv();
  Fn *f = new_fn(name.s, t.line);
  f->is_test = 1; f->off = t.off;
  f->ret = mk_type("Bool");
  if (is("forall")) { adv(); parse_params(f); f->nforall = f->nparams; }
  skipnl();
  NodeVec req = {0};
  while (is("requires")) { adv(); nv_push(&req, parse_expr()); skipnl(); }
  f->requires = req.v; f->nreq = req.n;
  expect("="); skipnl();
  f->body = parse_expr();
  if (!cur_module) add_fn(&prog.tests, &prog.ntests, f);   /* a library's own tests run when it is the file under test */
  end_item();
}

/* law name[T](params) = A == B: B means A. Laws are checked like tests, need no effects,
   and are read by the hash and the checker (laws.c). */
static void parse_law(void) {
  Tok t = expect("law");
  Fn *f = new_fn(qualify(cur_module, expect_lid("a law name")), t.line);
  f->is_law = 1; f->is_test = 1; f->off = t.off;
  if (is("[")) {
    adv();
    const char *ps[8]; int n = 0;
    while (!is("]")) { ps[n++] = expect_uid("a type parameter"); if (!accept_tok(",")) break; }
    expect("]");
    f->tparams = xalloc(sizeof(char *) * n); memcpy(f->tparams, ps, sizeof(char *) * n); f->ntparams = n;
  }
  parse_params(f);
  f->nforall = f->nparams;
  f->ret = mk_type("Bool");
  skipnl();
  if (!is("=")) fatal(TOK, "a law is one equation: law name(params) = A == B, where B means A");
  expect("="); skipnl();
  f->body = parse_expr();
  add_fn(&prog.laws, &prog.nlaws, f);
  end_item();
}

/* kind 0: the root file; 1: the prelude; 2: a library module, parsed with cur_module set */
void parse_file(const char *src, const char *file, int kind) {
  cur_file = file;
  parsing_prelude = kind == 1;
  if (kind == 0) { prog.file = file; prog.src = src; cur_module = NULL; add_module(in("")); prog.mods[0]->file = file; }
  int nt; Tok *toks = lex(src, file, &nt, 1);
  Parser p = {toks, nt, 0, src, 0, 0};
  P = &p;
  skipnl();
  if (kind != 1) {
    if (!is("module")) fatal(TOK, "a file starts with 'module name'");
    Tok mt = adv();
    const char *m = expect_lid("a module name");
    char buf[256]; snprintf(buf, sizeof buf, "%s", m);
    while (is(".")) { adv(); const char *x = expect_lid("a module name"); strncat(buf, ".", sizeof buf - strlen(buf) - 1); strncat(buf, x, sizeof buf - strlen(buf) - 1); }
    if (kind == 0) prog.module = in(buf);
    else if (in(buf) != cur_module) fatal(mt, "this file is found as module '%s' but says 'module %s'", cur_module, buf);
    end_item();
    Module *me = this_module();
    while (is("use")) {
      Tok u = adv();
      char ub[256]; const char *last = expect_lid("a module name"); snprintf(ub, sizeof ub, "%s", last);
      while (is(".")) { adv(); last = expect_lid("a module name"); strncat(ub, ".", sizeof ub - strlen(ub) - 1); strncat(ub, last, sizeof ub - strlen(ub) - 1); }
      const char *alias = last;
      if (is("as")) { adv(); alias = expect_lid("an alias"); }
      if (me->nuses == 32) fatal(u, "too many 'use' lines");
      me->uses[me->nuses] = in(ub); me->alias[me->nuses] = alias; me->use_line[me->nuses] = u.line; me->nuses++;
      end_item();
    }
    if (is("effect")) {
      Tok e = adv();
      me->declares_effect = 1; me->effect_line = e.line;
      end_item();
    }
  }
  while (TOK.k != TK_EOF) {
    if (is("type")) parse_type_decl();
    else if (is("fn")) parse_fn_decl();
    else if (is("extern")) parse_extern();
    else if (is("const")) parse_const();
    else if (is("test")) parse_test();
    else if (is("law")) parse_law();
    else if (is("use")) fatal(TOK, "'use' lines come right after the module line");
    else if (is("effect")) fatal(TOK, "'effect' comes right after the module line and its 'use' lines");
    else if (is("let")) fatal(TOK, "top-level values are written 'const name: Type = value'");
    else fatal(TOK, "expected type, fn, extern, const, test or law at the top level but found %s", show(TOK));
  }
}

Fn *find_fn(const char *name) {
  for (int i = 0; i < prog.nfns; i++) if (prog.fns[i]->name == name) return prog.fns[i];
  return NULL;
}
/* a bare name in the module being checked: that module's own item first */
Fn *resolve_fn(const char *bare) {
  if (cur_module) { Fn *f = find_fn(qualify(cur_module, bare)); if (f) return f; return NULL; }
  return find_fn(bare);
}
TypeDecl *find_type(const char *qname) {
  for (int i = 0; i < prog.ntypes; i++) if (prog.types[i]->qname == qname) return prog.types[i];
  return NULL;
}
/* A bare type name in module m (NULL: the root file): m's own type, else the prelude's. */
TypeDecl *find_type_in(const char *m, const char *name) {
  for (int i = 0; i < prog.ntypes; i++) if (prog.types[i]->name == name && prog.types[i]->module == m && !prog.types[i]->prelude) return prog.types[i];
  for (int i = 0; i < prog.ntypes; i++) if (prog.types[i]->name == name && prog.types[i]->prelude) return prog.types[i];
  return NULL;
}
Ctor *find_ctor_in(const char *m, const char *name) {
  for (int i = 0; i < prog.nctors; i++) if (prog.ctors[i]->name == name && prog.ctors[i]->owner->module == m && !prog.ctors[i]->owner->prelude) return prog.ctors[i];
  for (int i = 0; i < prog.nctors; i++) if (prog.ctors[i]->name == name && prog.ctors[i]->owner->prelude) return prog.ctors[i];
  return NULL;
}
Ctor *find_ctor(const char *name) { return find_ctor_in(NULL, name); }

/* Rule S19: a measure that check works out is parsed from its text, in the function's
   module, so it is the same tree, and so the same program, as the measure written out. */
Node *parse_expr_text(const char *text, const char *file, int line, const char *module) {
  Parser *save = P; const char *save_mod = cur_module, *save_file = cur_file;
  cur_module = module; cur_file = file;
  int nt; Tok *toks = lex(text, file, &nt, line);
  Parser p = {toks, nt, 0, text, 0, 0};
  P = &p;
  Node *n = parse_expr();
  if (TOK.k != TK_EOF && TOK.k != TK_NL) fatal(TOK, "a worked-out measure didn't parse");
  P = save; cur_module = save_mod; cur_file = save_file;
  return n;
}
