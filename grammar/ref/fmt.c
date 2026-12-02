/* fmt: every program in its one written form (GRAMMAR.md section 1).

   The file is parsed a second time, before anything resolves it, and printed from its tree,
   so spacing, line breaks and parentheses come out the same however they were written:

   - Two spaces per level, 100 columns. An expression goes on one line when it fits.
   - One rule for indents: what starts a line is laid out at that line's indent; what starts
     after something else on a line (after '= ', 'then ', 'let x = ', '(' ...) is laid out as
     if it started a line two columns further in. Inside a construct laid out at indent B:
     a broken call, list, record or update puts one item per line at B + 2, each with a comma,
     and its closer at B; a match puts each case at B + 2 and 'end' at B; a do or for puts each
     statement at B + 2 and 'end' at B; a broken if puts 'then' and 'else' at B; a broken
     operator chain starts each continuation line with its operator, at B; an 'else if' that
     doesn't fit goes on as one chain, its 'then' and 'else' at B too.
   - A last argument or field that is a lambda, a list or a record stays on its call's or
     record's line when what comes before it fits ("hugging"; a list's items never do). After
     'then', 'else' or a case's 'then', what doesn't fit starts the next line if it fits there,
     or is an if, match, for or operator chain; a lambda's body that opens no block does too.
   - match, do and for are always laid out over lines; parentheses only where the grammar
     needs them; record fields in the order their type declares them (check reads them so);
     effects in 'uses' sorted; 'use' lines sorted; numbers in decimal; text escapes in one
     spelling; a test, a law and a function put their body on its own '= ' line.
   - Comments stay, in order: each goes on its own line before the line it came before, or
     at the end of the line it ended; one before a closer sits at the items' indent, and a
     comment inside an expression breaks it over lines. A 'use' line's comments move with it
     when the uses are sorted. Items are one blank line apart; a comment block keeps a blank
     line it had after it. Blank lines inside bodies go.
   - A written 'decreases' check works out is left out, with any 'use' only it needed (S19). */
#include "ref.h"
#include <stdlib.h>
#include <string.h>
#include <limits.h>

static int W = 100;
enum { BIG = 1 << 28 };
enum { F_NOTBARE = 1, F_ARITH = 2, F_CALLEE = 4, F_MODVAR = 8, F_NOOR = 16, F_NOAND = 32 };

/* ---------- output ---------- */
static char *ob; static size_t ol, ocap, line0; static int ind;
static int in_hole, flat_fail;
static void putn(const char *s, size_t n) {
  if (ol + n + 1 > ocap) { ocap = (ol + n + 1) * 2 + 4096; ob = realloc(ob, ocap); if (!ob) die("out of memory"); }
  memcpy(ob + ol, s, n); ol += n; ob[ol] = 0;
}
static void put(const char *s) { putn(s, strlen(s)); }
static void putch(char c) { putn(&c, 1); }
static int col(void) { return (int)(ol - line0); }
static int fresh(void) { return col() == ind; }   /* nothing on this line but its indent */

/* ---------- comments ---------- */
typedef struct { int off; const char *text; int trailing, blank_after; } Cmt;
static Cmt *cm; static int ncm, ci;

static void nl_raw(int n) {
  while (ol > line0 && ob[ol - 1] == ' ') ol--;
  ob[ol] = 0;
  putch('\n'); line0 = ol; ind = n;
  for (int i = 0; i < n; i++) putch(' ');
}
/* A line break before something that came from 'off' in the file: the comments before it go
   first, at the end of this line if they ended a line of code there, else on lines of their own. */
static void newline_at(int n, int off) {
  while (ci < ncm && cm[ci].off < off && cm[ci].trailing) { if (!fresh()) putch(' '); put(cm[ci].text); ci++; }
  nl_raw(n);
  while (ci < ncm && cm[ci].off < off) { put(cm[ci].text); ci++; nl_raw(n); }
}

/* a line break before a closer: comments before it sit at the items' indent, the closer at n */
static void newline_close(int n, int off) {
  while (ci < ncm && cm[ci].off < off && cm[ci].trailing) { if (!fresh()) putch(' '); put(cm[ci].text); ci++; }
  while (ci < ncm && cm[ci].off < off) { nl_raw(n + 2); put(cm[ci].text); ci++; }
  nl_raw(n);
}
static int cmt_before(int off) { return ci < ncm && cm[ci].off < off; }

static void scan_comments(const char *src, const char *file) {
  int nt; Tok *t = lex(src, file, &nt, 1);
  int cap = 16; cm = malloc(sizeof(Cmt) * cap); ncm = 0; ci = 0;
  int pos = 0, n = (int)strlen(src);
  for (int i = 0; i <= nt; i++) {
    int lim = i < nt ? t[i].off : n;
    for (int p = pos; p + 1 < lim; p++) {
      if (src[p] != '-' || src[p + 1] != '-') continue;
      int e = p; while (e < n && src[e] != '\n') e++;
      int te = e; while (te > p && (src[te - 1] == ' ' || src[te - 1] == '\r')) te--;
      int b = p; while (b > 0 && src[b - 1] != '\n') b--;
      int trailing = 0; for (int q = b; q < p; q++) if (src[q] != ' ' && src[q] != '\r') trailing = 1;
      int nl = 0; for (int q = e; q < n && (src[q] == ' ' || src[q] == '\r' || src[q] == '\n'); q++) if (src[q] == '\n') nl++;
      if (ncm == cap) { cap *= 2; cm = realloc(cm, sizeof(Cmt) * cap); }
      cm[ncm].off = p; cm[ncm].text = xstrndup(src + p, te - p); cm[ncm].trailing = trailing; cm[ncm].blank_after = nl >= 2;
      ncm++;
      p = e;
    }
    if (i < nt && t[i].end > pos) pos = t[i].end;
  }
}

