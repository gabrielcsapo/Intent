/* Static checks: names, scopes, effects, exhaustiveness and the one-form rules. */
#include "ref.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
  const char *name;
  int level;          /* lambda nesting level where declared */
  int slot;
  int is_let;
  int used;
  Type *type;         /* declared type for params, else NULL */
  Fn *lambda;         /* let-bound lambda */
  int line, col;
} Entry;

static Entry scope[1024];
static int nscope;
static Fn *cur;            /* function whose frame we are allocating slots in */
static int level;
static unsigned cur_eff;   /* effects allowed here */
static const char *ctx;    /* "function", "contract", "constant", "test" */
static int strict_mode;
/* Which 'use' lines are needed, and whether only by written measures: fmt drops a use line
   that only measures it leaves out needed (rule S19). A measure check works out marks none. */
static Fn *measure_of; static int no_use_marks;
static void use_mark(Module *me, int i) {
  if (no_use_marks) return;
  me->use_used[i] = 1;
  if (!measure_of || me->use_nmeas[i] == 4) { me->use_other[i] = 1; return; }
  for (int k = 0; k < me->use_nmeas[i]; k++) if (me->use_meas[i][k] == measure_of) return;
  me->use_meas[i][me->use_nmeas[i]++] = measure_of;
}

/* Effects are named after the module that declares them ('effect' under its module line).
   The first seven keep fixed bits because the runtime's primitives carry them. */
static const char *effect_names[32] = {"console", "fs", "env", "clock", "net", "task", "ffi"};
static int neffects = 7;
unsigned effect_bit(const char *n) {
  for (int i = 0; i < neffects; i++) if (n == in(effect_names[i])) return 1u << i;
  if (neffects == 32) return 0;
  effect_names[neffects] = n;
  return 1u << neffects++;
}
int effect_count(void) { return neffects; }
const char *effect_name(int bit) { return effect_names[bit]; }
const char *effects_str(unsigned e) {
  static __thread char buf[512]; buf[0] = 0;
  for (int i = 0; i < neffects; i++) if (e & (1u << i)) { if (buf[0]) strcat(buf, ", "); strncat(buf, effect_names[i], 64); }
  return buf;
}

static Entry *lookup(const char *name) {
  for (int i = nscope - 1; i >= 0; i--) if (scope[i].name == name) return &scope[i];
  return NULL;
}

static Fn *find_const_q(const char *name) {
  for (int i = 0; i < prog.nconsts; i++) if (prog.consts[i]->name == name) return prog.consts[i];
  return NULL;
}
static Fn *find_const(const char *bare) { return find_const_q(qualify(cur_module, bare)); }

static Module *cur_mod(void) { return cur_module ? find_module(cur_module) : prog.mods[0]; }

/* text.words: find the module through this file's 'use' lines, then its member.
   1: a runtime primitive (n->bi set); 2: an Intent function or const (n is now an N_VAR); 0: error. */
static int measure_core;   /* rule S19: checking a measure check worked out */
static int resolve_qname(Node *n) {
  Module *me = cur_mod();
  int k = -1;
  for (int i = 0; i < me->nuses; i++) if (!strcmp(me->alias[i], n->name)) k = i;
  if (k < 0 && measure_core && n->name == in("list") && n->name2 == in("length")) {
    Fn *f = find_fn(in("list.length"));   /* the extern when list is loaded, else the primitive alone */
    n->bi = find_primitive("intent_list_length"); n->fn = f; return 1;
  }
  if (k < 0) {
    error_at(n->line, n->col, "'%s.%s' needs the line 'use %s' under the module line", n->name, n->name2, n->name);
    return 0;
  }
  use_mark(me, k);
  const char *q = qualify(me->uses[k], n->name2);
  Fn *f = find_fn(q), *c = f ? NULL : find_const_q(q);
  if (!f && !c) { error_at(n->line, n->col, "module '%s' has no '%s'", me->uses[k], n->name2); return 0; }
  if (f && f->is_extern && f->symbol) {
    int bi = find_primitive(f->symbol);
    if (bi >= 0) { n->bi = bi; n->fn = f; return 1; }
  }
  n->kind = N_VAR; n->fn = f ? f : c; n->is_const = c != NULL; n->slot = -1; n->name = n->fn->name;
  return 2;
}

static int declare(const char *name, int line, int col, int is_let, Type *type) {
  if (name == in("_")) return -1;
  Entry *e = lookup(name);
  if (e) error_at(line, col, "'%s' is already a name here (line %d); pick a new name, since shadowing gives one name two meanings", name, e->line);
  else if (resolve_fn(name) || find_const(name)) {
    Fn *t = resolve_fn(name); if (!t) t = find_const(name);
    error_at(line, col, "'%s' is already the name of a top-level %s (line %d); a parameter or local can't reuse it, so pick another name", name, t->is_const ? "constant" : "function", t->line);
  }
  else if (is_module_name(name)) error_at(line, col, "'%s' is a module name, so '%s.x' would have two readings; pick another name", name, name);
  if (nscope == 1024) die("scope too deep");
  Entry *n = &scope[nscope++];
  memset(n, 0, sizeof *n);
  n->name = name; n->level = level; n->slot = cur->nslots++; n->is_let = is_let; n->type = type;
  n->line = line; n->col = col;
  return n->slot;
}

static void pop_to(int mark) {
  while (nscope > mark) {
    Entry *e = &scope[--nscope];
    if (e->is_let && !e->used && !e->lambda)
      warn_at(e->line, e->col, "'%s' is never used; remove it or write 'let _ = ...' to drop a value on purpose", e->name);
    else if (e->is_let && !e->used)
      warn_at(e->line, e->col, "'%s' is never used", e->name);
  }
}

/* the module that a 'use' line of the file being checked names by this alias */
Module *use_target(const char *alias) {
  Module *me = cur_mod();
  for (int i = 0; i < me->nuses; i++)
    if (!strcmp(me->alias[i], alias)) { use_mark(me, i); return find_module(me->uses[i]); }
  return NULL;
}
/* a fix that says 'write net.Conn' counts as using 'use net', so the fix isn't told to remove it */
static void mark_use(const char *path) {
  Module *me = cur_mod();
  for (int i = 0; i < me->nuses; i++) if (me->uses[i] == path) use_mark(me, i);
}
/* the last part of a module path: net.http -> http */
static const char *last_part(const char *path) { const char *d = strrchr(path, '.'); return d ? d + 1 : path; }

/* A type or constructor declared in a module is named module.Name everywhere else, the way
   its functions are. A bare name is the current module's own, else the prelude's. */
static TypeDecl *resolve_type_name(const char *qual, const char *name, int line, int col) {
  if (qual) {
    Module *m = use_target(qual);
    if (!m) { error_at(line, col, "'%s.%s' needs the line 'use %s' under the module line", qual, name, qual); return NULL; }
    for (int i = 0; i < prog.ntypes; i++) if (prog.types[i]->module == m->path && prog.types[i]->name == name) return prog.types[i];
    error_at(line, col, "module '%s' has no type '%s'", m->path, name);
    return NULL;
  }
  TypeDecl *d = find_type_in(cur_module, name);
  if (d) return d;
  for (int i = 0; i < prog.ntypes; i++)
    if (prog.types[i]->name == name && prog.types[i]->module) {
      const char *a = last_part(prog.types[i]->module);
      mark_use(prog.types[i]->module);
      error_at(line, col, "'%s' is declared in module '%s'; write %s.%s", name, prog.types[i]->module, a, name);
      return NULL;
    }
  return NULL;
}
static Ctor *resolve_ctor(Node *n) {
  if (n->qual) {
    Module *m = use_target(n->qual);
    if (!m) { error_at(n->line, n->col, "'%s.%s' needs the line 'use %s' under the module line", n->qual, n->name, n->qual); return NULL; }
    for (int i = 0; i < prog.nctors; i++) if (prog.ctors[i]->owner->module == m->path && prog.ctors[i]->name == n->name) return prog.ctors[i];
    return NULL;
  }
  Ctor *c = find_ctor_in(cur_module, n->name);
  if (c) return c;
  for (int i = 0; i < prog.nctors; i++)
    if (prog.ctors[i]->name == n->name && prog.ctors[i]->owner->module) {
      const char *m = prog.ctors[i]->owner->module;
      mark_use(m);
      error_at(n->line, n->col, "'%s' is declared in module '%s'; write %s.%s", n->name, m, last_part(m), n->name);
      return NULL;
    }
  return NULL;
}