/* ---------- small pieces ---------- */
static void put_int(int64_t v) { char b[32]; snprintf(b, sizeof b, "%lld", (long long)v); put(b); }
static void put_text(const char *s) {
  putch('"');
  for (; *s; s++) switch (*s) {
    case '\n': put("\\n"); break;
    case '\t': put("\\t"); break;
    case '\r': put("\\r"); break;
    case '\v': put("\\v"); break;
    case '\f': put("\\f"); break;
    case '\\': put("\\\\"); break;
    case '"': put("\\\""); break;
    case '{': put("\\{"); break;
    case '}': put("\\}"); break;
    default: putch(*s);
  }
  putch('"');
}
static int cmp_str(const void *a, const void *b) { return strcmp(*(const char **)a, *(const char **)b); }
static void put_effects(unsigned e) {
  const char *names[32]; int n = 0;
  for (int b = 0; b < 32 && b < effect_count(); b++) if (e & (1u << b)) names[n++] = effect_name(b);
  qsort(names, n, sizeof *names, cmp_str);
  for (int i = 0; i < n; i++) { if (i) put(", "); put(names[i]); }
}
/* nested: inside a list or after '->' of a function type, where a function type with 'uses'
   is written in parentheses */
static void pt(Type *t, int nested) {
  if (t->kind == TY_FN) {
    int par = nested && t->effects;
    if (par) putch('(');
    put("fn(");
    for (int i = 0; i < t->nargs; i++) { if (i) put(", "); pt(t->args[i], 1); }
    put(") -> "); pt(t->ret, 1);
    if (t->effects) { put(" uses "); put_effects(t->effects); }
    if (par) putch(')');
    return;
  }
  if (t->qual) { put(t->qual); putch('.'); }
  put(t->name);
  if (t->nargs) {
    putch('[');
    for (int i = 0; i < t->nargs; i++) { if (i) put(", "); pt(t->args[i], 1); }
    putch(']');
  }
}
static void put_tparams(const char **ps, int n) {
  if (!n) return;
  putch('[');
  for (int i = 0; i < n; i++) { if (i) put(", "); put(ps[i]); }
  putch(']');
}
static void put_qual(Node *n) { if (n->qual) { put(n->qual); putch('.'); } put(n->name); }

static void pp(Node *n) {   /* patterns never break */
  switch (n->kind) {
  case P_WILD: put("_"); return;
  case P_BIND: put(n->name); return;
  case P_INT: put_int(n->ival); return;
  case P_TEXT: put_text(n->name); return;
  case P_BOOL: put(n->ival ? "true" : "false"); return;
  case P_CTOR:
    put_qual(n);
    if (n->nkids) { putch('('); for (int i = 0; i < n->nkids; i++) { if (i) put(", "); pp(n->kids[i]); } putch(')'); }
    return;
  case P_LIST:
    putch('[');
    for (int i = 0; i < n->nkids; i++) { if (i) put(", "); pp(n->kids[i]); }
    if (n->name2) { put(", .."); put(n->name2); }
    putch(']');
    return;
  default: die("fmt: unknown pattern");
  }
}

/* ---------- precedence ---------- */
static int lvl(int op) {
  switch (op) {
  case OP_MUL: return 5;
  case OP_ADD: case OP_SUB: return 4;
  case OP_CAT: return 3;
  case OP_AND: case OP_OR: return 1;
  default: return 2;
  }
}
static const char *op_str(int op) {
  static const char *s[] = {"+", "-", "*", "==", "!=", "<", "<=", ">", ">=", "and", "or", "++"};
  return s[op];
}
static int prec(Node *n) {
  switch (n->kind) {
  case N_IF: case N_MATCH: case N_FOR: case N_DO: case N_LAMBDA: return 0;
  case N_BIN: return lvl((int)n->ival);
  case N_CONCAT: return 3;
  case N_IS: case N_RANGE: return 2;
  case N_NOT: case N_NEG: return 6;
  case N_INT: return n->ival < 0 ? 6 : 8;
  case N_CALL: case N_FIELD: case N_QNAME: case N_UPDATE: return 7;
  default: return 8;
  }
}
static int needp(Node *n, int minp, int fl) {
  if ((fl & F_NOTBARE) && n->kind == N_NOT) return 1;
  if ((fl & F_ARITH) && n->kind == N_BIN && (n->ival == OP_ADD || n->ival == OP_SUB || n->ival == OP_MUL)) return 1;
  if ((fl & F_CALLEE) && n->kind == N_CTOR && !n->nkids) return 1;
  if ((fl & F_MODVAR) && n->kind == N_VAR && is_module_name(n->name)) return 1;
  if ((fl & F_NOOR) && n->kind == N_BIN && n->ival == OP_OR) return 1;
  if ((fl & F_NOAND) && n->kind == N_BIN && n->ival == OP_AND) return 1;
  return prec(n) < minp;
}
/* what an operand of op needs: right 0 is the left operand */
static void bin_spec(int op, int right, int *minp, int *fl) {
  switch (lvl(op)) {
  case 5: *minp = right ? 6 : 5; *fl = right ? 0 : F_NOTBARE; return;
  case 4: *minp = right ? 5 : 4; *fl = right ? 0 : F_NOTBARE; return;
  case 3: *minp = right ? 4 : 3; *fl = F_ARITH; return;
  case 2: *minp = 3; *fl = right ? 0 : F_NOTBARE; return;
  default: *minp = right ? 2 : 1; *fl = right ? 0 : op == OP_AND ? F_NOOR : F_NOAND; return;
  }
}

/* ---------- flat ---------- */
static void pf(Node *n);
static void pk(Node *k, int minp, int fl) {
  if (needp(k, minp, fl)) { putch('('); pf(k); putch(')'); } else pf(k);
}
static void flat_items(Node **it, int n) { for (int i = 0; i < n; i++) { if (i) put(", "); pk(it[i], 0, 0); } }
static void put_params(const char **names, Type **types, int n) {
  putch('(');
  for (int i = 0; i < n; i++) { if (i) put(", "); put(names[i]); put(": "); pt(types[i], 1); }
  putch(')');
}
static void lambda_head(Fn *f) {
  put("fn "); put_params(f->pnames, f->ptypes, f->nparams);
  put(" -> "); pt(f->ret, 1);
  if (f->effects) { put(" uses "); put_effects(f->effects); }
  put(" = ");
}
static int is_part(Node *ip, Node *k) { return k->kind == N_TEXT && k->src == ip->src && k->off == ip->off; }
static void pf(Node *n) {
  switch (n->kind) {
  case N_INT: put_int(n->ival); return;
  case N_TEXT: put_text(n->name); return;
  case N_INTERP: {
    putch('"');
    for (int i = 0; i < n->nkids; i++) {
      Node *k = n->kids[i];
      if (is_part(n, k)) {   /* a literal piece: put_text without its quotes */
        size_t at = ol; put_text(k->name);
        memmove(ob + at, ob + at + 1, ol - at - 2); ol -= 2; ob[ol] = 0;
      } else { putch('{'); in_hole++; pk(k, 0, 0); in_hole--; putch('}'); }
    }
    putch('"');
    return;
  }
  case N_BOOL: put(n->ival ? "true" : "false"); return;
  case N_UNIT: put("()"); return;
  case N_VAR: put(n->name); return;
  case N_RESULT: put("result"); return;
  case N_QNAME: put(n->name); putch('.'); put(n->name2); return;
  case N_CTOR: put_qual(n); if (n->nkids) { putch('('); flat_items(n->kids, n->nkids); putch(')'); } return;
  case N_RECORD: put_qual(n); put(" { "); flat_items(n->kids, n->nkids); put(" }"); return;
  case N_FIELDINIT: put(n->name); put(": "); pk(n->kids[0], 0, 0); return;
  case N_LIST: putch('['); flat_items(n->kids, n->nkids); putch(']'); return;
  case N_FIELD: pk(n->kids[0], 7, F_MODVAR); putch('.'); put(n->name); return;
  case N_CALL: pk(n->kids[0], 7, F_CALLEE); putch('('); flat_items(n->kids + 1, n->nkids - 1); putch(')'); return;
  case N_UPDATE: pk(n->kids[0], 7, 0); put(" with { "); flat_items(n->kids + 1, n->nkids - 1); put(" }"); return;
  case N_BIN: case N_CONCAT: {
    int op = n->kind == N_CONCAT ? OP_CAT : (int)n->ival, m, f;
    bin_spec(op, 0, &m, &f); pk(n->kids[0], m, f);
    putch(' '); put(op_str(op)); putch(' ');
    bin_spec(op, 1, &m, &f); pk(n->kids[1], m, f);
    return;
  }
  case N_RANGE: pk(n->kids[0], 3, F_NOTBARE); put(n->ival ? " ..= " : " ..< "); pk(n->kids[1], 3, 0); return;
  case N_IS: pk(n->kids[0], 3, F_NOTBARE); put(" is "); put_qual(n); return;
  case N_NOT: put("not "); pk(n->kids[0], 7, 0); return;
  case N_NEG:
    putch('-');
    if (n->kids[0]->kind == N_INT || n->kids[0]->kind == N_NEG) { putch('('); pf(n->kids[0]); putch(')'); }
    else pk(n->kids[0], 6, 0);
    return;
  case N_IF:
    put("if "); pk(n->kids[0], 0, 0); put(" then "); pk(n->kids[1], 0, 0); put(" else "); pk(n->kids[2], 0, 0);
    return;
  case N_MATCH:
    if (!in_hole) flat_fail = 1;
    put("match "); pk(n->kids[0], 0, 0);
    for (int i = 1; i < n->nkids; i++) { put(" case "); pp(n->kids[i]->kids[0]); put(" then "); pk(n->kids[i]->kids[1], 0, 0); }
    put(" end");
    return;
  case N_DO:
    if (!in_hole || n->nkids != 1) flat_fail = 1;
    put("do "); pf(n->kids[0]); put(" end");
    return;
  case N_FOR:
    if (!in_hole || n->kids[2]->nkids != 1) flat_fail = 1;
    put("for "); put(n->name); put(" in "); pk(n->kids[0], 0, 0);
    if (n->kids[1]) { put(" fold "); put(n->name2); put(" = "); pk(n->kids[1], 0, 0); }
    put(" do "); pf(n->kids[2]->kids[0]); put(" end");
    return;
  case N_LET:
    put("let "); put(n->name); put(" = "); if (n->ival) put("try "); pk(n->kids[0], 0, 0);
    return;
  case N_LAMBDA: lambda_head(n->fn); pk(n->fn->body, 0, 0); return;
  default: die("fmt: unknown expression");
  }
}
/* the width of k on one line, or -1 when it can't go on one line */
/* where the last token of n starts, or its closer */
static int last_off(Node *n) {
  if (!n) return -1;
  int m = n->off > n->end ? n->off : n->end;
  for (int i = 0; i < n->nkids; i++) { int k = last_off(n->kids[i]); if (k > m) m = k; }
  if (n->kind == N_LAMBDA && n->fn) { int k = last_off(n->fn->body); if (k > m) m = k; }
  return m;
}
/* how wide k is on one line, or -1 when it can't be: a comment inside it needs a line break */
static int flat_w(Node *k, int minp, int fl) {
  if (!in_hole && cmt_before(last_off(k))) return -1;
  size_t save = ol; int ff = flat_fail; flat_fail = 0;
  pk(k, minp, fl);
  int w = flat_fail ? -1 : (int)(ol - save);
  ol = save; ob[ol] = 0; flat_fail = ff;
  return w;
}
static int unbreakable(Node *n) {
  switch (n->kind) {
  case N_INT: case N_TEXT: case N_INTERP: case N_BOOL: case N_UNIT: case N_VAR: case N_QNAME: case N_RESULT: return 1;
  case N_CTOR: return !n->nkids;
  case N_LIST: return !n->nkids;
  case N_CALL: return n->nkids == 1 && unbreakable(n->kids[0]);
  default: return 0;
  }
}