static void check_type_ref(Type *t, Fn *f, TypeDecl *td, int line) {
  if (!t) return;
  if (t->kind == TY_FN) {
    for (int i = 0; i < t->nargs; i++) check_type_ref(t->args[i], f, td, line);
    check_type_ref(t->ret, f, td, line);
    return;
  }
  if (t->resolved) { for (int j = 0; j < t->nargs; j++) check_type_ref(t->args[j], f, td, line); return; }
  static const char *core_types[] = {"Int", "Bool", "Text", "Unit", "List", NULL};
  static const int arity[] = {0, 0, 0, 0, 1};
  if (!t->qual) {
    for (int i = 0; core_types[i]; i++)
      if (t->name == in(core_types[i])) {
        if (t->nargs != arity[i]) error_at(line, 1, "type '%s' takes %d type argument(s)", t->name, arity[i]);
        for (int j = 0; j < t->nargs; j++) check_type_ref(t->args[j], f, td, line);
        t->resolved = 1;
        return;
      }
    if (f) for (int i = 0; i < f->ntparams; i++) if (f->tparams[i] == t->name) return;
    for (Fn *p = f ? f->parent : NULL; p; p = p->parent) for (int i = 0; i < p->ntparams; i++) if (p->tparams[i] == t->name) return;
    if (td) for (int i = 0; i < td->ntparams; i++) if (td->tparams[i] == t->name) return;
  }
  int before = prog.errors;
  TypeDecl *d = resolve_type_name(t->qual, t->name, line, 1);
  if (!d) { if (prog.errors == before) error_at(line, 1, "unknown type '%s'", t->name); return; }
  if (t->nargs != d->ntparams) error_at(line, 1, "type '%s' takes %d type argument(s)", d->qname, d->ntparams);
  t->name = d->qname; t->qual = NULL; t->resolved = 1;
  for (int j = 0; j < t->nargs; j++) check_type_ref(t->args[j], f, td, line);
}

static const char *static_ret(Node *n);   /* best-effort result type name */
int is_irrefutable_args(Node *p);
static void check_expr(Node *n);

static int is_irrefutable(Node *p) {
  if (p->kind == P_WILD || p->kind == P_BIND) return 1;
  if (p->kind == P_CTOR && p->ctor && p->ctor->owner->nctors == 1) {
    for (int i = 0; i < p->nkids; i++) if (!is_irrefutable(p->kids[i])) return 0;
    return 1;
  }
  return 0;
}

static void check_pattern(Node *p) {
  switch (p->kind) {
  case P_WILD: case P_INT: case P_TEXT: case P_BOOL: break;
  case P_BIND: p->slot = declare(p->name, p->line, p->col, 0, NULL); break;
  case P_CTOR: {
    int before = prog.errors;
    Ctor *c = resolve_ctor(p);
    if (!c) {
      if (prog.errors != before) return;
      TypeDecl *rt = p->qual ? NULL : find_type_in(cur_module, p->name);
      if (p->qual) {
        Module *m = use_target(p->qual);
        for (int i = 0; m && i < prog.ntypes; i++) if (prog.types[i]->module == m->path && prog.types[i]->name == p->name) rt = prog.types[i];
      }
      const char *wr = p->qual ? qualify(p->qual, p->name) : p->name;
      if (rt && rt->is_record) error_at(p->line, p->col, "'%s' is a record; bind it to a name and read its fields with '.'", wr);
      else if (rt && rt->opaque) error_at(p->line, p->col, "'%s' has no constructors to match; its module's functions read it", wr);
      else if (p->qual) error_at(p->line, p->col, "module '%s' has no constructor '%s'", p->qual, p->name);
      else error_at(p->line, p->col, "unknown constructor '%s'", p->name);
      return;
    }
    p->ctor = c;
    if (p->nkids != c->nfields)
      error_at(p->line, p->col, "'%s' has %d field(s), so its pattern needs %d", c->name, c->nfields, c->nfields);
    for (int i = 0; i < p->nkids; i++) check_pattern(p->kids[i]);
    break;
  }
  case P_LIST:
    for (int i = 0; i < p->nkids; i++) check_pattern(p->kids[i]);
    if (p->name2) p->slot2 = declare(p->name2, p->line, p->col, 0, NULL);
    break;
  default: break;
  }
}

static int same_pattern(Node *a, Node *b) {
  if (a->kind != b->kind) return 0;
  switch (a->kind) {
  case P_INT: case P_BOOL: return a->ival == b->ival;
  case P_TEXT: return a->name == b->name;
  case P_CTOR:
    if (a->name != b->name) return 0;
    for (int i = 0; i < a->nkids && i < b->nkids; i++) {
      int ia = is_irrefutable(a->kids[i]), ib = is_irrefutable(b->kids[i]);
      if (ia && ib) continue;
      if (ia != ib) return ia;          /* later case is narrower than an earlier catch-all: unreachable */
      if (!same_pattern(a->kids[i], b->kids[i])) return 0;
    }
    return 1;
  default: return 0;
  }
}

/* ---------- exhaustiveness over nested patterns (usefulness, Maranget 2007) ----------
   A pattern is a wildcard or a constructor of a family. Families: a type's constructors,
   Bool's two, a list's [] and x :: rest (so [a, b, ..r] is a :: b :: r), and literals,
   which never form a complete set. A match is exhaustive when no value vector escapes
   every row; when one does, the search builds it, so the message names a value. */
static char *xstrdup(const char *s) { size_t n = strlen(s) + 1; char *d = xalloc(n); memcpy(d, s, n); return d; }
enum { F_NONE, F_TYPE, F_BOOL, F_LIST, F_LIT };
typedef struct SP { int fam; TypeDecl *td; int tag; intptr_t key; int arity; struct SP **k; } SP;
static SP sp_wild = { F_NONE, NULL, 0, 0, 0, NULL };
static SP *sp_new(int fam, TypeDecl *td, int tag, intptr_t key, int arity) {
  SP *s = xalloc(sizeof(SP)); s->fam = fam; s->td = td; s->tag = tag; s->key = key; s->arity = arity;
  s->k = arity ? xalloc(sizeof(SP *) * arity) : NULL;
  return s;
}
static SP *sp_list(Node *p, int from) {
  if (from == p->nkids) return p->name2 ? &sp_wild : sp_new(F_LIST, NULL, 0, 0, 0);
  SP *s = sp_new(F_LIST, NULL, 1, 0, 2);
  s->k[0] = NULL; s->k[1] = sp_list(p, from + 1);
  return s;
}
static SP *sp_of(Node *p);
static void sp_fill_list(SP *s, Node *p, int from) {
  for (; from < p->nkids; from++) { s->k[0] = sp_of(p->kids[from]); s = s->k[1]; }
}
static SP *sp_of(Node *p) {
  switch (p->kind) {
  case P_CTOR: {
    if (!p->ctor) return &sp_wild;
    SP *s = sp_new(F_TYPE, p->ctor->owner, p->ctor->index, 0, p->ctor->nfields);
    for (int i = 0; i < s->arity; i++) s->k[i] = i < p->nkids ? sp_of(p->kids[i]) : &sp_wild;
    return s;
  }
  case P_BOOL: return sp_new(F_BOOL, NULL, (int)p->ival, 0, 0);
  case P_INT: return sp_new(F_LIT, NULL, 0, (intptr_t)p->ival, 0);
  case P_TEXT: return sp_new(F_LIT, NULL, 1, (intptr_t)p->name, 0);
  case P_LIST: { SP *s = sp_list(p, 0); sp_fill_list(s, p, 0); return s; }
  default: return &sp_wild;
  }
}
static int sp_nsig(SP *h) { return h->fam == F_TYPE ? h->td->nctors : h->fam == F_BOOL || h->fam == F_LIST ? 2 : -1; }
static int sp_arity(SP *h, int tag) { return h->fam == F_TYPE ? h->td->ctors[tag]->nfields : h->fam == F_LIST && tag == 1 ? 2 : 0; }