/* ---------- broken ---------- */
static void pe(Node *n, int minp, int fl, int tail);
static int opens_block(Node *n) { return n->kind == N_DO || n->kind == N_MATCH || n->kind == N_IF || n->kind == N_FOR; }
static int huggable(Node *n) {
  if (n->kind == N_FIELDINIT) return huggable(n->kids[0]);
  return n->kind == N_LAMBDA || (n->kind == N_LIST && n->nkids) || n->kind == N_RECORD;
}
/* the width of the first line of n when n doesn't fit on one */
static int head_w(Node *n) {
  int w;
  switch (n->kind) {
  case N_DO: return 2;
  case N_MATCH: w = flat_w(n->kids[0], 0, 0); return w < 0 ? BIG : 6 + w;
  case N_IF: w = flat_w(n->kids[0], 0, 0); return w < 0 ? BIG : 3 + w;
  case N_FOR: {
    w = flat_w(n->kids[0], 0, 0); if (w < 0) return BIG;
    w += 8 + (int)strlen(n->name);
    if (n->kids[1]) { int x = flat_w(n->kids[1], 0, 0); if (x < 0) return BIG; w += 9 + (int)strlen(n->name2) + x; }
    return w;
  }
  case N_LAMBDA: {   /* a body that isn't a do, match, if or for goes on the next line */
    size_t save = ol; lambda_head(n->fn); w = (int)(ol - save); ol = save; ob[ol] = 0;
    return w + (opens_block(n->fn->body) ? head_w(n->fn->body) : 0);
  }
  case N_CALL: w = flat_w(n->kids[0], 7, F_CALLEE); return w < 0 ? BIG : w + 1;
  case N_CTOR: return (n->qual ? (int)strlen(n->qual) + 1 : 0) + (int)strlen(n->name) + 1;
  case N_LIST: return 1;
  case N_RECORD: return (n->qual ? (int)strlen(n->qual) + 1 : 0) + (int)strlen(n->name) + 2;
  case N_UPDATE: w = flat_w(n->kids[0], 7, 0); return w < 0 ? BIG : w + 7;
  case N_FIELDINIT: return (int)strlen(n->name) + 2 + head_w(n->kids[0]);
  case N_BIN: w = flat_w(n->kids[0], 0, 0); return w < 0 ? head_w(n->kids[0]) : w;
  default: w = flat_w(n, 0, 0); return w < 0 ? BIG : w;
  }
}
static void brackets(int base, const char *of, const char *cf, const char *obk, const char *cbk,
                     Node **it, int n, int end_off, int tail, int hug) {
  if (!n) { put(obk); put(cbk); return; }
  Node *last = it[n - 1];
  if (hug && huggable(last)) {   /* f(a, fn (x: T) -> U = do ...  or  el("li", [...], [ ... */
    int w = col() + (int)strlen(of), ok = 1;
    for (int i = 0; i < n - 1 && ok; i++) { int x = flat_w(it[i], 0, 0); if (x < 0) ok = 0; else w += x + 2; }
    if (ok && w + head_w(last) <= W) {
      put(of);
      for (int i = 0; i < n - 1; i++) { pk(it[i], 0, 0); put(", "); }
      pe(last, 0, 0, tail + (int)strlen(cf));
      put(cf);
      return;
    }
  }
  if (n == 1 && unbreakable(last)) { put(of); pk(last, 0, 0); put(cf); return; }
  put(obk);
  for (int i = 0; i < n; i++) { newline_at(base + 2, it[i]->off); pe(it[i], 0, 0, 1); putch(','); }
  newline_close(base, end_off); put(cbk);
}
/* after 'then', 'else' or a case's 'then': what doesn't fit there starts the next line when it fits
   there, or is an if, match, for or operator chain; a do, call, list, record or lambda stays */