/* witness text for constructor 'tag' of family h, its arguments in w[0..arity) */
static char *sp_show(SP *h, int tag, char **w) {
  char buf[400];
  if (h->fam == F_BOOL) return xstrdup(tag ? "true" : "false");
  if (h->fam == F_LIST) {
    if (tag == 0) return xstrdup("[]");
    /* w[0] :: w[1]; w[1] is "[]", "[...]" or "_" */
    const char *r = w[1];
    if (!strcmp(r, "[]")) snprintf(buf, sizeof buf, "[%s]", w[0]);
    else if (r[0] == '[') snprintf(buf, sizeof buf, "[%s, %.*s]", w[0], (int)strlen(r) - 2, r + 1);
    else snprintf(buf, sizeof buf, "[%s, ..%s]", w[0], r);
    return xstrdup(buf);
  }
  Ctor *c = h->td->ctors[tag];
  if (!c->nfields) return xstrdup(c->name);
  size_t n = snprintf(buf, sizeof buf, "%s(", c->name);
  for (int i = 0; i < c->nfields && n < sizeof buf - 40; i++) n += snprintf(buf + n, sizeof buf - n, "%s%s", i ? ", " : "", w[i]);
  snprintf(buf + n, sizeof buf - n, ")");
  return xstrdup(buf);
}
static char *sp_any_other(SP *h, int *present) {
  /* a value of the family that no row names, shown with wildcards */
  if (h->fam == F_LIT) return xstrdup(h->tag ? "another text" : "another number");
  int n = sp_nsig(h);
  for (int t = 0; t < n; t++) if (!present[t]) {
    char *w[64]; int a = sp_arity(h, t);
    for (int i = 0; i < a && i < 64; i++) w[i] = "_";
    return sp_show(h, t, w);
  }
  return xstrdup("_");
}
/* returns 1 and fills out[0..n) when some value vector escapes every row */
static int sp_escape(SP ***rows, int m, int n, char **out, int depth) {
  if (n == 0) return m == 0;
  if (depth > 200) return 0;   /* deeper than any pattern written; treat as covered */
  SP *h = NULL;
  for (int i = 0; i < m; i++) if (rows[i][0]->fam != F_NONE) { h = rows[i][0]; break; }
  int nsig = h ? sp_nsig(h) : 0;
  int present[256] = {0}, npresent = 0;
  if (h && nsig > 0)
    for (int i = 0; i < m; i++) {
      SP *p = rows[i][0];
      if (p->fam == h->fam && (p->fam != F_TYPE || p->td == h->td) && p->tag < 256 && !present[p->tag]) { present[p->tag] = 1; npresent++; }
    }
  if (h && nsig > 0 && npresent == nsig) {
    for (int t = 0; t < nsig; t++) {
      int a = sp_arity(h, t);
      SP ***sub = xalloc(sizeof(SP **) * (m ? m : 1)); int sm = 0;
      for (int i = 0; i < m; i++) {
        SP *p = rows[i][0];
        if (p->fam == F_NONE) {
          SP **r = xalloc(sizeof(SP *) * (a + n));
          for (int j = 0; j < a; j++) r[j] = &sp_wild;
          for (int j = 1; j < n; j++) r[a + j - 1] = rows[i][j];
          sub[sm++] = r;
        } else if (p->fam == h->fam && p->tag == t && (p->fam != F_TYPE || p->td == h->td)) {
          SP **r = xalloc(sizeof(SP *) * (a + n));
          for (int j = 0; j < a; j++) r[j] = p->k[j];
          for (int j = 1; j < n; j++) r[a + j - 1] = rows[i][j];
          sub[sm++] = r;
        }
      }
      char **w = xalloc(sizeof(char *) * (a + n));
      if (sp_escape(sub, sm, a + n - 1, w, depth + 1)) {
        out[0] = sp_show(h, t, w);
        for (int j = 1; j < n; j++) out[j] = w[a + j - 1];
        return 1;
      }
    }
    return 0;
  }
  /* incomplete: only the rows with a wildcard first can catch the rest */
  SP ***sub = xalloc(sizeof(SP **) * (m ? m : 1)); int sm = 0;
  for (int i = 0; i < m; i++) if (rows[i][0]->fam == F_NONE) sub[sm++] = rows[i] + 1;
  char **w = xalloc(sizeof(char *) * (n ? n : 1));
  if (!sp_escape(sub, sm, n - 1, w, depth + 1)) return 0;
  out[0] = h ? sp_any_other(h, present) : xstrdup("_");
  for (int j = 1; j < n; j++) out[j] = w[j - 1];
  return 1;
}
/* the first value no case of the match catches, or NULL when every value is caught */
static char *match_gap(Node *n) {
  int m = n->nkids - 1;
  SP ***rows = xalloc(sizeof(SP **) * (m ? m : 1));
  for (int i = 0; i < m; i++) { rows[i] = xalloc(sizeof(SP *)); rows[i][0] = sp_of(n->kids[i + 1]->kids[0]); }
  char *w[1];
  return sp_escape(rows, m, 1, w, 0) ? w[0] : NULL;
}
/* the values of constructor k that no case catches, as one example, or NULL */
static char *ctor_gap(Node *n, TypeDecl *td, int k) {
  int m = n->nkids - 1, a = td->ctors[k]->nfields;
  SP ***rows = xalloc(sizeof(SP **) * (m ? m : 1)); int sm = 0;
  for (int i = 0; i < m; i++) {
    SP *p = sp_of(n->kids[i + 1]->kids[0]);
    if (p->fam == F_NONE || (p->fam == F_TYPE && p->td == td && p->tag == k)) {
      SP **r = xalloc(sizeof(SP *) * (a ? a : 1));
      for (int j = 0; j < a; j++) r[j] = p->fam == F_NONE ? &sp_wild : p->k[j];
      rows[sm++] = r;
    }
  }
  char **w = xalloc(sizeof(char *) * (a ? a : 1));
  if (!sp_escape(rows, sm, a, w, 0)) return NULL;
  if (!sm) return xstrdup(td->ctors[k]->name);
  SP h = { F_TYPE, td, k, 0, a, NULL };
  return sp_show(&h, k, w);
}

static void check_match(Node *n) {
  check_expr(n->kids[0]);
  int ncases = n->nkids - 1;
  TypeDecl *td = NULL;
  int any_ctor = 0, any_lit = 0, any_list = 0, any_bool = 0, catch_all = -1;
  for (int i = 1; i < n->nkids; i++) {
    Node *c = n->kids[i];
    int mark = nscope;
    check_pattern(c->kids[0]);
    check_expr(c->kids[1]);
    c->effectful = c->kids[1]->effectful;
    if (c->effectful) n->effectful = 1;
    pop_to(mark);
    Node *p = c->kids[0];
    if (p->kind == P_CTOR && p->ctor) {
      any_ctor = 1;
      if (td && p->ctor->owner != td) error_at(p->line, p->col, "'%s' belongs to %s, but this match is over %s", p->name, p->ctor->owner->name, td->name);
      td = p->ctor->owner;
    }
    if (p->kind == P_INT || p->kind == P_TEXT) any_lit = 1;
    if (p->kind == P_LIST) any_list = 1;
    if (p->kind == P_BOOL) any_bool = 1;
    if (p->kind == P_WILD || p->kind == P_BIND) {
      if (catch_all >= 0) error_at(p->line, p->col, "this case can never match; an earlier case already matches everything");
      catch_all = i;
    } else if (catch_all >= 0) error_at(p->line, p->col, "this case can never match; the catch-all above it must be last");
    for (int j = 1; j < i; j++)
      if (same_pattern(n->kids[j]->kids[0], p)) { error_at(p->line, p->col, "this case can never match; line %d already covers it", n->kids[j]->line); break; }
  }
  (void)ncases;
  if (any_ctor && td) {
    if (catch_all >= 0 && td->nctors > 1) {
      /* Name the cases that replace the catch-all, so the fix is in the message. */
      const char *qual = NULL;
      for (int i = 1; i < n->nkids; i++) { Node *p = n->kids[i]->kids[0]; if (p->kind == P_CTOR && p->qual) qual = p->qual; }
      char fix[600]; fix[0] = 0;
      for (int k = 0; k < td->nctors; k++) {
        int covered = 0;
        for (int i = 1; i < n->nkids; i++) {
          Node *p = n->kids[i]->kids[0];
          if (p->kind == P_CTOR && p->ctor == td->ctors[k] && is_irrefutable_args(p)) covered = 1;
        }
        if (covered || strlen(fix) > 450) continue;
        Ctor *c = td->ctors[k];
        if (fix[0]) strcat(fix, " and ");
        strcat(fix, "'case ");
        if (qual) { strcat(fix, qual); strcat(fix, "."); }
        strcat(fix, c->name);
        if (c->nfields > 0) { strcat(fix, "("); for (int f = 0; f < c->nfields; f++) strcat(fix, f ? ", _" : "_"); strcat(fix, ")"); }
        strcat(fix, " then ...'");
      }
      error_at(n->kids[catch_all]->line, n->kids[catch_all]->col,
               "a match over %s lists every constructor instead of '_', so a new constructor can't slip through unhandled; replace this case with %s",
               td->name, fix);
    }
    char missing[512]; missing[0] = 0;
    for (int k = 0; k < td->nctors; k++) {
      char *gap = ctor_gap(n, td, k);   /* nested cases count: Ok(Some(x)) and Ok(None) cover Ok */
      if (gap) { if (missing[0]) strncat(missing, ", ", 500 - strlen(missing)); strncat(missing, gap, 500 - strlen(missing)); }
    }
    if (missing[0]) error_at(n->line, n->col, "this match over %s doesn't handle: %s", td->name, missing);
    /* A match whose cases only say true or false for each constructor is a
       constructor test; there is one way to write it. */
    int trues = 0, falses = 0, plain = catch_all < 0; Node *odd_t = NULL, *odd_f = NULL;
    for (int i = 1; plain && i < n->nkids; i++) {
      Node *p = n->kids[i]->kids[0], *b = n->kids[i]->kids[1];
      if (p->kind != P_CTOR || !is_irrefutable_args(p) || b->kind != N_BOOL) { plain = 0; break; }
      if (b->ival) { trues++; odd_t = p; } else { falses++; odd_f = p; }
    }
    if (plain && td->nctors > 1 && (trues == 1 || falses == 1)) {
      const char *x = node_src(n->kids[0]);
      if (trues == 1) error_at(n->line, n->col, "this match only tests for one constructor; write %s is %s", x, odd_t->name);
      else error_at(n->line, n->col, "this match only tests for one constructor; write not (%s is %s)", x, odd_f->name);
    }
  } else if (catch_all < 0 && !match_gap(n)) {
    /* every value is caught by nested cases, as [] and [Some(x), ..r] and [None, ..r] */
  } else if (any_bool && catch_all < 0) {
    int t = 0, f = 0;
    for (int i = 1; i < n->nkids; i++) { Node *p = n->kids[i]->kids[0]; if (p->kind == P_BOOL) { if (p->ival) t = 1; else f = 1; } }
    if (!(t && f)) error_at(n->line, n->col, "this match over Bool needs both 'case true' and 'case false'");
  } else if (any_lit && catch_all < 0) {
    error_at(n->line, n->col, "a match on numbers or text ends with 'case _ then ...' (or a name) for everything else");
  } else if (any_list && catch_all < 0) {
    char *gap = match_gap(n);
    if (gap) error_at(n->line, n->col, "this match over a list doesn't handle: %s", gap);
  }
}

int is_irrefutable_args(Node *p) {
  for (int i = 0; i < p->nkids; i++) if (!is_irrefutable(p->kids[i])) return 0;
  return 1;
}

/* A loop shaped like the right side of a law that a module states, where the left side
   calls that module's function, is written as that call (the law's left side). */
static void check_law_loop(Node *n) {
  if (cur && cur->is_law) return;
  const char *here = cur_module ? cur_module : prog.module;
  LawBind b;
  Fn *law = law_match(n, here, 1, &b);
  if (!law || !law_names_call(law)) return;
  const char *lm = law_module(law), *alias = NULL;
  Module *me = cur_mod();
  for (int i = 0; i < me->nuses; i++) if (me->uses[i] == lm) alias = me->alias[i];
  if (!alias) { alias = strrchr(lm, '.'); alias = alias ? alias + 1 : lm; }
  char *head = law_head(law, alias), *fix = law_fix(law, &b, alias, n);
  error_at(n->line, n->col, "this loop rebuilds %s; write %s", head, fix);
  free(head); free(fix);
}

static int has_lambda(Node *n) {
  if (!n) return 0;
  if (n->kind == N_LAMBDA) return 1;
  for (int i = 0; i < n->nkids; i++) if (has_lambda(n->kids[i])) return 1;
  return 0;
}
static int uses_param(Node *n, int slot) {
  if (!n) return 0;
  if (n->kind == N_VAR && !n->fn && n->depth == 0 && n->slot == slot) return 1;
  for (int i = 0; i < n->nkids; i++) if (uses_param(n->kids[i], slot)) return 1;
  return 0;
}

static void mark_heap_frames(void) {
  for (Fn *f = cur; f; f = f->parent) f->heap_frame = 1;
}

static unsigned callee_effects(Node *callee, int *known) {
  *known = 1;
  if (callee->kind == N_VAR && callee->fn && !callee->is_const) return callee->fn->effects;
  if (callee->kind == N_QNAME && callee->bi >= 0) return builtins[callee->bi].effect;
  if (callee->kind == N_VAR && callee->slot >= 0) {
    Entry *e = NULL;
    for (int i = nscope - 1; i >= 0; i--) if (scope[i].name == callee->name) { e = &scope[i]; break; }
    if (e && e->type && e->type->kind == TY_FN) return e->type->effects;
    if (e && e->lambda) return e->lambda->effects;
  }
  if (callee->kind == N_LAMBDA) return callee->fn->effects;
  *known = 0;
  return 0;
}