static void branch(Node *x, int base, int tail) {
  int w = flat_w(x, 0, 0);
  if (w >= 0 && col() + w + tail <= W) { pk(x, 0, 0); return; }
  if (cmt_before(x->off) || (w >= 0 && base + 2 + w + tail <= W) || x->kind == N_IF || x->kind == N_MATCH || x->kind == N_FOR
      || x->kind == N_BIN || x->kind == N_CONCAT || x->kind == N_RANGE) {
    newline_at(base + 2, x->off); pe(x, 0, 0, tail); return;
  }
  pe(x, 0, 0, tail);
}
typedef struct { size_t ol, line0; int ind, ci; } State;
static State save_st(void) { State s = {ol, line0, ind, ci}; return s; }
static void restore_st(State s) { ol = s.ol; line0 = s.line0; ind = s.ind; ci = s.ci; ob[ol] = 0; }
static void stmt(Node *s, int later) {
  if (s->kind == N_LET) {
    put("let "); put(s->name); put(" = "); if (s->ival) put("try ");
    pe(s->kids[0], 0, 0, 0);
    return;
  }
  State st = save_st();
  pe(s, 0, 0, 0);
  /* a later statement can't start with '-': the line before would read it as a subtraction */
  if (later && ob[st.ol] == '-') { restore_st(st); putch('('); pe(s, 0, 0, 1); putch(')'); }
}
static void block(Node *blk, int base, int end_off) {
  for (int i = 0; i < blk->nkids; i++) { newline_at(base + 2, blk->kids[i]->off); stmt(blk->kids[i], i > 0); }
  newline_close(base, end_off); put("end");
}
static void pb(Node *n, int tail) {
  int base = fresh() ? ind : ind + 2;
  switch (n->kind) {
  case N_CALL:
    pe(n->kids[0], 7, F_CALLEE, 0);
    brackets(base, "(", ")", "(", ")", n->kids + 1, n->nkids - 1, n->end, tail, 1);
    return;
  case N_CTOR:
    put_qual(n);
    brackets(base, "(", ")", "(", ")", n->kids, n->nkids, n->end, tail, 1);
    return;
  case N_LIST: brackets(base, "[", "]", "[", "]", n->kids, n->nkids, n->end, tail, 0); return;   /* a list's items are peers: none hugs */
  case N_RECORD: put_qual(n); putch(' '); brackets(base, "{ ", " }", "{", "}", n->kids, n->nkids, n->end, tail, 1); return;
  case N_UPDATE:
    pe(n->kids[0], 7, 0, 0); put(" with ");
    brackets(base, "{ ", " }", "{", "}", n->kids + 1, n->nkids - 1, n->end, tail, 1);
    return;
  case N_FIELDINIT: put(n->name); put(": "); pe(n->kids[0], 0, 0, tail); return;
  case N_FIELD: pe(n->kids[0], 7, F_MODVAR, 0); putch('.'); put(n->name); return;
  case N_BIN: case N_CONCAT: {
    int op = n->kind == N_CONCAT ? OP_CAT : (int)n->ival, lv = lvl(op), m, f;
    Node *spine[512]; int k = 0;   /* a left-leaning chain of one level breaks before each operator */
    Node *x = n;
    while (k < 512 && (x->kind == N_BIN || x->kind == N_CONCAT)) {
      int xo = x->kind == N_CONCAT ? OP_CAT : (int)x->ival;
      if (lvl(xo) != lv || (lv == 1 && xo != op) || (lv == 2 && x != n)) break;
      spine[k++] = x; x = x->kids[0];
    }
    bin_spec(op, 0, &m, &f);
    pe(x, m, f, 0);
    for (int i = k - 1; i >= 0; i--) {
      int o = spine[i]->kind == N_CONCAT ? OP_CAT : (int)spine[i]->ival;
      Node *r = spine[i]->kids[1];
      newline_at(base, r->off); put(op_str(o)); putch(' ');
      bin_spec(o, 1, &m, &f);
      pe(r, m, f, i == 0 ? tail : 0);
    }
    return;
  }
  case N_RANGE:
    pe(n->kids[0], 3, F_NOTBARE, 0);
    newline_at(base, n->kids[1]->off); put(n->ival ? "..= " : "..< ");
    pe(n->kids[1], 3, 0, tail);
    return;
  case N_IS: pe(n->kids[0], 3, F_NOTBARE, 0); put(" is "); put_qual(n); return;
  case N_NOT: put("not "); pe(n->kids[0], 7, 0, tail); return;
  case N_NEG:
    putch('-');
    if (n->kids[0]->kind == N_INT || n->kids[0]->kind == N_NEG) { putch('('); pf(n->kids[0]); putch(')'); }
    else pe(n->kids[0], 6, 0, tail);
    return;
  case N_IF:
    for (;;) {   /* an 'else if' that doesn't fit on its line goes on as one chain, at the same indent */
      put("if "); pe(n->kids[0], 0, 0, 0);
      newline_at(base, n->kids[1]->off); put("then "); branch(n->kids[1], base, 0);
      newline_at(base, n->kids[2]->off); put("else ");
      Node *e = n->kids[2]; int w;
      if (e->kind == N_IF && !cmt_before(e->off)
          && ((w = flat_w(e, 0, 0)) < 0 || col() + w + tail > W)) { n = e; continue; }
      branch(e, base, tail);
      return;
    }
  case N_MATCH:
    put("match "); pe(n->kids[0], 0, 0, 0);
    for (int i = 1; i < n->nkids; i++) {
      Node *c = n->kids[i];
      newline_at(base + 2, c->off); put("case "); pp(c->kids[0]); put(" then ");
      branch(c->kids[1], base + 2, 0);
    }
    newline_close(base, n->end); put("end");
    return;
  case N_DO: put("do"); block(n, base, n->end); return;
  case N_FOR:
    put("for "); put(n->name); put(" in "); pe(n->kids[0], 0, 0, 0);
    if (n->kids[1]) { put(" fold "); put(n->name2); put(" = "); pe(n->kids[1], 0, 0, 0); }
    put(" do");
    block(n->kids[2], base, n->end);
    return;
  case N_LAMBDA:
    lambda_head(n->fn);
    if (!opens_block(n->fn->body)) newline_at(base + 2, n->fn->body->off);
    pe(n->fn->body, 0, 0, tail);
    return;
  default: pf(n); return;
  }
}
static void pe(Node *n, int minp, int fl, int tail) {
  if (needp(n, minp, fl)) { putch('('); pe(n, 0, 0, tail + 1); putch(')'); return; }
  int w = flat_w(n, 0, 0);
  if (w >= 0 && (col() + w + tail <= W || unbreakable(n))) { pf(n); return; }
  pb(n, tail);
}

/* ---------- items ---------- */
static void params(const char **names, Type **types, int n, int tail) {
  size_t save = ol; put_params(names, types, n); int w = (int)(ol - save); ol = save; ob[ol] = 0;
  if (!n || col() + w + tail <= W) { put_params(names, types, n); return; }
  int base = ind + 2;
  putch('(');
  for (int i = 0; i < n; i++) { nl_raw(base + 2); put(names[i]); put(": "); pt(types[i], 1); putch(','); }
  nl_raw(base); putch(')');
}
static int ret_w(Type *t) { size_t save = ol; put(" -> "); pt(t, 0); int w = (int)(ol - save); ol = save; ob[ol] = 0; return w; }
static void clause(const char *kw, Node *e) { newline_at(2, e->off); put(kw); pe(e, 0, 0, 0); }
static void body(Node *b) { newline_at(0, b->off); put("= "); pe(b, 0, 0, 0); }
static void item_fn(Fn *f, Fn *done) {
  put(f->is_extern ? "extern fn " : "fn "); put(f->name); put_tparams(f->tparams, f->ntparams);
  params(f->pnames, f->ptypes, f->nparams, ret_w(f->ret));
  put(" -> "); pt(f->ret, 0);
  if (f->effects) { newline_at(2, -1); put("uses "); put_effects(f->effects); }
  for (int i = 0; i < f->nreq; i++) clause("requires ", f->requires[i]);
  for (int i = 0; i < f->nens; i++) clause("ensures ", f->ensures[i]);
  if (f->decreases && !(done && done->dec_redundant)) clause("decreases ", f->decreases);
  for (int i = 0; i < f->nex; i++) clause("example ", f->examples[i]);
  if (f->is_extern) { newline_at(0, -1); put("= \""); put(f->symbol); putch('"'); }
  else body(f->body);
}
static void item_const(Fn *f) {
  put("const "); put(f->name); put(": "); pt(f->ret, 0); put(" = ");
  pe(f->body, 0, 0, 0);
}
static void item_test(Fn *f) {
  put("test \""); put(f->name); putch('"');
  if (f->nforall) { put(" forall "); params(f->pnames, f->ptypes, f->nparams, 0); }
  for (int i = 0; i < f->nreq; i++) clause("requires ", f->requires[i]);
  body(f->body);
}
static void item_law(Fn *f) {
  put("law "); put(f->name); put_tparams(f->tparams, f->ntparams);
  params(f->pnames, f->ptypes, f->nparams, 0);
  body(f->body);
}
static void put_ctor(Ctor *c) {
  put(c->name);
  if (c->nfields) {
    putch('(');
    for (int i = 0; i < c->nfields; i++) { if (i) put(", "); put(c->fnames[i]); put(": "); pt(c->ftypes[i], 1); }
    putch(')');
  }
}
static void item_type(TypeDecl *td) {
  put("type "); put(td->name); put_tparams(td->tparams, td->ntparams);
  if (td->opaque) return;
  size_t save = ol;
  if (td->is_record) {
    Ctor *c = td->ctors[0];
    put(" = { ");
    for (int i = 0; i < c->nfields; i++) { if (i) put(", "); put(c->fnames[i]); put(": "); pt(c->ftypes[i], 1); }
    put(" }");
    if (col() <= W) return;
    ol = save; ob[ol] = 0;
    put(" = {");
    for (int i = 0; i < c->nfields; i++) { nl_raw(4); put(c->fnames[i]); put(": "); pt(c->ftypes[i], 1); putch(','); }
    nl_raw(2); putch('}');
    return;
  }
  put(" = ");
  for (int i = 0; i < td->nctors; i++) { if (i) put(" | "); put_ctor(td->ctors[i]); }
  if (col() <= W) return;
  ol = save; ob[ol] = 0;
  put(" =");
  for (int i = 0; i < td->nctors; i++) { nl_raw(2); put("| "); put_ctor(td->ctors[i]); }
}