static void need_effects(Node *at, unsigned need, const char *what) {
  unsigned missing = need & ~cur_eff;
  if (!missing) return;
  if (!strcmp(ctx, "function"))
    error_at(at->line, at->col, "%s uses %s; add 'uses %s' to this function's signature", what, effects_str(missing), effects_str(missing));
  else
    error_at(at->line, at->col, "%s uses %s, but a %s must be pure", what, effects_str(missing), ctx);
}

static void check_lambda(Node *n) {
  Fn *f = n->fn;
  f->parent = cur;
  mark_heap_frames();
  Fn *save = cur; unsigned save_eff = cur_eff; const char *save_ctx = ctx;
  int mark = nscope;
  cur = f; level++;
  cur_eff = f->effects;
  ctx = "function";
  check_type_ref(f->ret, f, NULL, n->line);
  for (int i = 0; i < f->nparams; i++) { check_type_ref(f->ptypes[i], f, NULL, n->line); declare(f->pnames[i], n->line, n->col, 0, f->ptypes[i]); }
  check_expr(f->body);
  /* eta form fn (x) -> T = g(x) is fine; the hash treats it as g */
  pop_to(mark);
  level--;
  cur = save; cur_eff = save_eff; ctx = save_ctx;
  if (f->effects & ~cur_eff) need_effects(n, f->effects, "this function value");
}

static void check_call(Node *n) {
  Node *callee = n->kids[0];
  int nargs = n->nkids - 1;
  if (callee->kind == N_QNAME) {
    int r = resolve_qname(callee);
    if (!r) { for (int i = 1; i < n->nkids; i++) check_expr(n->kids[i]); return; }
  }
  if (callee->kind == N_QNAME) {
    int bi = callee->bi;
    Builtin *b = &builtins[bi];
    if (b->arity != nargs) error_at(n->line, n->col, "%s.%s takes %d argument(s), not %d", b->module, b->name, b->arity, nargs);
    if (b->effect) need_effects(n, b->effect, node_src(callee));
    for (int i = 1; i < n->nkids; i++) check_expr(n->kids[i]);
    if (b->higher_order) {
      for (int i = 1; i < n->nkids; i++) {
        Node *a = n->kids[i];
        if (a->kind == N_LAMBDA && a->fn->effects && b->effect == 0)
          error_at(a->line, a->col, "%s.%s takes a pure function; loop with 'for' to run effects for each item", b->module, b->name);
        if (a->kind == N_VAR && a->fn && a->fn->effects && b->effect == 0)
          error_at(a->line, a->col, "%s.%s takes a pure function, but '%s' uses %s", b->module, b->name, a->name, effects_str(a->fn->effects));
      }
    }
    n->effectful = b->effect != 0;
    for (int i = 1; i < n->nkids; i++) if (n->kids[i]->effectful) n->effectful = 1;
    return;
  }
  check_expr(callee);
  for (int i = 1; i < n->nkids; i++) check_expr(n->kids[i]);
  if (callee->kind == N_VAR && callee->fn && !callee->is_const) {
    Fn *f = callee->fn;
    n->fn = f;
    if (f->nparams != nargs) error_at(n->line, n->col, "'%s' takes %d argument(s), not %d", f->name, f->nparams, nargs);
    /* a function passed in may only use the effects its parameter's type allows */
    for (int i = 1; i < n->nkids && i - 1 < f->nparams; i++) {
      Type *pt = f->ptypes[i - 1];
      if (!pt || pt->kind != TY_FN) continue;
      Node *a = n->kids[i];
      unsigned ae = 0; const char *what = NULL;
      if (a->kind == N_LAMBDA && a->fn) { ae = a->fn->effects; what = "this function"; }
      else if (a->kind == N_VAR && a->fn && !a->is_const) { ae = a->fn->effects; what = a->name; }
      else if (a->kind == N_VAR) { Entry *e = lookup(a->name); if (e && e->type && e->type->kind == TY_FN) { ae = e->type->effects; what = a->name; } }
      if (ae & ~pt->effects)
        error_at(a->line, a->col, "'%s' takes %s, and %s uses %s; loop with 'for' to run effects for each item",
                 f->name, pt->effects ? "a function with fewer effects" : "a pure function", what, effects_str(ae & ~pt->effects));
    }
  }
  int known;
  unsigned e = callee_effects(callee, &known);
  if (e) need_effects(n, e, callee->kind == N_VAR ? callee->name : "this call");
  n->effectful = e != 0;
  for (int i = 0; i < n->nkids; i++) if (n->kids[i]->effectful) n->effectful = 1;
}

static Ctor *record_with_fields(Node **inits, int n, int from) {
  for (int t = 0; t < prog.ntypes; t++) {
    TypeDecl *td = prog.types[t];
    if (!td->is_record) continue;
    Ctor *c = td->ctors[0];
    int ok = 1;
    for (int i = from; i < n && ok; i++) {
      int found = 0;
      for (int k = 0; k < c->nfields; k++) if (c->fnames[k] == inits[i]->name) found = 1;
      if (!found) ok = 0;
    }
    if (ok) return c;
  }
  return NULL;
}

static void check_block(Node *n) {
  int mark = nscope;
  for (int i = 0; i < n->nkids; i++) {
    Node *s = n->kids[i];
    int last = i == n->nkids - 1;
    if (s->kind == N_LET) {
      check_expr(s->kids[0]);
      s->effectful = s->kids[0]->effectful || s->ival;
      if (s->ival) {
        cur->has_try = 1; s->effectful = 1;
        Node *c = s->kids[0];
        const char *got = NULL;
        if (c->kind == N_CALL && c->fn && c->fn->ret) got = c->fn->ret->name;
        else if (c->kind == N_CALL && c->kids[0]->kind == N_QNAME && c->kids[0]->bi >= 0 && builtins[c->kids[0]->bi].ret) got = in(builtins[c->kids[0]->bi].ret);
        const char *want = cur->ret && cur->ret->kind == TY_NAMED ? cur->ret->name : NULL;
        if (got && got != in("Result") && got != in("Option"))
          error_at(s->line, s->col, "'try' takes a call that returns a Result or an Option, and this one returns %s", got);
        else if (got && want && got != want)
          error_at(s->line, s->col, "'try' on %s needs a function that returns %s, but '%s' returns %s", got, got, cur->name ? cur->name : "this function", want);
      }
      if (s->name == in("_")) s->slot = -1;
      else {
        s->slot = declare(s->name, s->line, s->col, 1, NULL);
        if (s->kids[0]->kind == N_LAMBDA) scope[nscope - 1].lambda = s->kids[0]->fn;
      }
    } else {
      check_expr(s);
      if (!last) {
        const char *r = static_ret(s);
        if (r && r != in("Unit"))
          error_at(s->line, s->col, "this statement's value (%s) would be thrown away; use it, or write 'let _ = ...' to drop it on purpose", r);
      }
    }
    if (s->effectful) n->effectful = 1;
  }
  pop_to(mark);
}

static void check_expr0(Node *n) {
  if (!n) return;
  switch (n->kind) {
  case N_INT: case N_TEXT: case N_BOOL: case N_UNIT: break;
  case N_RESULT:
    if (cur->result_slot < 0) cur->result_slot = cur->nslots++;
    n->slot = cur->result_slot; n->depth = 0;
    break;
  case N_INTERP: case N_LIST: case N_CONCAT:
    for (int i = 0; i < n->nkids; i++) { check_expr(n->kids[i]); if (n->kids[i]->effectful) n->effectful = 1; }
    break;
  case N_VAR: {
    if (n->fn) break;   /* resolved through a module */
    Entry *e = lookup(n->name);
    if (e) { e->used = 1; n->slot = e->slot; n->depth = level - e->level; break; }
    Fn *f = resolve_fn(n->name);
    if (f) { n->fn = f; break; }
    Fn *c = find_const(n->name);
    if (c) { n->fn = c; n->is_const = 1; break; }
    if (n->name == in("print")) error_at(n->line, n->col, "printing is console.write_line(text), with 'uses console'");
    else if (is_module_name(n->name)) error_at(n->line, n->col, "'%s' is a module; name a member, as in %s.something", n->name, n->name);
    else error_at(n->line, n->col, "unknown name '%s'", n->name);
    break;
  }
  case N_QNAME: {
    int r = resolve_qname(n);
    if (r == 2) break;
    if (r == 1) {
      int bi = n->bi;
      if (builtins[bi].effect) need_effects(n, builtins[bi].effect, node_src(n));
    }
    break;
  }
  case N_CTOR: {
    int before = prog.errors;
    Ctor *c = resolve_ctor(n);
    if (!c) {
      if (prog.errors != before) break;
      TypeDecl *td = n->qual ? NULL : find_type_in(cur_module, n->name);
      if (n->qual) {
        Module *m = use_target(n->qual);
        for (int i = 0; m && i < prog.ntypes; i++) if (prog.types[i]->module == m->path && prog.types[i]->name == n->name) td = prog.types[i];
      }
      const char *wr = n->qual ? qualify(n->qual, n->name) : n->name;
      if (td && td->is_record) error_at(n->line, n->col, "'%s' is a record; build it with %s { field: value, ... }", wr, wr);
      else if (td && td->opaque) error_at(n->line, n->col, "'%s' has no constructors; its module's functions make one", wr);
      else if (n->qual) error_at(n->line, n->col, "module '%s' has no constructor '%s'", n->qual, n->name);
      else error_at(n->line, n->col, "unknown constructor '%s'", n->name);
      break;
    }
    n->ctor = c;
    if (n->nkids != c->nfields)
      error_at(n->line, n->col, "'%s' takes %d value(s), not %d", c->name, c->nfields, n->nkids);
    for (int i = 0; i < n->nkids; i++) { check_expr(n->kids[i]); if (n->kids[i]->effectful) n->effectful = 1; }
    break;
  }
  case N_RECORD: {
    int before = prog.errors;
    TypeDecl *td = resolve_type_name(n->qual, n->name, n->line, n->col);
    if (!td || !td->is_record) {
      if (prog.errors != before) break;
      if (find_ctor_in(cur_module, n->name)) error_at(n->line, n->col, "'%s' is a constructor; write %s(...)", n->name, n->name);
      else error_at(n->line, n->col, "unknown record type '%s'", n->name);
      break;
    }
    Ctor *c = td->ctors[0];
    n->ctor = c;
    Node **ordered = xalloc(sizeof(Node *) * c->nfields);
    for (int i = 0; i < n->nkids; i++) {
      Node *fi = n->kids[i];
      int k;
      for (k = 0; k < c->nfields; k++) if (c->fnames[k] == fi->name) break;
      if (k == c->nfields) { error_at(fi->line, fi->col, "%s has no field '%s'", td->name, fi->name); continue; }
      if (ordered[k]) error_at(fi->line, fi->col, "field '%s' is given twice", fi->name);
      ordered[k] = fi;
      check_expr(fi->kids[0]);
      if (fi->kids[0]->effectful) n->effectful = 1;
    }
    for (int k = 0; k < c->nfields; k++)
      if (!ordered[k]) error_at(n->line, n->col, "%s needs field '%s'; every field is given, there are no defaults", td->name, c->fnames[k]);
    n->kids = ordered; n->nkids = c->nfields;
    for (int k = 0; k < c->nfields; k++) if (!n->kids[k]) { n->nkids = 0; break; }
    break;
  }
  case N_FIELD: {
    check_expr(n->kids[0]);
    n->effectful = n->kids[0]->effectful;
    int count = 0; Ctor *only = NULL; int idx = -1;
    for (int t = 0; t < prog.ntypes; t++) {
      TypeDecl *td = prog.types[t];
      if (!td->is_record) continue;
      for (int k = 0; k < td->ctors[0]->nfields; k++)
        if (td->ctors[0]->fnames[k] == n->name) { count++; only = td->ctors[0]; idx = k; }
    }
    if (!count) error_at(n->line, n->col, "no record has a field named '%s'", n->name);
    if (count == 1) { n->ctor = only; n->field_index = idx; }
    break;
  }
  case N_UPDATE: {
    check_expr(n->kids[0]);
    for (int i = 1; i < n->nkids; i++) {
      check_expr(n->kids[i]->kids[0]);
      for (int j = 1; j < i; j++) if (n->kids[j]->name == n->kids[i]->name) error_at(n->kids[i]->line, n->kids[i]->col, "field '%s' is given twice", n->kids[i]->name);
    }
    if (!record_with_fields(n->kids, n->nkids, 1)) error_at(n->line, n->col, "no record has all of these fields");
    for (int i = 0; i < n->nkids; i++) if (n->kids[i]->effectful || (i && n->kids[i]->kids[0]->effectful)) n->effectful = 1;
    break;
  }
  case N_CALL: check_call(n); break;
  case N_BIN: case N_NOT: case N_NEG: case N_IF: case N_RANGE:
    for (int i = 0; i < n->nkids; i++) { check_expr(n->kids[i]); if (n->kids[i]->effectful) n->effectful = 1; }
    if (n->kind == N_IF || n->kind == N_NOT || (n->kind == N_BIN && (n->ival == OP_AND || n->ival == OP_OR))) {
      Node *c = n->kids[0];
      const char *r = static_ret(c);
      if (r && r != in("Bool")) error_at(c->line, c->col, "this condition is %s, not Bool; there are no implicit conversions (write 'x != 0' for a number)", r);
      if (n->kind == N_BIN) { r = static_ret(n->kids[1]); if (r && r != in("Bool")) error_at(n->kids[1]->line, n->kids[1]->col, "'%s' needs Bool on both sides, not %s", n->ival == OP_AND ? "and" : "or", r); }
    }
    break;
  case N_MATCH: check_match(n); break;
  case N_IS:
    check_expr(n->kids[0]);
    n->effectful = n->kids[0]->effectful;
    int before = prog.errors;
    n->ctor = resolve_ctor(n);
    if (!n->ctor) { if (prog.errors == before) error_at(n->line, n->col, "no constructor named '%s'", n->name); }
    else if (n->ctor->owner->nctors == 1) error_at(n->line, n->col, "%s has only one constructor, so '%s is %s' is always true", n->ctor->owner->name, node_src(n->kids[0]), n->name);
    break;
  case N_DO: check_block(n); break;
  case N_FOR: {
    check_expr(n->kids[0]);
    if (n->kids[0]->kind == N_TEXT || n->kids[0]->kind == N_INTERP || static_ret(n->kids[0]) == in("Text"))
      error_at(n->kids[0]->line, n->kids[0]->col, "text isn't iterable by itself; write text.bytes(t), text.chars(t) or text.split(t, \"\\n\")");
    if (n->kids[1]) check_expr(n->kids[1]);
    int mark = nscope;
    n->slot = declare(n->name, n->line, n->col, 0, NULL);
    if (n->name2) n->slot2 = declare(n->name2, n->line, n->col, 0, NULL);
    check_block(n->kids[2]);
    pop_to(mark);
    for (int i = 0; i < 3; i++) if (n->kids[i] && n->kids[i]->effectful) n->effectful = 1;
    if (!n->name2) {
      /* a loop without fold is for effects; its body must be Unit */
      Node *last = n->kids[2]->kids[n->kids[2]->nkids - 1];
      const char *r = static_ret(last);
      if (r && r != in("Unit")) error_at(last->line, last->col, "a 'for' without 'fold' runs for effects, so its body ends in Unit; add 'fold acc = ...' to build a value");
    }
    check_law_loop(n);
    break;
  }
  case N_LAMBDA: check_lambda(n); break;
  default: break;
  }
}