/* ---------- record fields in their type's order ---------- */
static void order_fields(Node *n) {
  if (!n) return;
  if (n->kind == N_RECORD) {
    const char *mod = NULL;
    if (n->qual) {
      Module *m = prog.mods[0];
      for (int i = 0; i < m->nuses; i++) if (m->alias[i] == n->qual) mod = m->uses[i];
      if (!mod) mod = n->qual;
    }
    TypeDecl *td = find_type_in(mod, n->name);
    if (td && td->is_record && td->ctors[0]->nfields == n->nkids) {
      Ctor *c = td->ctors[0];
      Node **o = xalloc(sizeof(Node *) * n->nkids); int ok = 1;
      for (int k = 0; k < c->nfields && ok; k++) {
        o[k] = NULL;
        for (int i = 0; i < n->nkids; i++) if (n->kids[i]->name == c->fnames[k]) o[k] = n->kids[i];
        if (!o[k]) ok = 0;
      }
      if (ok) n->kids = o;
    }
  }
  for (int i = 0; i < n->nkids; i++) order_fields(n->kids[i]);
  if (n->kind == N_LAMBDA) order_fields(n->fn->body);
}
static void order_fn(Fn *f) {
  for (int i = 0; i < f->nreq; i++) order_fields(f->requires[i]);
  for (int i = 0; i < f->nens; i++) order_fields(f->ensures[i]);
  order_fields(f->decreases);
  for (int i = 0; i < f->nex; i++) order_fields(f->examples[i]);
  order_fields(f->body);
}

/* ---------- the file ---------- */
typedef struct { int off, kind; void *p; } Item;
static int item_cmp(const void *a, const void *b) { return ((const Item *)a)->off - ((const Item *)b)->off; }
typedef struct { const char *path, *alias; int c0, c1; } Use;   /* c0..c1: its comments */
static int use_cmp(const void *a, const void *b) {
  const Use *x = a, *y = b; int c = strcmp(x->path, y->path);
  return c ? c : strcmp(x->alias, y->alias);
}
/* comments before off, each on its own line at column 0, with the blank lines between them kept */
static void lead(int off) {
  while (ci < ncm && cm[ci].off < off) {
    put(cm[ci].text);
    nl_raw(0);
    if (cm[ci].blank_after) nl_raw(0);
    ci++;
  }
}
static void flush_trailing(int before) {
  while (ci < ncm && cm[ci].off < before && cm[ci].trailing) { putch(' '); put(cm[ci].text); ci++; }
}

static char *slurp(const char *path) {
  FILE *f = fopen(path, "rb");
  if (!f) die("can't open %s", path);
  fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
  char *s = malloc(n + 1);
  if (fread(s, 1, n, f) != (size_t)n) die("can't read %s", path);
  s[n] = 0; fclose(f);
  return s;
}