/* Semantics rule S1: one effect per expression. The parts of one expression (a call's
   function and arguments, an operator's operands, the items of a list, record, update,
   interpolation or range, a loop's source and starting value) have no order a reader can
   see, and the hash reorders them. So at most one part may perform an effect; the parts
   that are pure are computed first, then the one with the effect. 'and', 'or', 'if',
   'match' and 'do' are sequences and keep their order. */
static Node *effect_part(Node *n, int i) {
  if (n->kind == N_RECORD) return n->kids[i] ? n->kids[i]->kids[0] : NULL;
  if (n->kind == N_UPDATE && i > 0) return n->kids[i]->kids[0];
  return n->kids[i];
}
static void one_effect_rule(Node *n) {
  int lim = n->nkids;
  switch (n->kind) {
  case N_BIN: if (n->ival == OP_AND || n->ival == OP_OR) return; break;
  case N_CALL: case N_CTOR: case N_RECORD: case N_LIST: case N_INTERP: case N_CONCAT:
  case N_UPDATE: case N_RANGE: break;
  case N_FOR: lim = 2; break;
  default: return;
  }
  Node *first = NULL;
  for (int i = 0; i < lim; i++) {
    Node *k = effect_part(n, i);
    if (!k || !k->effectful) continue;
    if (!first) { first = k; continue; }
    error_at(k->line, k->col, "'%s' and '%s' both have effects inside one expression, so their order isn't visible; "
             "put the first on its own line, as 'let x = %s', and use x here", node_src(first), node_src(k), node_src(first));
    return;
  }
}
static void check_expr(Node *n) {
  check_expr0(n);
  if (n) one_effect_rule(n);
}

/* Best-effort result type names, only for the simple cases the checks need. */
static const char *static_ret(Node *n) {
  switch (n->kind) {
  case N_INT: return in("Int");
  case N_TEXT: case N_INTERP: return in("Text");
  case N_BOOL: return in("Bool");
  case N_UNIT: return in("Unit");
  case N_LIST: return in("List");
  case N_RECORD: case N_CTOR: return n->ctor ? n->ctor->owner->name : NULL;
  case N_BIN:
    if (n->ival == OP_ADD || n->ival == OP_SUB || n->ival == OP_MUL) return in("Int");
    if (n->ival == OP_CAT) return NULL;
    return in("Bool");
  case N_NOT: case N_IS: return in("Bool");
  case N_NEG: return in("Int");
  case N_CALL:
    if (n->kids[0]->kind == N_QNAME && n->kids[0]->bi >= 0) return builtins[n->kids[0]->bi].ret ? in(builtins[n->kids[0]->bi].ret) : NULL;
    if (n->fn && n->fn->ret && n->fn->ret->kind == TY_NAMED) {
      for (int i = 0; i < n->fn->ntparams; i++) if (n->fn->tparams[i] == n->fn->ret->name) return NULL;
      return n->fn->ret->name;
    }
    return NULL;
  case N_VAR:
    if (n->fn && n->is_const && n->fn->ret->kind == TY_NAMED) return n->fn->ret->name;
    return NULL;
  default: return NULL;
  }
}

static void begin_fn(Fn *f, unsigned eff, const char *c) {
  cur = f; level = 0; nscope = 0; cur_eff = eff; ctx = c;
  f->result_slot = -1;
}

static void check_fn(Fn *f) {
  cur_module = f->module; set_cur_file(f->src_file);
  begin_fn(f, f->effects, "function");
  check_type_ref(f->ret, f, NULL, f->line);
  for (int i = 0; i < f->nparams; i++) { check_type_ref(f->ptypes[i], f, NULL, f->line); declare(f->pnames[i], f->line, 1, 0, f->ptypes[i]); }
  if (!f->is_extern && !f->is_test && f->nparams == 0 && f->effects == 0)
    error_at(f->line, 1, "'%s' is pure and takes no parameters, so it's a constant: write 'const %s: Type = ...'", f->name, f->name);
  cur_eff = 0; ctx = "contract";
  for (int i = 0; i < f->nreq; i++) check_expr(f->requires[i]);
  for (int i = 0; i < f->nens; i++) check_expr(f->ensures[i]);
  if (f->decreases) { measure_of = f; check_expr(f->decreases); measure_of = NULL; }
  if (f->is_extern) {
    int bi = find_primitive(f->symbol);
    if (bi >= 0) {   /* one of the runtime's primitives: any types, its own effect */
      if (builtins[bi].arity != f->nparams) error_at(f->line, 1, "primitive '%s' takes %d parameter(s), not %d", f->symbol, builtins[bi].arity, f->nparams);
      if (builtins[bi].effect != f->effects)
        error_at(f->line, 1, "primitive '%s' %s%s, so the extern must say %s%s", f->symbol, builtins[bi].effect ? "uses " : "is pure", effects_str(builtins[bi].effect),
                 builtins[bi].effect ? "'uses " : "no 'uses'", builtins[bi].effect ? effects_str(builtins[bi].effect) : "");
    } else {         /* a C function */
      if (!strncmp(f->symbol, "intent_", 7)) error_at(f->line, 1, "the runtime has no primitive '%s'", f->symbol);
      if (!(f->effects & (1u << 6))) error_at(f->line, 1, "an extern C function must say 'uses ffi'");
      for (int i = 0; i < f->nparams; i++) {
        const char *t = f->ptypes[i]->name;
        if (t != in("Int") && t != in("Bool") && t != in("Text")) error_at(f->line, 1, "C extern parameters are Int, Bool or Text");
      }
      const char *t = f->ret->name;
      if (t != in("Int") && t != in("Bool") && t != in("Text") && t != in("Unit")) error_at(f->line, 1, "a C extern returns Int, Bool, Text or Unit");
    }
  }
  /* examples see no parameters */
  int mark = nscope;
  int saved = nscope; Entry keep[64]; if (saved > 64) die("too many parameters");
  memcpy(keep, scope, sizeof(Entry) * saved);   /* a lambda in an example declares names over these */
  nscope = 0;
  ctx = "example"; cur_eff = 0;
  for (int i = 0; i < f->nex; i++) {
    check_expr(f->examples[i]);
    const char *r = static_ret(f->examples[i]);
    if (r && r != in("Bool")) error_at(f->examples[i]->line, f->examples[i]->col, "an example is a Bool, usually 'call(...) == expected'");
  }
  memcpy(scope, keep, sizeof(Entry) * saved); nscope = saved; (void)mark;
  ctx = f->is_test ? "test" : "function";
  cur_eff = f->is_test ? 0 : f->effects;
  if (f->body) check_expr(f->body);
  if (f->is_test && f->body) {
    const char *r = static_ret(f->body);
    if (r && r != in("Bool")) error_at(f->line, 1, "a test is a Bool expression");
  }
  pop_to(0);
  if (strict_mode && !f->module && !f->is_extern && !f->is_test && f->effects == 0 && f->nens == 0)
    warn_at(f->line, 1, "'%s' has no 'ensures', so nothing says what it promises", f->name);
}