int fmt_file(const char *file, int write, int width) {
  if (width > 0) W = width;
  char *src = slurp(file);
  if (strcmp(src, prog.src)) die("%s changed while it was read", file);
  /* the file's own tree, before check resolves names and reorders fields */
  Program done = prog;
  memset(&prog, 0, sizeof prog);
  int errs = 0;
  parse_file(src, file, 0);
  errs = prog.errors;
  Program mine = prog;
  prog = done;
  if (errs) die("fmt: %s parsed differently the second time", file);
  scan_comments(src, file);

  int nitems = mine.nfns + mine.nconsts + mine.ntests + mine.nlaws + mine.ntypes, k = 0;
  Item *items = malloc(sizeof(Item) * (nitems + 1));
  for (int i = 0; i < mine.nfns; i++) { items[k].off = mine.fns[i]->off; items[k].kind = 0; items[k++].p = mine.fns[i]; }
  for (int i = 0; i < mine.nconsts; i++) { items[k].off = mine.consts[i]->off; items[k].kind = 1; items[k++].p = mine.consts[i]; }
  for (int i = 0; i < mine.ntests; i++) { items[k].off = mine.tests[i]->off; items[k].kind = 2; items[k++].p = mine.tests[i]; }
  for (int i = 0; i < mine.nlaws; i++) { items[k].off = mine.laws[i]->off; items[k].kind = 3; items[k++].p = mine.laws[i]; }
  for (int i = 0; i < mine.ntypes; i++) { items[k].off = mine.types[i]->off; items[k].kind = 4; items[k++].p = mine.types[i]; }
  qsort(items, nitems, sizeof(Item), item_cmp);
  for (int i = 0; i < nitems; i++) if (items[i].kind < 4) order_fn(items[i].p);

  ob = NULL; ol = ocap = line0 = 0; ind = 0; putn("", 0);
  int ntok; Tok *toks = lex(src, file, &ntok, 1);
  int module_off = 0;
  for (int i = 0; i < ntok; i++) if (toks[i].k != TK_NL) { module_off = toks[i].off; break; }
  /* where each use line and the effect line start; a use's comments go with it when uses are sorted */
  int use_off[33], nuo = 0, head_end = nitems ? items[0].off : INT_MAX;
  for (int i = 0; i < ntok && toks[i].off < head_end; i++)
    if (toks[i].k == TK_KW && (!strcmp(toks[i].s, "use") || !strcmp(toks[i].s, "effect")) && nuo < 33)
      use_off[nuo++] = toks[i].off;
  lead(module_off);
  put("module "); put(mine.module);
  flush_trailing(nuo ? use_off[0] : head_end);
  /* use lines, sorted, less those only a measure check works out needed (rule S19) */
  Module *me = mine.mods[0], *dm = done.mods[0];
  Use uses[32]; int nu = 0, nmeas = 0, nuse_cut = 0;
  for (int i = 0; i < me->nuses; i++) {
    int only = i < dm->nuses && !dm->use_other[i] && dm->use_nmeas[i] > 0;
    for (int j = 0; j < dm->use_nmeas[i] && only; j++) only = dm->use_meas[i][j]->dec_redundant;
    if (only) { nuse_cut++; continue; }
    uses[nu].path = me->uses[i]; uses[nu].alias = me->alias[i];
    uses[nu].c0 = ci;                                      /* own-line comments above it, then its trailing one */
    while (ci < ncm && cm[ci].off < use_off[i]) ci++;
    while (ci < ncm && cm[ci].off < (i + 1 < nuo ? use_off[i + 1] : head_end) && cm[ci].trailing) ci++;
    uses[nu].c1 = ci; nu++;
  }
  qsort(uses, nu, sizeof(Use), use_cmp);
  int after = ci;
  for (int i = 0; i < nu; i++) {
    nl_raw(0);
    for (int j = uses[i].c0; j < uses[i].c1; j++) if (!cm[j].trailing) { put(cm[j].text); nl_raw(0); }
    put("use "); put(uses[i].path);
    const char *last = strrchr(uses[i].path, '.'); last = last ? last + 1 : uses[i].path;
    if (strcmp(last, uses[i].alias)) { put(" as "); put(uses[i].alias); }
    for (int j = uses[i].c0; j < uses[i].c1; j++) if (cm[j].trailing) { putch(' '); put(cm[j].text); }
  }
  ci = after;
  if (me->declares_effect) { nl_raw(0); lead(use_off[nuo - 1]); put("effect"); flush_trailing(head_end); }
  for (int i = 0; i < nitems; i++) {
    nl_raw(0); nl_raw(0);
    lead(items[i].off);
    switch (items[i].kind) {
    case 0: {
      Fn *f = items[i].p, *d = find_fn(f->name);
      if (d && d->module) d = NULL;
      if (d && d->dec_redundant && f->decreases) nmeas++;
      item_fn(f, d);
      break;
    }
    case 1: item_const(items[i].p); break;
    case 2: item_test(items[i].p); break;
    case 3: item_law(items[i].p); break;
    default: item_type(items[i].p); break;
    }
    flush_trailing(i + 1 < nitems ? items[i + 1].off : INT_MAX);
  }
  if (ci < ncm) { nl_raw(0); nl_raw(0); lead(INT_MAX); }
  else nl_raw(0);
  while (ol >= 2 && ob[ol - 1] == '\n' && ob[ol - 2] == '\n') ob[--ol] = 0;   /* one line break at the end */

  if (write) {
    if (strcmp(ob, src)) {
      FILE *o = fopen(file, "w");
      if (!o || fputs(ob, o) < 0 || fclose(o)) die("can't write %s", file);
      fprintf(stderr, "%s: written in its one form", file);
      if (nmeas || nuse_cut) fprintf(stderr, "; left out %d measure(s) check works out and %d use line(s) only they needed", nmeas, nuse_cut);
      fprintf(stderr, "\n");
    }
  } else fputs(ob, stdout);
  return 0;
}