static void check_law(Fn *f) {
  check_fn(f);
  set_cur_file(f->src_file);
  Node *e = f->body;
  if (!e || e->kind != N_BIN || e->ival != OP_EQ) { error_at(f->line, 1, "a law is one equation, A == B, where B means A"); return; }
  for (int i = 0; i < prog.nlaws && prog.laws[i] != f; i++) if (prog.laws[i]->name == f->name) error_at(f->line, 1, "law '%s' is defined twice", f->name);
  Node *a = e->kids[0], *b = e->kids[1];
  if (has_lambda(a) || has_lambda(b)) error_at(f->line, 1, "a law has no 'fn' inside it; take the function as a parameter");
  if (f->nparams > 16 || f->nslots >= LAW_MAXSLOTS) error_at(f->line, 1, "this law has too many names");
  for (int i = 0; i < f->nparams && i < 16; i++) {
    if (uses_param(a, i) && !uses_param(b, i)) error_at(f->line, 1, "'%s' is on the left of law '%s' but not on the right, so the right side can't say what it is", f->pnames[i], f->name);
    if (!uses_param(a, i) && !uses_param(b, i)) error_at(f->line, 1, "law '%s' never uses '%s'", f->name, f->pnames[i]);
  }
}

/* use lines: each one used, sorted, no repeats, 'as' only to settle a clash; effects declared */
static int mentions(Type *t, const char *qname) {
  if (!t) return 0;
  if (t->kind == TY_NAMED && t->name == qname) return 1;
  for (int i = 0; i < t->nargs; i++) if (mentions(t->args[i], qname)) return 1;
  return mentions(t->ret, qname);
}
/* type Dict[K, V] with no '=' has no constructors, so its values come from primitive
   externs of its own module, one of which has to return it. */
static void check_opaque(void) {
  for (int i = 0; i < prog.ntypes; i++) {
    TypeDecl *td = prog.types[i];
    if (!td->opaque) continue;
    int made = 0;
    for (int j = 0; j < prog.nfns && !made; j++) {
      Fn *f = prog.fns[j];
      if (f->is_extern && f->module == td->module && f->symbol && !strncmp(f->symbol, "intent_", 7) && mentions(f->ret, td->qname)) made = 1;
    }
    cur_module = td->module; set_cur_file(td->file);
    if (!made) error_at(td->line, 1, "nothing makes a '%s': a type with no '=' gets its values from a primitive extern of its own module, and none returns it", td->name);
  }
}

static void check_modules(void) {
  for (int m = 0; m < prog.nmods; m++) {
    Module *me = prog.mods[m];
    set_cur_file(me->file);
    for (int i = 0; i < me->nuses; i++) {
      if (!me->use_used[i]) error_at(me->use_line[i], 1, "'use %s' is never used; remove it", me->uses[i]);
      if (i && strcmp(me->uses[i - 1], me->uses[i]) >= 0)
        error_at(me->use_line[i], 1, "'use' lines are sorted and listed once: put 'use %s' before 'use %s'", me->uses[i], me->uses[i - 1]);
      const char *last = strrchr(me->uses[i], '.'); last = last ? last + 1 : me->uses[i];
      int clash = 0;
      for (int j = 0; j < me->nuses; j++) {
        const char *l2 = strrchr(me->uses[j], '.'); l2 = l2 ? l2 + 1 : me->uses[j];
        if (j != i && !strcmp(l2, last)) clash = 1;
      }
      if (strcmp(me->alias[i], last) && !clash)
        error_at(me->use_line[i], 1, "'as' is only for two modules whose names end the same; write 'use %s'", me->uses[i]);
      if (!strcmp(me->alias[i], last) && clash)
        error_at(me->use_line[i], 1, "two used modules end in '%s'; give each one a name with 'as'", last);
    }
  }
  unsigned declared = 0;
  for (int m = 0; m < prog.nmods; m++) if (prog.mods[m]->declares_effect) declared |= effect_bit(m == 0 && prog.module ? prog.module : prog.mods[m]->path);
  for (int i = 0; i < prog.nfns; i++) {
    Fn *f = prog.fns[i];
    unsigned bad = f->effects & ~declared;
    if (bad) {
      set_cur_file(f->src_file);
      error_at(f->line, 1, "'%s' isn't an effect: an effect is declared by the module of that name, with 'effect' under its module line", effects_str(bad));
    }
  }
}

void check_program(int strict) {
  strict_mode = strict;
  /* unique top-level names */
  for (int i = 0; i < prog.nfns; i++) {
    for (int j = 0; j < i; j++) if (prog.fns[j]->name == prog.fns[i]->name) error_at(prog.fns[i]->line, 1, "'%s' is defined twice (also line %d); Intent has no overloading", prog.fns[i]->name, prog.fns[j]->line);
    if (is_module_name(prog.fns[i]->name)) error_at(prog.fns[i]->line, 1, "'%s' is a module name; pick another name", prog.fns[i]->name);
  }
  for (int i = 0; i < prog.nconsts; i++)
    for (int j = 0; j < prog.nfns; j++) if (prog.fns[j]->name == prog.consts[i]->name) error_at(prog.consts[i]->line, 1, "'%s' is both a constant and a function", prog.consts[i]->name);
  /* one module's names are its own; the prelude's (Option, Some, ...) are everyone's */
  for (int i = 0; i < prog.ntypes; i++) {
    TypeDecl *a = prog.types[i];
    cur_module = a->module; set_cur_file(a->file);
    for (int j = 0; j < i; j++) {
      TypeDecl *b = prog.types[j];
      if (b->name != a->name) continue;
      if (b->prelude) error_at(a->line, 1, "'%s' is a prelude type, the same in every module; pick another name", a->name);
      else if (b->module == a->module) error_at(a->line, 1, "type '%s' is defined twice", a->name);
    }
  }
  for (int i = 0; i < prog.nctors; i++) {
    Ctor *a = prog.ctors[i];
    cur_module = a->owner->module; set_cur_file(a->owner->file);
    for (int j = 0; j < i; j++) {
      Ctor *b = prog.ctors[j];
      if (b->name != a->name || (b->owner->module != a->owner->module && !b->owner->prelude)) continue;
      error_at(a->owner->line, 1, "constructor '%s' is defined in both %s and %s", a->name, b->owner->name, a->owner->name);
    }
  }
  for (int i = 0; i < prog.ntypes; i++) {
    TypeDecl *td = prog.types[i];
    cur_module = td->module; set_cur_file(td->file);
    for (int c = 0; c < td->nctors; c++)
      for (int k = 0; k < td->ctors[c]->nfields; k++) check_type_ref(td->ctors[c]->ftypes[k], NULL, td, td->line);
  }
  for (int i = 0; i < prog.nconsts; i++) {
    Fn *c = prog.consts[i];
    cur_module = c->module; set_cur_file(c->src_file);
    begin_fn(c, 0, "constant");
    check_type_ref(c->ret, NULL, NULL, c->line);
    check_expr(c->body);
    pop_to(0);
  }
  for (int i = 0; i < prog.nlaws; i++) check_law(prog.laws[i]);   /* first: the checks below read them */
  for (int i = 0; i < prog.nfns; i++) check_fn(prog.fns[i]);
  for (int i = 0; i < prog.ntests; i++) check_fn(prog.tests[i]);
  check_opaque();
  check_modules();
  cur_module = NULL; set_cur_file(prog.file);
  check_unread_errors();
  if (!prog.errors) type_program();   /* rule S13: names first, then types */
}

/* Rule S19: a measure that check worked out is checked like one written out. */
void check_measure(Fn *f) {
  cur_module = f->module; set_cur_file(f->src_file);
  int slots = f->nslots, rs = f->result_slot;
  f->nslots = 0;                      /* the parameters take slots 0 to n - 1, as in check_fn */
  begin_fn(f, f->effects, "function");
  for (int i = 0; i < f->nparams; i++) declare(f->pnames[i], f->line, 1, 0, f->ptypes[i]);
  cur_eff = 0; ctx = "contract";
  measure_core = 1; no_use_marks = 1; check_expr(f->decreases); measure_core = 0; no_use_marks = 0;
  if (f->nslots < slots) f->nslots = slots;
  f->result_slot = rs;
}
