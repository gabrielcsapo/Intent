/* Values and the evaluator: tail calls, contracts, try, effects at run time. */
#include "ref.h"
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <dlfcn.h>

#define V_TAIL ((ValTag)99)

__thread jmp_buf *test_jmp;
__thread char test_msg[1024];
__thread unsigned cur_effects;
/* Rule S12: contracts are part of the meaning. Every call checks the callee's contracts,
   except a function's calls to itself; every command checks the same ones. A build made
   with -DINTENT_UNCHECKED skips them all; only the determinism harness uses it, to show
   that contracts add failures and change nothing else. */
__thread Fn *cur_fn;   /* not static: native code reads and sets it too */
static __thread jmp_buf *try_jmp;
static __thread Value try_val;
__thread struct { Fn *fn; Frame *env; Value args[32]; int n; } tc;   /* the pending last-step call; native code reads it */
int opt_trace_calls;
__thread int call_depth;
__thread int err_line;
__thread char err_raw[900];
__thread long long stat_calls; /* per thread, so parallel work doesn't share a counter */
__thread int64_t g_steps;
int64_t step_budget = STEP_BUDGET_DEFAULT;
#define STEP_HINT "a call and a turn of a 'for' are one step each; do less between effects, or give more with --steps=N (rule S20)"
__attribute__((noreturn)) void step_fail_call(Fn *f) {
  g_steps = 0;
  runtime_error(f->body, "'%s' took more than %lld steps since the last effect; " STEP_HINT, f->name, (long long)step_budget);
}
__attribute__((noreturn)) void step_fail_for(Node *n) {
  g_steps = 0;
  runtime_error(n, "a 'for' in '%s' took more than %lld steps since the last effect; " STEP_HINT, cur_fn ? cur_fn->name : "main", (long long)step_budget);
}
__attribute__((noreturn)) void step_fail_map(Node *at) {
  g_steps = 0;
  runtime_error(at, "the items of this map took more than %lld steps since the last effect; " STEP_HINT, (long long)step_budget);
}

/* ---------- values (rule S17: each one counted, see mem.c) ---------- */
Value v_text(const char *s, int64_t n) {
  Text *t = text_new(n);
  if (n) memcpy(t->s, s, n);
  return v_text_take(t);
}
Value v_cstr(const char *s) { return v_text(s, (int64_t)strlen(s)); }

/* A list of n items, which it takes over (the caller's references become the list's). */
Value list_with_cap(int64_t n, int64_t cap) {
  ListBuf *b = rc_new(sizeof(ListBuf), K_BUF);
  b->cap = cap < 4 ? 4 : cap;
  b->items = raw_new(sizeof(Value) * b->cap);
  b->used = n;
  List *l = rc_new(sizeof(List), K_LIST); l->buf = b; l->off = 0; l->len = n;
  Value v; v.tag = V_LIST; v.l = l; return v;
}
Value v_list(Value *items, int64_t n) {
  Value v = list_with_cap(n, n);
  if (n) memcpy(v.l->buf->items, items, sizeof(Value) * n);
  return v;
}
/* A new view of b's items [off, off + len); it holds a reference to b. */
Value list_view(ListBuf *b, int64_t off, int64_t len) {
  rc_inc(b);
  List *l = rc_new(sizeof(List), K_LIST); l->buf = b; l->off = off; l->len = len;
  Value v; v.tag = V_LIST; v.l = l; return v;
}
/* An object with n fields, which it takes over. */
Value v_obj(Ctor *c, Value *f, int n) {
  Obj *o = rc_new(sizeof(Obj) + sizeof(Value) * n, K_OBJ);
  o->ctor = c; o->n = n;
  o->f = (Value *)(o + 1);
  if (n) memcpy(o->f, f, sizeof(Value) * n);
  Value v; v.tag = V_OBJ; v.o = o; return v;
}
static Value kept_obj(Ctor *c) {   /* a constructor without fields: one value, kept for the run */
  Obj *o = rc_keep(sizeof(Obj), K_OBJ); o->ctor = c; o->n = 0; o->f = (Value *)(o + 1);
  Value v; v.tag = V_OBJ; v.o = o; return v;
}
static Value none_value;
static pthread_once_t none_once = PTHREAD_ONCE_INIT;
static void make_none(void) { none_value = kept_obj(ctor_none); }
Value v_some(Value x) { return v_obj(ctor_some, &x, 1); }
Value v_none(void) { pthread_once(&none_once, make_none); return none_value; }
Value v_ok(Value x) { return v_obj(ctor_ok, &x, 1); }
Value v_err(Value x) { return v_obj(ctor_err, &x, 1); }
Value v_err_text(const char *s) { return v_err(v_cstr(s)); }
Value fn_builtin_value(int bi) {
  Closure *c = rc_keep(sizeof(Closure), K_CLOSURE); c->bi = bi;
  Value v; v.tag = V_FN; v.c = c; return v;
}

Value list_from_range(Range *r) {
  int64_t n = r->hi > r->lo ? r->hi - r->lo : 0;
  Value v = list_with_cap(n, n);
  ListBuf *b = v.l->buf;
  for (int64_t i = 0; i < n; i++) b->items[i] = v_int(r->lo + i);
  return v;
}
/* The list a list value or a range stands for. A range's list is made for this use and is
   dropped when the builtin that asked for it returns. */
List *as_list(Value v) {
  if (v.tag == V_LIST) return v.l;
  if (v.tag == V_RANGE) { Value l = list_from_range(v.r); temps_push(l); return l.l; }
  return NULL;
}
int64_t list_len(Value v) {
  if (v.tag == V_RANGE) return v.r->hi > v.r->lo ? v.r->hi - v.r->lo : 0;
  return v.l->len;
}
Value list_at(Value v, int64_t i) {
  if (v.tag == V_RANGE) return v_int(v.r->lo + i);
  return v.l->buf->items[v.l->off + i];
}
static void dup_into(Value *dst, Value *src, int64_t n) { for (int64_t i = 0; i < n; i++) dst[i] = vdup(src[i]); }
/* a ++ b, borrowing both. When a ends where its buffer's used part ends, append in place:
   nothing else can see past its own length, so sharing is safe. A buffer shared between
   threads is never extended, since its items must stay counted the same way (rule S17). */
Value list_concat(Value a, Value b) {
  List *la = as_list(a), *lb = as_list(b);
  if (lb->len == 0) return list_view(la->buf, la->off, la->len);
  if (la->len == 0) return list_view(lb->buf, lb->off, lb->len);
  ListBuf *buf = la->buf;
  int64_t n = la->len + lb->len;
  /* Append in place when a owns the end of its buffer (a short list on the C stack never does). */
  int64_t end = la->off + la->len;
  if (end == buf->used && end + lb->len <= buf->cap && hdr(buf)->rc > 0) {
    buf->used = end + lb->len;
    dup_into(buf->items + end, lb->buf->items + lb->off, lb->len);
    return list_view(buf, la->off, n);
  }
  /* Rebuilding a list that was just taken apart ([x] ++ rest after matching
     [x, ..rest]) gives back the original slice instead of copying. */
  ListBuf *bb = lb->buf;
  if (la->len <= 4 && lb->off - bb->start >= la->len) {
    int same = 1;
    for (int64_t i = 0; same && i < la->len; i++) {
      Value x = buf->items[la->off + i], y = bb->items[lb->off - la->len + i];
      same = x.tag == y.tag && x.p == y.p;
    }
    if (same) return list_view(bb, lb->off - la->len, n);
  }
  /* Prepend in place: b owns the front of its buffer and there is room before it. */
  int64_t st = lb->off;
  if (hdr(bb)->rc > 0 && st == bb->start && st >= la->len) {
    bb->start = st - la->len;
    dup_into(bb->items + st - la->len, buf->items + la->off, la->len);
    return list_view(bb, st - la->len, n);
  }
  /* New buffer with slack on both ends, so later appends and prepends are cheap. */
  int64_t front = la->len < lb->len ? n : n / 4;
  Value r = list_with_cap(0, front + n * 2);
  ListBuf *nb = r.l->buf;
  dup_into(nb->items + front, buf->items + la->off, la->len);
  dup_into(nb->items + front + la->len, lb->buf->items + lb->off, lb->len);
  nb->start = front; nb->used = front + n;
  r.l->off = front; r.l->len = n;
  return r;
}

__thread Node *cmp_site;   /* where a comparison was asked for, for its error (native code sets it too) */
int val_eq(Value a, Value b) {
  if ((a.tag == V_LIST || a.tag == V_RANGE) && (b.tag == V_LIST || b.tag == V_RANGE)) {
    int64_t n = list_len(a);
    if (n != list_len(b)) return 0;
    for (int64_t i = 0; i < n; i++) if (!val_eq(list_at(a, i), list_at(b, i))) return 0;
    return 1;
  }
  if (a.tag != b.tag) return 0;
  switch (a.tag) {
  case V_UNIT: return 1;
  case V_BOOL: case V_INT: return a.i == b.i;
  case V_TEXT: return a.t->len == b.t->len && memcmp(a.t->s, b.t->s, a.t->len) == 0;
  case V_OBJ:
    if (a.o->ctor != b.o->ctor) return 0;
    for (int i = 0; i < a.o->n; i++) if (!val_eq(a.o->f[i], b.o->f[i])) return 0;
    return 1;
  case V_DICT:
    if (a.d->n != b.d->n) return 0;
    for (int64_t i = 0; i < a.d->n; i++) if (!val_eq(a.d->keys[i], b.d->keys[i]) || !val_eq(a.d->vals[i], b.d->vals[i])) return 0;
    return 1;
  case V_HANDLE: case V_FN:   /* semantics rule S5: no identity is observable */
    runtime_error(cmp_site, "%s can't be compared with ==; compare what they hold instead", a.tag == V_FN ? "functions" : "handles");
  default: return 0;
  }
}

int val_cmp(Value a, Value b) {
  if (a.tag != b.tag && !((a.tag == V_LIST || a.tag == V_RANGE) && (b.tag == V_LIST || b.tag == V_RANGE)))
    return a.tag < b.tag ? -1 : 1;
  switch (a.tag) {
  case V_UNIT: return 0;
  case V_BOOL: case V_INT: return a.i < b.i ? -1 : a.i > b.i;
  case V_TEXT: {
    int64_t n = a.t->len < b.t->len ? a.t->len : b.t->len;
    int c = memcmp(a.t->s, b.t->s, n);
    if (c) return c < 0 ? -1 : 1;
    return a.t->len < b.t->len ? -1 : a.t->len > b.t->len;
  }
  case V_LIST: case V_RANGE: {
    int64_t na = list_len(a), nb = list_len(b);
    for (int64_t i = 0; i < na && i < nb; i++) { int c = val_cmp(list_at(a, i), list_at(b, i)); if (c) return c; }
    return na < nb ? -1 : na > nb;
  }
  case V_OBJ:
    if (a.o->ctor != b.o->ctor) return a.o->ctor->index < b.o->ctor->index ? -1 : 1;
    for (int i = 0; i < a.o->n; i++) { int c = val_cmp(a.o->f[i], b.o->f[i]); if (c) return c; }
    return 0;
  case V_DICT: {   /* by contents, in key order: a dict orders like its list of entries */
    for (int64_t i = 0; i < a.d->n && i < b.d->n; i++) {
      int c = val_cmp(a.d->keys[i], b.d->keys[i]); if (c) return c;
      c = val_cmp(a.d->vals[i], b.d->vals[i]); if (c) return c;
    }
    return a.d->n < b.d->n ? -1 : a.d->n > b.d->n;
  }
  default:   /* semantics rule S5: functions and handles have no order that doesn't depend on memory addresses */
    runtime_error(cmp_site, "%s have no order, so they can't be sorted or used as dict keys", a.tag == V_FN ? "functions" : "handles");
  }
}

void val_print(FILE *f, Value v, int quote) {
  switch (v.tag) {
  case V_UNIT: fputs("()", f); break;
  case V_BOOL: fputs(v.i ? "true" : "false", f); break;
  case V_INT: fprintf(f, "%lld", (long long)v.i); break;
  case V_TEXT:
    if (!quote) { fwrite(v.t->s, 1, v.t->len, f); break; }
    fputc('"', f);
    for (int64_t i = 0; i < v.t->len; i++) {
      char c = v.t->s[i];
      if (c == '\n') fputs("\\n", f); else if (c == '\r') fputs("\\r", f); else if (c == '\t') fputs("\\t", f);
      else if (c == '"' || c == '\\' || c == '{' || c == '}') { fputc('\\', f); fputc(c, f); }
      else fputc(c, f);
    }
    fputc('"', f);
    break;
  case V_LIST: case V_RANGE: {
    int64_t n = list_len(v);
    fputc('[', f);
    for (int64_t i = 0; i < n; i++) { if (i) fputs(", ", f); if (i == 20 && n > 24) { fprintf(f, "... %lld more", (long long)(n - 20)); break; } val_print(f, list_at(v, i), 1); }
    fputc(']', f);
    break;
  }
  case V_OBJ: {
    Ctor *c = v.o->ctor;
    if (c->owner->is_record) {
      fprintf(f, "%s { ", c->name);
      for (int i = 0; i < v.o->n; i++) { if (i) fputs(", ", f); fprintf(f, "%s: ", c->fnames[i]); val_print(f, v.o->f[i], 1); }
      fputs(" }", f);
    } else {
      fputs(c->name, f);
      if (v.o->n) { fputc('(', f); for (int i = 0; i < v.o->n; i++) { if (i) fputs(", ", f); val_print(f, v.o->f[i], 1); } fputc(')', f); }
    }
    break;
  }
  case V_DICT:
    fputs("dict{", f);
    for (int64_t i = 0; i < v.d->n; i++) { if (i) fputs(", ", f); val_print(f, v.d->keys[i], 1); fputs(": ", f); val_print(f, v.d->vals[i], 1); }
    fputs("}", f);
    break;
  case V_FN: {
    /* the functions 'test' passes to a law's fn parameters say what they do */
    static const char *law_fns[][2] = {{"half", "x / 2 rounded down"}, {"negate", "-x"}, {"succ", "x + 1"}, {"seven", "7"},
      {"positive", "x > 0"}, {"even", "x is even"}, {"zero", "x == 0"}, {"show", "x as text"},
      {"some_succ", "Some(x + 1)"}, {"some_if_even", "Some(x) if x is even, else None"}, {"nothing", "None"}};
    if (v.c->bi >= 0 && !strcmp(builtins[v.c->bi].module, "law"))
      for (int i = 0; i < 11; i++) if (!strcmp(builtins[v.c->bi].name, law_fns[i][0])) { fprintf(f, "fn (x) = %s", law_fns[i][1]); return; }
    fputs("<function>", f); break;
  }
  case V_HANDLE: fprintf(f, "<%s>", v.h->kind == 1 ? "listener" : v.h->kind == 2 ? "connection" : "task"); break;
  default: fputs("<?>", f);
  }
}

char *val_str(Value v) {
  char *buf = NULL; size_t len = 0;
  FILE *f = open_memstream(&buf, &len);
  val_print(f, v, 1);
  fclose(f);
  if (len > 300) { buf[297] = '.'; buf[298] = '.'; buf[299] = '.'; buf[300] = 0; }
  return buf;
}

/* ---------- errors ---------- */
/* Rule S12: a contract that fails while it is worked out is a broken contract. */
static __thread struct { Fn *f; Node *clause; const char *kind; } checking;

void runtime_error(Node *at, const char *fmt, ...) {
  char msg[900];
  va_list ap; va_start(ap, fmt); vsnprintf(msg, sizeof msg, fmt, ap); va_end(ap);
  if (checking.f) {
    char inner[900]; memcpy(inner, msg, sizeof msg);
    snprintf(msg, sizeof msg, "%s '%s' broken: working out '%s %s' failed: %s", checking.kind, checking.f->name, checking.kind, node_src(checking.clause), inner);
    at = checking.clause; checking.f = NULL;
  }
  if (test_jmp) {
    snprintf(test_msg, sizeof test_msg, "line %d: %s", at ? at->line : 0, msg);
    err_line = at ? at->line : 0; snprintf(err_raw, sizeof err_raw, "%s", msg);
    longjmp(*test_jmp, 1);
  }
  fx_failing();   /* rule S10: at this thread's turn */
  fflush(stdout);
  fprintf(stderr, "%s:%d: runtime error: %s\n", prog.file ? prog.file : "?", at ? at->line : 0, msg);
  exit(1);
}

/* Rule S17: a program may hold MAX_HEAP bytes of values at once, all its tasks together. The
   count is the same in every build, and the other tasks' part is what they held at their last
   events, taken in turn order (S10), so a program that needs more fails at the same step
   everywhere, before it asks the machine for the memory. total is this thread's part. */
void heap_over_at(const char *fn, int64_t total) {
  runtime_error(NULL, "out of memory in '%s': the program would hold %lld MB of values at once, and a program may hold %lld MB (rule S17)",
                fn, (long long)((total + heap_others + (1 << 20) - 1) >> 20), (long long)(MAX_HEAP >> 20));
}
void heap_over(int64_t want) { heap_over_at(cur_fn_name(), heap_live + want); }
const char *cur_fn_name(void) { return cur_fn ? cur_fn->name : "main"; }

void runtime_error_line(int line, const char *msg) {
  Node at; memset(&at, 0, sizeof at); at.line = line;
  runtime_error(line ? &at : NULL, "%s", msg);
}

/* ---------- types at run time (shallow) ---------- */
static int is_tparam(Fn *f, const char *name) {
  for (; f; f = f->parent) for (int i = 0; i < f->ntparams; i++) if (f->tparams[i] == name) return 1;
  return 0;
}
const char *type_str(Type *t) {
  static __thread char buf[256];
  if (t->kind == TY_FN) return "a function";
  if (!t->nargs) return t->name;
  snprintf(buf, sizeof buf, "%s[...]", t->name);
  return buf;
}
static const char *tag_name(Value v) {
  switch (v.tag) {
  case V_UNIT: return "Unit"; case V_BOOL: return "Bool"; case V_INT: return "Int"; case V_TEXT: return "Text";
  case V_LIST: case V_RANGE: return "List"; case V_DICT: return "dict.Dict"; case V_FN: return "a function";
  case V_OBJ: return v.o->ctor->owner->qname; case V_HANDLE: return "a handle"; default: return "?";
  }
}
static const char *I, *B, *T, *U, *L;
static void core_type_names(void) { I = in("Int"); B = in("Bool"); T = in("Text"); U = in("Unit"); L = in("List"); }
int check_val_type(Value v, Type *t, Fn *f) {
  if (t->kind == TY_FN) return v.tag == V_FN;
  const char *n = t->name;
  static pthread_once_t once = PTHREAD_ONCE_INIT;   /* every thread sees all five set, or none */
  pthread_once(&once, core_type_names);
  if (n == I) return v.tag == V_INT;
  if (n == B) return v.tag == V_BOOL;
  if (n == T) return v.tag == V_TEXT;
  if (n == U) return v.tag == V_UNIT;
  if (n == L) return v.tag == V_LIST || v.tag == V_RANGE;
  if (is_tparam(f, n)) return 1;
  if (v.tag == V_OBJ) return v.o->ctor->owner->qname == n;
  TypeDecl *td = find_type(n);
  if (td && td->opaque) switch (td->rt) {   /* made by C primitives */
    case 1: return v.tag == V_DICT;
    case 2: case 3: case 4: return v.tag == V_HANDLE && v.h->kind == td->rt - 1;
    default: return 0;
  }
  return 0;
}

static int owner_tparam(Ctor *c, Type *t) {
  if (t->kind != TY_NAMED) return 0;
  for (int i = 0; i < c->owner->ntparams; i++) if (c->owner->tparams[i] == t->name) return 1;
  return 0;
}

/* ---------- frames ---------- */
static inline Frame *up(Frame *fr, int depth) { while (depth-- > 0) fr = fr->parent; return fr; }

/* A constant is computed once, by the first thread to need it; another thread that needs it
   meanwhile waits for that value (or that failure), so whether it fails can't depend on timing. */
static pthread_mutex_t const_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t const_cv = PTHREAD_COND_INITIALIZER;
Value const_value(Fn *c) {
  if (__atomic_load_n(&c->const_ready, __ATOMIC_ACQUIRE) == 2) return *c->const_val;
  pthread_mutex_lock(&const_mu);
  while (c->const_ready == 1 && !pthread_equal(c->const_owner, pthread_self())) pthread_cond_wait(&const_cv, &const_mu);
  int state = c->const_ready;
  if (state == 0) { c->const_ready = 1; c->const_owner = pthread_self(); }
  pthread_mutex_unlock(&const_mu);
  if (state == 2) return *c->const_val;
  if (state == 3) runtime_error_line(c->const_line, c->const_msg);
  if (state == 1) runtime_error(c->body, "constant '%s' depends on itself", c->name);
  Frame *fr = frame_new(c, c->nslots + 1, NULL);
  unsigned save = cur_effects; cur_effects = 0;
  jmp_buf jb; jmp_buf *prev = test_jmp; test_jmp = &jb;
  int depth0 = call_depth;
  if (setjmp(jb)) {   /* it failed: every later use fails the same way */
    test_jmp = prev; call_depth = depth0; cur_effects = save;
    pthread_mutex_lock(&const_mu);
    c->const_line = err_line; c->const_msg = strdup(err_raw); c->const_ready = 3;
    pthread_cond_broadcast(&const_cv); pthread_mutex_unlock(&const_mu);
    runtime_error_line(c->const_line, c->const_msg);
  }
  Value v = eval(c->body, fr, 0);
  if (!check_val_type(v, c->ret, NULL)) runtime_error(c->body, "constant '%s' is declared %s but is %s", c->name, type_str(c->ret), tag_name(v));
  test_jmp = prev; cur_effects = save;
  val_keep(v);   /* rule S17: every thread reads a constant, so it is kept for the run */
  c->const_val = malloc(sizeof(Value)); *c->const_val = v;
  pthread_mutex_lock(&const_mu);
  __atomic_store_n(&c->const_ready, 2, __ATOMIC_RELEASE);
  pthread_cond_broadcast(&const_cv); pthread_mutex_unlock(&const_mu);
  return v;
}

static void contract_fail(Fn *f, Frame *fr, Node *clause, const char *kind, int has_result) {
  char buf[1000]; int n = 0;
  checking.f = NULL;
  n += snprintf(buf + n, sizeof buf - n, "%s '%s' broken: %s %s\n", kind, f->name, kind, node_src(clause));
  for (int i = 0; i < f->nparams && n < 800; i++) {
    char *s = val_str(fr->slots[i]);
    n += snprintf(buf + n, sizeof buf - n, "    %s = %s\n", f->pnames[i], s);
    free(s);
  }
  if (has_result) { char *s = val_str(fr->slots[f->result_slot]); n += snprintf(buf + n, sizeof buf - n, "    result = %s\n", s); free(s); }
  if (f->is_extern && strcmp(kind, "requires")) snprintf(buf + n, sizeof buf - n, "    the C function '%s' broke this promise", f->symbol);
  else snprintf(buf + n, sizeof buf - n, "    %s", !strcmp(kind, "requires") ? "the caller broke this promise" : "the body of the function broke this promise");
  runtime_error(clause, "%s", buf);
}

static Value ffi_call(Fn *f, Value *a);
static __thread Node *ffi_at;
/* owned: the arguments are the callee's (rule S17) */
static Value call_extern(Fn *f, Value *a, Node *at, int owned) {
  if (!f->prim) { int bi = find_primitive(f->symbol); f->prim = bi >= 0 ? bi + 1 : -1; }
  if (f->prim > 0) {   /* a runtime primitive named inside its own module */
    cmp_site = at;
    return owned ? builtin_owned(f->prim - 1, a, at) : builtin_borrowed(f->prim - 1, a, at);
  }
  ffi_at = at;
  Value r = fx_ffi(f, a, ffi_call);   /* a replay doesn't call C, so it doesn't look the symbol up */
  if (owned) drop_n(a, f->nparams);
  return r;
}
/* Rule S17: a frame on the C stack drops what its slots hold; a counted frame (one that
   closures may keep) loses this call's reference. */
static void frame_release(Frame *fr) {
  if (fr->heap) rc_dec(fr);
  else drop_n(fr->slots, fr->n);
}
static inline void slot_set(Value *s, Value v) { Value old = *s; *s = v; drop(old); }
static Value ffi_call(Fn *f, Value *a) {
  if (!f->sym) {
    f->sym = dlsym(RTLD_DEFAULT, f->symbol);
    if (!f->sym) runtime_error(ffi_at, "C symbol '%s' not found", f->symbol);
  }
  int64_t x[6] = {0};
  for (int i = 0; i < f->nparams; i++) x[i] = a[i].tag == V_TEXT ? (int64_t)(intptr_t)a[i].t->s : a[i].i;
  int64_t r;
  switch (f->nparams) {
  case 0: r = ((int64_t (*)(void))f->sym)(); break;
  case 1: r = ((int64_t (*)(int64_t))f->sym)(x[0]); break;
  case 2: r = ((int64_t (*)(int64_t, int64_t))f->sym)(x[0], x[1]); break;
  case 3: r = ((int64_t (*)(int64_t, int64_t, int64_t))f->sym)(x[0], x[1], x[2]); break;
  default: r = ((int64_t (*)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t))f->sym)(x[0], x[1], x[2], x[3], x[4], x[5]); break;
  }
  if (f->ret->name == in("Int")) return v_int(r);
  if (f->ret->name == in("Bool")) return v_bool((int)r != 0);
  if (f->ret->name == in("Text")) return r ? v_cstr((const char *)(intptr_t)r) : v_text("", 0);
  return v_unit();
}

typedef struct { Fn *fn; Frame *env; Value *params; } Pending;

/* Check one clause: it is pure, and the calls it makes are the function's own. */
static void check_clause(Fn *f, Frame *fr, Node *c, const char *kind, int has_result) {
  __typeof__(checking) saved = checking;
  Fn *saved_fn = cur_fn; unsigned saved_eff = cur_effects;
  int saved_fresh = dec_fresh;
  checking.f = f; checking.clause = c; checking.kind = kind;
  cur_fn = f; cur_effects = 0; dec_fresh = 1;
  Value ok = eval(c, fr, 0);
  checking = saved; cur_fn = saved_fn; cur_effects = saved_eff; dec_fresh = saved_fresh;
  if (ok.tag != V_BOOL) runtime_error(c, "a%s %s clause must be Bool", kind[0] == 'e' ? "n" : "", kind);
  if (!ok.i) contract_fail(f, fr, c, kind, has_result);
}

/* Rule S19: a call within a recursion group, made by Intent code (the calls rule S12 checks no
   contract for), must make the callee's 'decreases' smaller than the caller's, and keep it at
   0 or more; so a recursion that doesn't finish fails at the first call that doesn't go
   down, the same way in every build. dec_m is the measure of the innermost running body
   whose function has one; a call into a group from outside it, from a clause, or from a
   library primitive (list.map's) starts afresh. */
__thread int64_t dec_m;
__thread int dec_fresh;
static void decreases_fail(Fn *f, Frame *fr, int64_t was, int64_t now) {
  char buf[1000]; int n = 0;
  n += snprintf(buf + n, sizeof buf - n, "decreases '%s' broken: decreases %s\n", f->name, node_src(f->decreases));
  for (int i = 0; i < f->nparams && n < 800; i++) {
    char *s = val_str(fr->slots[i]);
    n += snprintf(buf + n, sizeof buf - n, "    %s = %s\n", f->pnames[i], s);
    free(s);
  }
  if (now < 0) snprintf(buf + n, sizeof buf - n, "    it is %lld, below 0, so the recursion could go on for ever (rule S19)", (long long)now);
  else snprintf(buf + n, sizeof buf - n, "    it is %lld, and the call before was %lld: each call of the recursion must make it smaller, or it could go on for ever (rule S19)", (long long)now, (long long)was);
  runtime_error(f->decreases, "%s", buf);
}
/* The common measures (a parameter, a literal, + - * and negation of those) worked out
   without the clause set-up. It gives up, so eval does it, on anything else, including
   an overflow, which eval reports the same way. Int values hold no reference to drop. */
/* The common measures (parameters, literals, + - * and negation of those, length of a
   list parameter) as a few stack steps, made once by termination_check. Running them
   gives up, so eval does the work, on anything unexpected, including an overflow, which
   eval reports the same way. Int values hold no reference to drop. */
enum { MP_SLOT = 1, MP_CONST, MP_LEN, MP_ADD, MP_SUB, MP_MUL, MP_NEG };
static Fn *length_fn;   /* list.length */
static int plan_node(Fn *f, Node *n, int *nc) {
  if (f->mplan_n >= 12) return 0;
  switch (n->kind) {
  case N_INT: if (*nc >= 4) return 0; f->mconst[*nc] = n->ival; f->mplan[f->mplan_n++] = MP_CONST | (*nc)++ << 8; return 1;
  case N_VAR:
    if (n->slot < 0 || n->slot >= f->nparams || n->depth != 0 || n->move) return 0;
    f->mplan[f->mplan_n++] = MP_SLOT | n->slot << 8; return 1;
  case N_NEG: if (!plan_node(f, n->kids[0], nc) || f->mplan_n >= 12) return 0; f->mplan[f->mplan_n++] = MP_NEG; return 1;
  case N_BIN:
    if (n->ival != OP_ADD && n->ival != OP_SUB && n->ival != OP_MUL) return 0;
    if (!plan_node(f, n->kids[0], nc) || !plan_node(f, n->kids[1], nc) || f->mplan_n >= 12) return 0;
    f->mplan[f->mplan_n++] = n->ival == OP_ADD ? MP_ADD : n->ival == OP_SUB ? MP_SUB : MP_MUL; return 1;
  case N_CALL: {
    Node *x = n->nkids == 2 ? n->kids[1] : NULL;
    if (!is_length_call(n) || !x || x->kind != N_VAR || x->slot < 0 || x->slot >= f->nparams || x->depth != 0 || x->move) return 0;
    f->mplan[f->mplan_n++] = MP_LEN | x->slot << 8; return 1;
  }
  default: return 0;
  }
}
/* a call of list's length primitive, through its extern or (in a measure check worked out
   for a module with no 'use list') the primitive itself */
int is_length_call(Node *n) {
  if (n->kind != N_CALL) return 0;
  Node *c = n->kids[0];
  Fn *g = n->fn ? n->fn : c->kind == N_QNAME ? c->fn : NULL;
  if (g) return g->is_extern && g->symbol && !strcmp(g->symbol, "intent_list_length");
  return c->kind == N_QNAME && c->bi >= 0 && c->bi == find_primitive("intent_list_length");
}
static void make_plan(Fn *f) { int nc = 0; f->mplan_n = 0; if (!plan_node(f, f->decreases, &nc)) f->mplan_n = 0; }
static int run_plan_loop(Fn *f, Frame *fr, int64_t *out);
static inline __attribute__((always_inline)) int run_plan(Fn *f, Frame *fr, int64_t *out) {
  int p0 = f->mplan[0];
  if (f->mplan_n == 1 && (p0 & 255) == MP_SLOT) { Value v = fr->slots[p0 >> 8]; *out = v.i; return v.tag == V_INT; }   /* decreases n */
  if (f->mplan_n == 1 && (p0 & 255) == MP_LEN) { Value v = fr->slots[p0 >> 8]; if (v.tag != V_LIST && v.tag != V_RANGE) return 0; *out = list_len(v); return 1; }   /* decreases length(xs) */
  if (f->mplan_n == 3 && (p0 & 255) == MP_SLOT && (f->mplan[1] & 255) == MP_SLOT && f->mplan[2] == MP_SUB) {   /* decreases n - k */
    Value a = fr->slots[p0 >> 8], b = fr->slots[f->mplan[1] >> 8];
    return a.tag == V_INT && b.tag == V_INT && !__builtin_sub_overflow(a.i, b.i, out);
  }
  return run_plan_loop(f, fr, out);
}
static int run_plan_loop(Fn *f, Frame *fr, int64_t *out) {
  int64_t st[12]; int sp = 0;
  for (int i = 0; i < f->mplan_n; i++) {
    int op = f->mplan[i] & 255, arg = f->mplan[i] >> 8;
    switch (op) {
    case MP_SLOT: { Value v = fr->slots[arg]; if (v.tag != V_INT) return 0; st[sp++] = v.i; break; }
    case MP_CONST: st[sp++] = f->mconst[arg]; break;
    case MP_LEN: { Value v = fr->slots[arg]; if (v.tag != V_LIST && v.tag != V_RANGE) return 0; st[sp++] = list_len(v); break; }
    case MP_NEG: if (__builtin_sub_overflow((int64_t)0, st[sp - 1], &st[sp - 1])) return 0; break;
    case MP_ADD: sp--; if (__builtin_add_overflow(st[sp - 1], st[sp], &st[sp - 1])) return 0; break;
    case MP_SUB: sp--; if (__builtin_sub_overflow(st[sp - 1], st[sp], &st[sp - 1])) return 0; break;
    case MP_MUL: sp--; if (__builtin_mul_overflow(st[sp - 1], st[sp], &st[sp - 1])) return 0; break;
    default: return 0;
    }
  }
  *out = st[0]; return sp == 1;
}
/* f's measure on frame fr, worked out as a clause is: pure, with the calls it makes afresh */
static int64_t measure_of(Fn *f, Frame *fr) {
  __typeof__(checking) saved = checking;
  Fn *saved_fn = cur_fn; unsigned saved_eff = cur_effects; int saved_fresh = dec_fresh;
  checking.f = f; checking.clause = f->decreases; checking.kind = "decreases";
  cur_fn = f; cur_effects = 0; dec_fresh = 1;
  Value m = eval(f->decreases, fr, 0);
  checking = saved; cur_fn = saved_fn; cur_effects = saved_eff; dec_fresh = saved_fresh;
  if (m.tag != V_INT) runtime_error(f->decreases, "a 'decreases' is an Int");
  return m.i;
}
static inline __attribute__((always_inline)) void measure_in(Fn *f, Frame *fr, int in_group) {
  int64_t m;
  if (!f->mplan_n || !run_plan(f, fr, &m)) m = measure_of(f, fr);
  if (in_group && !dec_fresh && (m < 0 || m >= dec_m)) decreases_fail(f, fr, dec_m, m);
  dec_m = m; dec_fresh = 0;
}
void measure_step(Fn *f, Frame *fr, int in_group) { measure_in(f, fr, in_group); }

/* Rule S12: a call checks the callee's contracts unless caller and callee are in one
   recursion group: functions that call each other directly, as one algorithm. Groups are
   the strongly connected parts of the graph of direct calls (Tarjan's algorithm). */
static int tj_next, tj_groups; static Fn **tj_stack; static int tj_n, tj_cap;
static void tj_visit(Fn *f);
static void tj_edges(Fn *f, Node *n) {
  if (!n) return;
  if (n->kind == N_CALL && n->fn && !n->fn->is_lambda) {
    Fn *g = n->fn;
    if (g == f) f->self_call = 1;
    if (!g->tj_index) { tj_visit(g); if (g->tj_low < f->tj_low) f->tj_low = g->tj_low; }
    else if (g->tj_on && g->tj_index < f->tj_low) f->tj_low = g->tj_index;
  }
  for (int i = 0; i < n->nkids; i++) tj_edges(f, n->kids[i]);
}
static void tj_visit(Fn *f) {
  f->tj_index = f->tj_low = ++tj_next;
  if (tj_n == tj_cap) { tj_cap = tj_cap * 2 + 64; tj_stack = realloc(tj_stack, sizeof(Fn *) * tj_cap); }
  tj_stack[tj_n++] = f; f->tj_on = 1;
  tj_edges(f, f->body);
  if (f->tj_low == f->tj_index) {
    int g = ++tj_groups; Fn *x;
    do { x = tj_stack[--tj_n]; x->tj_on = 0; x->group = g; } while (x != f);
  }
}
void contract_groups(void) {
  for (int i = 0; i < prog.nfns; i++) if (!prog.fns[i]->tj_index) tj_visit(prog.fns[i]);
  for (int i = 0; i < prog.nlambdas; i++) if (!prog.lambdas[i]->tj_index) tj_visit(prog.lambdas[i]);
  int *size = calloc((size_t)tj_groups + 1, sizeof(int));
  for (int i = 0; i < prog.nfns; i++) size[prog.fns[i]->group]++;
  for (int i = 0; i < prog.nfns; i++) prog.fns[i]->recursive = prog.fns[i]->self_call || size[prog.fns[i]->group] > 1;
  free(size);
}

/* Rule S19: every recursion says why it finishes. A function that can come back to itself
   through direct calls (a recursion group that goes round) has a 'decreases', an Int that
   is at least 0 and that every call within the group makes smaller, checked at each call;
   or it uses 'forever', and then a hang can only happen where a signature says so. Any
   other way round (through a function value) nests, so the depth cap (rule S6) ends it. */
unsigned forever_bit;
static Fn *group_call_in(Node *n, int group) {
  if (!n) return NULL;
  if (n->kind == N_CALL && n->fn && !n->fn->is_lambda && n->fn->group == group) return n->fn;
  for (int i = 0; i < n->nkids; i++) { Fn *g = group_call_in(n->kids[i], group); if (g) return g; }
  return NULL;
}
static Fn *group_partner(Fn *f) {   /* another function of f's group, for the message */
  for (int i = 0; i < prog.nfns; i++) if (prog.fns[i] != f && prog.fns[i]->group == f->group) return prog.fns[i];
  return NULL;
}
/* Rule S19: the measures check works out. A function that calls only itself, with no
   'decreases' and no 'forever', gets one when one of three fixed shapes proves that every
   call goes down, tried in this order; the first that fits is parsed from its text, so it
   is the same program as the measure written out, and it can never fail a run:
   1. Lists: each call passes every list parameter in the measure either unchanged or as
      the '..rest' of a list pattern on it, with fewer elements put back in front than the
      pattern took off, and shrinks at least one. Measure: the sum of their lengths.
   2. Counting down: an Int parameter n is passed as n - c (c a literal of at least 1) where
      the conditions around the call, and the 'requires', show n >= c. Measure: n.
   3. Counting up: an Int parameter i is passed as i + 1 where a condition around the call
      shows i < B, B made of literals, unchanged parameters and pure primitives. Measure:
      B - i. */
typedef struct { int p; int op; int lit; int64_t k; Node *b; int req; } Atom;   /* parameter p op (k or b) */
typedef struct { const char *rest; int p; int took; } Tail;
typedef struct { Node *call; Atom *atoms; int natoms; Tail *tails; int ntails; } Site;
static Fn *inf_f;
static Atom inf_atoms[512]; static int inf_natoms;
static Tail inf_tails[256]; static int inf_ntails;
static Site *inf_sites; static int inf_nsites, inf_cap, inf_overflow;

static int inf_param(Node *n) {
  if (!n || n->kind != N_VAR || n->fn) return -1;
  for (int i = 0; i < inf_f->nparams; i++) if (inf_f->pnames[i] == n->name) return i;
  return -1;
}
static int inf_is(int p, const char *ty) {
  Type *t = inf_f->ptypes[p];
  return t && t->kind == TY_NAMED && !t->qual && t->name == in(ty);
}
static int inf_lit(Node *n, int64_t *k) {
  if (n && n->kind == N_INT) { *k = n->ival; return 1; }
  if (n && n->kind == N_NEG && n->kids[0]->kind == N_INT) { *k = -n->kids[0]->ival; return 1; }
  return 0;
}
static int inf_flip(int op) { return op == OP_LT ? OP_GT : op == OP_GT ? OP_LT : op == OP_LE ? OP_GE : op == OP_GE ? OP_LE : op; }
static int inf_not(int op) { return op == OP_LT ? OP_GE : op == OP_GE ? OP_LT : op == OP_LE ? OP_GT : op == OP_GT ? OP_LE : op == OP_EQ ? OP_NE : OP_EQ; }
static void inf_atom(int p, int op, Node *other, int req) {
  if (inf_natoms == 512) { inf_overflow = 1; return; }
  if (!inf_is(p, "Int")) return;
  Atom a = {p, op, 0, 0, NULL, req};
  a.b = other; a.lit = inf_lit(other, &a.k);
  inf_atoms[inf_natoms++] = a;
}
static void inf_cond(Node *c, int pol, int req) {
  if (!c) return;
  if (c->kind == N_NOT) { inf_cond(c->kids[0], !pol, req); return; }
  if (c->kind != N_BIN) return;
  int op = (int)c->ival;
  if ((op == OP_AND && pol) || (op == OP_OR && !pol)) { inf_cond(c->kids[0], pol, req); inf_cond(c->kids[1], pol, req); return; }
  if (op < OP_EQ || op > OP_GE) return;
  if (!pol) op = inf_not(op);
  int l = inf_param(c->kids[0]), r = inf_param(c->kids[1]);
  if (l >= 0) inf_atom(l, op, c->kids[1], req);
  if (r >= 0) inf_atom(r, inf_flip(op), c->kids[0], req);
}
static void inf_walk(Node *n) {
  if (!n) return;
  if (n->kind == N_CALL && n->fn == inf_f) {
    if (inf_nsites == inf_cap) { inf_cap = inf_cap * 2 + 8; inf_sites = realloc(inf_sites, sizeof(Site) * inf_cap); }
    Site *s = &inf_sites[inf_nsites++];
    s->call = n; s->natoms = inf_natoms; s->ntails = inf_ntails;
    s->atoms = malloc(sizeof(Atom) * (inf_natoms + 1)); memcpy(s->atoms, inf_atoms, sizeof(Atom) * inf_natoms);
    s->tails = malloc(sizeof(Tail) * (inf_ntails + 1)); memcpy(s->tails, inf_tails, sizeof(Tail) * inf_ntails);
  }
  if (n->kind == N_IF) {
    inf_walk(n->kids[0]);
    int a = inf_natoms;
    inf_cond(n->kids[0], 1, 0); inf_walk(n->kids[1]); inf_natoms = a;
    inf_cond(n->kids[0], 0, 0); inf_walk(n->kids[2]); inf_natoms = a;
    return;
  }
  if (n->kind == N_MATCH) {
    inf_walk(n->kids[0]);
    int ps = inf_param(n->kids[0]), a = inf_natoms;
    for (int i = 1; i < n->nkids; i++) {
      Node *c = n->kids[i], *pat = c->kids[0];
      int t = inf_ntails, b = inf_natoms;
      if (ps >= 0 && pat->kind == P_LIST && pat->name2 && pat->name2 != in("_") && pat->nkids >= 1) {
        if (inf_ntails == 256) inf_overflow = 1;
        else inf_tails[inf_ntails++] = (Tail){pat->name2, ps, pat->nkids};
      }
      inf_walk(c->kids[1]);
      inf_ntails = t; inf_natoms = b;
      if (ps >= 0 && pat->kind == P_INT && inf_is(ps, "Int") && inf_natoms < 512)   /* later cases: not this one */
        inf_atoms[inf_natoms++] = (Atom){ps, OP_NE, 1, pat->ival, NULL, 0};
    }
    inf_natoms = a;
    return;
  }
  for (int i = 0; i < n->nkids; i++) inf_walk(n->kids[i]);
}
static Node *inf_arg(Site *s, int p) { return 1 + p < s->call->nkids ? s->call->kids[1 + p] : NULL; }
/* 0: passed on unchanged; 1: passed on shorter; -1: anything else */
static int inf_list_class(Site *s, int p) {
  Node *a = inf_arg(s, p);
  if (inf_param(a) == p) return 0;
  int back = 0;
  if (a && a->kind == N_BIN && a->ival == OP_CAT && a->kids[0]->kind == N_LIST) { back = a->kids[0]->nkids; a = a->kids[1]; }
  if (!a || a->kind != N_VAR || a->fn) return -1;
  for (int i = s->ntails - 1; i >= 0; i--)
    if (s->tails[i].rest == a->name) return s->tails[i].p == p && back < s->tails[i].took ? 1 : -1;
  return -1;
}
static int inf_lb(Site *s, int p, int req_only, int64_t *lb) {   /* a lower bound on p, if any */
  int have = 0; int64_t b = 0;
  for (int i = 0; i < s->natoms; i++) {
    Atom *a = &s->atoms[i];
    if (a->p != p || !a->lit || (req_only && !a->req)) continue;
    int64_t k;
    if (a->op == OP_GE || a->op == OP_EQ) k = a->k;
    else if (a->op == OP_GT && a->k < INT64_MAX) k = a->k + 1;
    else continue;
    if (!have || k > b) { b = k; have = 1; }
  }
  if (have && !req_only)
    for (int again = 1; again;) {
      again = 0;
      for (int i = 0; i < s->natoms; i++)
        if (s->atoms[i].p == p && s->atoms[i].lit && s->atoms[i].op == OP_NE && !s->atoms[i].req && s->atoms[i].k == b && b < INT64_MAX) { b++; again = 1; }
    }
  *lb = b; return have;
}
static int inf_same(Node *a, Node *b) {
  if (a->kind != b->kind || a->name != b->name || a->name2 != b->name2 || a->ival != b->ival || a->nkids != b->nkids) return 0;
  for (int i = 0; i < a->nkids; i++) if (!inf_same(a->kids[i], b->kids[i])) return 0;
  return 1;
}
static int inf_stable(Site *s, Node *b, int p) {   /* a bound that is the same at the callee */
  if (!b) return 0;
  switch (b->kind) {
  case N_INT: return 1;
  case N_NEG: return inf_stable(s, b->kids[0], p);
  case N_VAR: { int q = inf_param(b); return q >= 0 && q != p && inf_param(inf_arg(s, q)) == q; }
  case N_BIN: return (b->ival == OP_ADD || b->ival == OP_SUB || b->ival == OP_MUL) && inf_stable(s, b->kids[0], p) && inf_stable(s, b->kids[1], p);
  case N_CALL:
    if (b->kids[0]->kind != N_QNAME || b->kids[0]->bi < 0 || builtins[b->kids[0]->bi].effect) return 0;
    for (int i = 1; i < b->nkids; i++) if (!inf_stable(s, b->kids[i], p)) return 0;
    return 1;
  default: return 0;
  }
}
static Node *inf_upper(Site *s, int p, Node *want) {   /* a stable B with i < B around the call */
  for (int i = 0; i < s->natoms; i++) {
    Atom *a = &s->atoms[i];
    if (a->p != p || a->req || a->op != OP_LT) continue;
    Node *b = a->b;
    if (inf_stable(s, b, p) && (!want || inf_same(b, want))) return b;
  }
  return NULL;
}
static char *inf_text(Fn *f) {   /* the measure, or NULL */
  static char buf[2048];
  int n = f->nparams; if (n > 32) return NULL;
  /* 1. lists */
  int cand[32] = {0}, shrinks[32] = {0}, any = 0;
  for (int p = 0; p < n; p++) {
    if (!inf_is(p, "List")) continue;
    cand[p] = 1;
    for (int i = 0; i < inf_nsites && cand[p]; i++) { int c = inf_list_class(&inf_sites[i], p); if (c < 0) cand[p] = 0; else if (c) shrinks[p] = 1; }
    if (cand[p] && shrinks[p]) any = 1;
  }
  if (any) {
    int ok = 1;
    for (int i = 0; i < inf_nsites && ok; i++) {
      int one = 0;
      for (int p = 0; p < n; p++) if (cand[p] && inf_list_class(&inf_sites[i], p) == 1) one = 1;
      ok = one;
    }
    const char *alias = NULL;
    if (f->module == in("list")) alias = "";
    else {
      Module *m = f->module ? find_module(f->module) : prog.mods[0];
      alias = "list";   /* without 'use list', check takes list.length as the primitive itself */
      for (int k = 0; m && k < m->nuses; k++) {
        if (m->uses[k] == in("list")) { alias = m->alias[k]; break; }
        if (!strcmp(m->alias[k], "list")) alias = NULL;   /* another module goes by 'list' here */
      }
    }
    if (ok && alias) {
      buf[0] = 0;
      for (int p = 0; p < n; p++) if (cand[p] && shrinks[p]) {
        size_t l = strlen(buf);
        snprintf(buf + l, sizeof buf - l, "%s%s%slength(%s)", l ? " + " : "", alias, *alias ? "." : "", f->pnames[p]);
      }
      return buf;
    }
  }
  for (int p = 0; p < n; p++) {
    if (!inf_is(p, "Int")) continue;
    /* 2. counting down */
    int ok = 1;
    for (int i = 0; i < inf_nsites && ok; i++) {
      Site *s = &inf_sites[i]; Node *a = inf_arg(s, p); int64_t c, lb, req;
      ok = a && a->kind == N_BIN && a->ival == OP_SUB && inf_param(a->kids[0]) == p && inf_lit(a->kids[1], &c) && c >= 1
        && inf_lb(s, p, 0, &lb) && lb - c >= 0 && (!inf_lb(s, p, 1, &req) || lb - c >= req);
    }
    if (ok) { snprintf(buf, sizeof buf, "%s", f->pnames[p]); return buf; }
    /* 3. counting up */
    Node *bound = NULL; ok = 1;
    for (int i = 0; i < inf_nsites && ok; i++) {
      Site *s = &inf_sites[i]; Node *a = inf_arg(s, p); int64_t c;
      ok = a && a->kind == N_BIN && a->ival == OP_ADD
        && ((inf_param(a->kids[0]) == p && inf_lit(a->kids[1], &c)) || (inf_param(a->kids[1]) == p && inf_lit(a->kids[0], &c))) && c == 1;
      Node *b = ok ? inf_upper(s, p, bound) : NULL;
      if (!b) ok = 0; else if (!bound) bound = b;
    }
    if (ok && bound) {
      const char *bs = node_src(bound);
      if (bound->kind == N_BIN) snprintf(buf, sizeof buf, "(%s) - %s", bs, f->pnames[p]);
      else snprintf(buf, sizeof buf, "%s - %s", bs, f->pnames[p]);
      return buf;
    }
  }
  return NULL;
}
static void infer_measure(Fn *f) {
  inf_f = f; inf_natoms = inf_ntails = inf_nsites = inf_overflow = 0;
  for (int i = 0; i < f->nreq; i++) inf_cond(f->requires[i], 1, 1);
  inf_walk(f->body);
  char *t = inf_nsites && !inf_overflow ? inf_text(f) : NULL;
  for (int i = 0; i < inf_nsites; i++) { free(inf_sites[i].atoms); free(inf_sites[i].tails); }
  if (!t) return;
  f->decreases = parse_expr_text(xstrndup(t, strlen(t)), f->src_file, f->line, f->module);
  f->decreases_inferred = 1;
  check_measure(f);
  type_measure(f);
}

void termination_check(void) {
  forever_bit = 0; length_fn = NULL;
  for (int i = 0; i < prog.nfns; i++) if (prog.fns[i]->is_extern && prog.fns[i]->symbol && !strcmp(prog.fns[i]->symbol, "intent_list_length")) length_fn = prog.fns[i];
  for (int b = 0; b < effect_count(); b++) if (effect_name(b) == in("forever")) forever_bit = 1u << b;
  for (int i = 0; i < prog.nfns; i++) {   /* the measures check works out, before any is planned */
    Fn *f = prog.fns[i];
    if (!(f->recursive && f->self_call && !(f->effects & forever_bit) && !f->is_extern && f->body && !group_partner(f))) continue;
    if (!f->decreases) { infer_measure(f); continue; }
    /* A written measure that is the one check would work out says nothing: the function
       hashes the same without it, so it is left out, and fmt takes it out. */
    if (f->module) continue;
    Node *w = f->decreases; f->decreases = NULL;
    infer_measure(f);
    int same = f->decreases && measure_hash(f, f->decreases) == measure_hash(f, w);
    f->decreases = w; f->decreases_inferred = 0;
    if (same) {
      f->dec_redundant = 1;
      set_cur_file(f->src_file);
      warn_at(w->line, w->col, "check works out 'decreases %s' for '%s' by itself, so leave it out; fmt does (rule S19)", node_src(w), f->name);
    }
  }
  for (int i = 0; i < prog.nfns; i++) if (prog.fns[i]->decreases) make_plan(prog.fns[i]);
  for (int i = 0; i < prog.nfns; i++) {
    Fn *f = prog.fns[i];
    set_cur_file(f->src_file);
    int fv = (f->effects & forever_bit) != 0;
    if (f->recursive && !f->decreases && !fv) {
      Fn *p = f->self_call ? NULL : group_partner(f);
      char how[300];
      if (p) snprintf(how, sizeof how, "calls '%s', which calls it back", p->name);
      else snprintf(how, sizeof how, "calls itself");
      error_at(f->line, 1, "'%s' %s, so it must say why it finishes: add 'decreases' with an Int that each of those calls makes smaller, or 'uses forever' if it runs until it is stopped (rule S19). Check finds one by itself only when each call passes a list on shorter, or an Int counting down to 0 or up to a bound", f->name, how);
    }
    if (f->decreases && !f->recursive)
      error_at(f->decreases->line, f->decreases->col, "'%s' doesn't call itself, directly or through a function that calls it back, so it has no 'decreases'", f->name);
    if (f->decreases && fv)
      error_at(f->decreases->line, f->decreases->col, "'%s' uses forever, so it doesn't promise to finish and has no 'decreases'", f->name);
    Fn *g = f->decreases && f->recursive ? group_call_in(f->decreases, f->group) : NULL;
    if (g) error_at(f->decreases->line, f->decreases->col, "a 'decreases' can't call '%s', which is part of the recursion it measures", g->name);
  }
}

/* A body with 'try': a failed try returns its Err or None from here. In a function of its
   own, so call_fn's locals don't live across the jump. */
__attribute__((noinline)) static Value eval_with_try(Fn *f, Frame *fr, int tail_ok) {
  jmp_buf jb; jmp_buf *prev = try_jmp;
  try_jmp = &jb;
  int depth0 = call_depth;
  Value r;
  if (setjmp(jb) == 0) { if (f->native) f->native(&r, fr, tail_ok); else r = eval(f->body, fr, tail_ok); }
  else { r = try_val; cur_fn = f; call_depth = depth0; }
  try_jmp = prev;
  return r;
}

/* Native code that ran a function's body itself and got back a last-step call sets this to
   that function, and calls call_fn for the step: the call then goes on as if call_fn had run
   that function's body (env is the reference the last-step call holds). */
#ifdef INTENT_NATIVE
static __thread Fn *resume_prev;
#endif
/* Rule S17: call_fn takes over its arguments; env is borrowed for the call. */
Value call_fn(Fn *f, Frame *env, Value *args0, int nargs) {
#ifdef INTENT_NATIVE
  Fn *prev = resume_prev; resume_prev = NULL;
#else
  Fn *const prev = NULL;
#endif
  Value args[32];
  Frame *volatile own_env = prev ? env : NULL;   /* an env a last-step call through a closure handed over */
  if (nargs) memcpy(args, args0, sizeof(Value) * nargs);
  Pending *volatile pend = NULL; volatile int npend = 0, cap_pend = 0;   /* volatile: a try may longjmp back into this loop */
  /* rule S16: the functions this chain of last-step calls has entered. A chain that comes
     back to one is running that function's own steps, so its contracts aren't checked again,
     as within a recursion group; this is what finds recursion through a function value. */
  Fn *ent_buf[8]; Fn **volatile entered = ent_buf; volatile int nent = 0, cap_ent = 8;
  unsigned saved_eff = cur_effects;
  int64_t saved_m = dec_m; int saved_fresh = dec_fresh;   /* rule S19: put back when the call is over */
  Fn *first = prev ? prev : f;
  Fn *outer = cur_fn, *caller = prev ? prev : outer;
  if (prev) call_depth -= 1 + (prev->nslots + 7) / 8;
  volatile int units = 1 + (f->nslots + 7) / 8;   /* rule S6: a frame counts as levels too */
  if ((call_depth += units) > MAX_DEPTH) {
    call_depth = 0;
    runtime_error(f->body, "'%s' nests more than %d levels deep; make the recursion a last-step call by name, or loop with 'for'", f->name, MAX_DEPTH);
  }
  if (prev && (f->effects & ~saved_eff & ~first->effects))
    runtime_error(f->body, "'%s' uses %s, which the caller didn't declare", f->name, effects_str(f->effects & ~saved_eff));
  for (;;) {
#ifdef INTENT_UNCHECKED
    int check = 0;
#else
    int check = !caller || caller->group != f->group;
    for (int i = 0; check && i < nent; i++) if (entered[i] == f) check = 0;
    if (check && (f->nreq || f->nens)) {
      if (nent == cap_ent) {
        Fn **nb = malloc(sizeof(Fn *) * cap_ent * 2);
        memcpy(nb, entered, sizeof(Fn *) * nent);
        if (entered != ent_buf) free(entered);
        entered = nb; cap_ent *= 2;
      }
      entered[nent++] = f;
    }
#endif
    stat_calls++;
    if (++g_steps > step_budget) step_fail_call(f);   /* rule S20 */
    for (int i = 0; i < f->nparams; i++)
      if (!check_val_type(args[i], f->ptypes[i], f))
        runtime_error(f->body, "'%s' expects %s for '%s' but got %s", f->name, type_str(f->ptypes[i]), f->pnames[i], tag_name(args[i]));
    size_t sz = sizeof(Frame) + sizeof(Value) * (f->nslots + 1);
    Frame *fr;
    Value stackbuf[f->heap_frame ? 1 : (sz + sizeof(Value) - 1) / sizeof(Value)];
    if (f->heap_frame) fr = frame_new(f, f->nslots + 1, env);
    else { fr = (Frame *)(void *)stackbuf; memset(fr, 0, sz); fr->parent = env; fr->n = f->nslots + 1; }
    fr->fn = f;
    memcpy(fr->slots, args, sizeof(Value) * f->nparams);   /* the frame holds the arguments now */
    cur_effects = 0;
    for (int i = 0; check && i < f->nreq; i++) check_clause(f, fr, f->requires[i], "requires", 0);
    if (f->decreases) measure_in(f, fr, caller && caller->group == f->group);   /* every build, as the depth cap is */
    cur_effects = f->effects;
    if (f->is_extern) {
      Value r;
      if (!f->nens || !check) {   /* nothing reads the parameters again, so the primitive may have them */
        Value give[32]; memcpy(give, fr->slots, sizeof(Value) * f->nparams); memset(fr->slots, 0, sizeof(Value) * f->nparams);
        r = call_extern(f, give, f->body, 1);
      } else r = call_extern(f, fr->slots, f->body, 0);
      cur_effects = 0;
      if (f->nens) fr->slots[f->result_slot] = r;
      for (int i = 0; check && i < f->nens; i++) check_clause(f, fr, f->ensures[i], "ensures", 1);
      if (f->nens) fr->slots[f->result_slot] = v_unit();
      cur_effects = saved_eff; dec_m = saved_m; dec_fresh = saved_fresh;
      call_depth -= units;
      frame_release(fr);
      free(pend);
      if (entered != ent_buf) free(entered);
      frame_dec(own_env);
      return r;
    }
    Value r;
    int tail_ok = 1;   /* rule S12: an ensures still to check doesn't stop a tail call */
    cur_fn = f;
    if (f->has_try) r = eval_with_try(f, fr, tail_ok);
    else if (f->native) f->native(&r, fr, tail_ok);   /* the native build (native.c): the same steps, compiled */
    else r = eval(f->body, fr, tail_ok);
    cur_fn = outer;
    if (r.tag == V_TAIL) {
      if (f->nens && check) {   /* keep the parameters; the ensures is checked on the final result */
        if (npend == cap_pend) { cap_pend = cap_pend ? cap_pend * 2 : 16; pend = realloc(pend, sizeof *pend * cap_pend); }
        Value *ps = malloc(sizeof(Value) * (f->nparams + 1));
        for (int i = 0; i < f->nparams; i++) ps[i] = vdup(fr->slots[i]);   /* the waiting check holds them; closures may still read the frame */
        frame_inc(env);
        pend[npend++] = (Pending){f, env, ps};
        if (++call_depth > MAX_DEPTH) {   /* a waiting ensures counts as one level (rule S6), so its memory is bounded */
          call_depth = 0;
          runtime_error(f->body, "'%s' nests more than %d levels deep; make the recursion a last-step call by name, or loop with 'for'", f->name, MAX_DEPTH);
        }
      }
      caller = f;
      frame_release(fr);   /* the frame's values are dead now; the next call's arguments are its own */
      frame_dec(own_env);
      own_env = tc.env;    /* eval_call gave this call a reference to it */
      f = tc.fn; env = tc.env; nargs = tc.n;
      call_depth -= units; units = 1 + (f->nslots + 7) / 8;
      if ((call_depth += units) > MAX_DEPTH) {
        call_depth = 0;
        runtime_error(f->body, "'%s' nests more than %d levels deep; make the recursion a last-step call by name, or loop with 'for'", f->name, MAX_DEPTH);
      }
      memcpy(args, tc.args, sizeof(Value) * nargs);
      if (f->effects & ~saved_eff & ~first->effects)
        runtime_error(f->body, "'%s' uses %s, which the caller didn't declare", f->name, effects_str(f->effects & ~saved_eff));
      continue;
    }
    if (f->nens && check) {
      fr->slots[f->result_slot] = r;
      for (int i = 0; i < f->nens; i++) check_clause(f, fr, f->ensures[i], "ensures", 1);
      fr->slots[f->result_slot] = v_unit();
    }
    if (!check_val_type(r, f->ret, f))
      runtime_error(f->body, "'%s' promises %s but returned %s", f->name, type_str(f->ret), tag_name(r));
    for (int k = npend - 1; k >= 0; k--) {   /* innermost first, as if each call had returned in turn */
      Fn *g = pend[k].fn;
      Frame *gf = frame_new(g, g->nslots + 1, pend[k].env);
      frame_dec(pend[k].env);
      memcpy(gf->slots, pend[k].params, sizeof(Value) * g->nparams);
      free(pend[k].params);
      gf->slots[g->result_slot] = r;
      for (int i = 0; i < g->nens; i++) check_clause(g, gf, g->ensures[i], "ensures", 1);
      gf->slots[g->result_slot] = v_unit();
      rc_dec(gf);
      call_depth--;
    }
    free(pend);
    if (entered != ent_buf) free(entered);
    frame_release(fr);
    frame_dec(own_env);
    if (f != first && !check_val_type(r, first->ret, first))
      runtime_error(first->body, "'%s' promises %s but returned %s", first->name, type_str(first->ret), tag_name(r));
    cur_effects = saved_eff; dec_m = saved_m; dec_fresh = saved_fresh;
    call_depth -= units;
    return r;
  }
}

Value apply_value(Value fv, Value *args, int nargs) {
  if (fv.tag != V_FN) runtime_error(NULL, "calling something that isn't a function");
  Closure *c = fv.c;
  if (c->bi >= 0) {
    Builtin *b = &builtins[c->bi];
    if (b->arity != nargs) runtime_error(NULL, "%s.%s takes %d argument(s)", b->module, b->name, b->arity);
    if (b->effect & ~cur_effects) runtime_error(NULL, "%s.%s uses %s, which isn't declared here", b->module, b->name, effects_str(b->effect));
    return builtin_owned(c->bi, args, NULL);
  }
  Fn *f = c->fn;
  if (f->nparams != nargs) runtime_error(f->body, "this function takes %d argument(s), not %d", f->nparams, nargs);
  if (f->effects & ~cur_effects) runtime_error(f->body, "a function that uses %s was called where those effects aren't declared", effects_str(f->effects & ~cur_effects));
  if (f->is_extern) return call_extern(f, args, f->body, 1);
  int saved_fresh = dec_fresh; dec_fresh = 1;   /* rule S19: a primitive's call starts afresh */
  Value r = call_fn(f, c->env, args, nargs);
  dec_fresh = saved_fresh;
  return r;
}

/* Rule S8: a closure captures values, not variables, so a closure keeps a copy of the frame as
   it was when the closure was made. Values are immutable, so a shallow copy is enough. Rule
   S17: the copy is also what keeps closures from holding themselves. A closure stored in the
   frame it shared would hold that frame, and the frame the closure, so neither would ever be
   freed; a copy is made before the closure exists, so it can't hold it. */
static Frame *snapshot(Frame *fr) {   /* a new reference to fr, or to a copy of it */
  if (!fr || !fr->fn) { frame_inc(fr); return fr; }
  Frame *c = frame_new(fr->fn, fr->n, fr->parent);
  for (int i = 0; i < fr->n; i++) c->slots[i] = vdup(fr->slots[i]);
  return c;
}

static Value fn_value(Fn *f, Frame *env) {   /* takes over a reference to env */
  Closure *c = rc_new(sizeof(Closure), K_CLOSURE); c->fn = f; c->env = env; c->bi = -1;
  Value v; v.tag = V_FN; v.c = c; return v;
}
static Value kept_fn_value(Fn *f) {
  Closure *c = rc_keep(sizeof(Closure), K_CLOSURE); c->fn = f; c->bi = -1;
  Value v; v.tag = V_FN; v.c = c; return v;
}

/* ---------- patterns ---------- */
static int match_pat(Node *p, Value v, Frame *fr) {
  switch (p->kind) {
  case P_WILD: return 1;
  case P_BIND: slot_set(&fr->slots[p->slot], vdup(v)); return 1;
  case P_INT: return v.tag == V_INT && v.i == p->ival;
  case P_BOOL: return v.tag == V_BOOL && v.i == p->ival;
  case P_TEXT: { size_t n = strlen(p->name); return v.tag == V_TEXT && (size_t)v.t->len == n && memcmp(v.t->s, p->name, n) == 0; }
  case P_CTOR:
    if (v.tag != V_OBJ || v.o->ctor != p->ctor) return 0;
    for (int i = 0; i < p->nkids; i++) if (!match_pat(p->kids[i], v.o->f[i], fr)) return 0;
    return 1;
  case P_LIST: {
    if (v.tag != V_LIST && v.tag != V_RANGE) return 0;
    List *l = as_list(v);
    if (p->name2 ? l->len < p->nkids : l->len != p->nkids) return 0;
    for (int i = 0; i < p->nkids; i++) if (!match_pat(p->kids[i], l->buf->items[l->off + i], fr)) return 0;
    if (p->name2 && p->slot2 >= 0) slot_set(&fr->slots[p->slot2], list_view(l->buf, l->off + p->nkids, l->len - p->nkids));
    return 1;
  }
  default: return 0;
  }
}

/* ---------- evaluator ---------- */
static int64_t want_int(Value v, Node *at) { if (v.tag != V_INT) runtime_error(at, "expected Int but got %s", tag_name(v)); return v.i; }
static int want_bool(Value v, Node *at) { if (v.tag != V_BOOL) runtime_error(at, "expected Bool but got %s; there are no implicit conversions", tag_name(v)); return (int)v.i; }

/* a ++ b on text, taking over both. When nothing else holds a, b is written at its end, in
   place, with room doubled as needed, so building text in a loop is linear (rule S17). */
static Value text_concat(Value a, Value b) {
  int64_t la = a.t->len, lb = b.t->len, n;
  if (__builtin_add_overflow(la, lb, &n)) runtime_error(NULL, "text too long");
  Text *t;
  if (rc_unique(a.t) && n <= a.t->cap) t = a.t;
  else {
    int64_t cap = rc_unique(a.t) ? (n > 2 * a.t->cap ? n : 2 * a.t->cap) : n;
    t = rc_new(sizeof(Text) + (size_t)cap + 1, K_TEXT); t->cap = cap;
    memcpy(t->s, a.t->s, la);
    drop(a);
  }
  memcpy(t->s + la, b.t->s, lb); t->len = n; t->s[n] = 0;
  drop(b);
  return v_text_take(t);
}

/* Rule S1: of the parts of one expression, at most one has an effect (the checker makes
   sure). The pure parts are computed first, in written order, and the part with the effect
   last, so a failure in a pure part always comes before the effect, however the parts are
   written. kids[i] is the part, or kids[i]->kids[0] for record fields (field = 1). */
static Node *part(Node **kids, int i, int field) { return field ? kids[i]->kids[0] : kids[i]; }
static void eval_parts(Node **kids, int n, Value *out, Frame *fr, int field) {
  int eff = -1;
  for (int i = 0; i < n; i++) {
    Node *k = part(kids, i, field);
    if (k->effectful && eff < 0) { eff = i; continue; }
    out[i] = eval(k, fr, 0);
  }
  if (eff >= 0) out[eff] = eval(part(kids, eff, field), fr, 0);
}

__attribute__((noinline)) static Value eval_call(Node *n, Frame *fr, int tail) {
  Node *callee = n->kids[0];
  int nargs = n->nkids - 1;
  if (nargs > 32) runtime_error(n, "too many arguments");
  Value args[nargs > 0 ? nargs : 1];
  if (callee->kind == N_QNAME) {
    eval_parts(n->kids + 1, nargs, args, fr, 0);
    cmp_site = n;
    return builtin_owned(callee->bi, args, n);
  }
  Fn *f = n->fn;
  Frame *env = NULL;
  Value fv = v_unit();   /* rule S17: held until the call is over, since env lives in it */
  if (!f) {
    if (callee->effectful) { eval_parts(n->kids + 1, nargs, args, fr, 0); fv = eval(callee, fr, 0); }
    else { fv = eval(callee, fr, 0); eval_parts(n->kids + 1, nargs, args, fr, 0); }
    if (fv.tag != V_FN) runtime_error(n, "'%s' is not a function", node_src(callee));
    if (fv.c->bi >= 0 || fv.c->fn->is_extern) { Value r = apply_value(fv, args, nargs); drop(fv); return r; }
    f = fv.c->fn; env = fv.c->env;
    if (f->nparams != nargs) runtime_error(n, "this function takes %d argument(s), not %d", f->nparams, nargs);
    if (f->effects & ~cur_effects) runtime_error(n, "this call uses %s, which isn't declared here", effects_str(f->effects & ~cur_effects));
  } else {
    eval_parts(n->kids + 1, nargs, args, fr, 0);
    if (f->is_extern) {
      return call_fn(f, NULL, args, nargs);
    }
  }
  if (tail && (n->fn || (cur_effects & forever_bit))) {   /* rule S19: a call through a value nests, outside forever code */
    frame_inc(env);   /* the trampoline holds env from here */
    drop(fv);
    tc.fn = f; tc.env = env; tc.n = nargs;
    memcpy(tc.args, args, sizeof(Value) * nargs);
    Value t; t.tag = V_TAIL; t.i = 0; return t;
  }
  Value r = call_fn(f, env, args, nargs);
  drop(fv);
  return r;
}

static Value eval_block(Node *n, Frame *fr, int tail) {
  for (int i = 0; i < n->nkids; i++) {
    Node *s = n->kids[i];
    int last = i == n->nkids - 1;
    if (s->kind == N_LET) {
      Value v = eval(s->kids[0], fr, 0);
      if (s->ival) {   /* try */
        if (v.tag != V_OBJ || (v.o->ctor != ctor_ok && v.o->ctor != ctor_err && v.o->ctor != ctor_some && v.o->ctor != ctor_none))
          runtime_error(s, "'try' needs a Result or an Option, but this is %s", tag_name(v));
        if (v.o->ctor == ctor_err || v.o->ctor == ctor_none) {
          if (!try_jmp) runtime_error(s, "'try' outside a function");
          try_val = v;
          longjmp(*try_jmp, 1);
        }
        Value x = vdup(v.o->f[0]); drop(v); v = x;
      }
      if (s->slot >= 0) slot_set(&fr->slots[s->slot], v); else drop(v);
      continue;
    }
    if (last) return eval(s, fr, tail);
    Value v = eval(s, fr, 0);
    if (v.tag != V_UNIT) runtime_error(s, "this statement's value (%s) would be thrown away; write 'let _ = ...' to drop it", tag_name(v));
  }
  return v_unit();
}

/* Rule S6: count nesting, so a deep program fails at the same point everywhere instead of
   wherever the C stack happens to run out. */
#ifdef STACK_STATS
static __thread char *stack_base;
static double worst_bytes_per_level; static int worst_level;
void stack_note_base(void) { char here; stack_base = &here; }
static void stack_stats_report(void) { fprintf(stderr, "stack-stats: %.1f bytes per level at %d levels\n", worst_bytes_per_level, worst_level); }
#else
void stack_note_base(void) {}
#endif
__attribute__((noinline)) static Value eval_node(Node *n, Frame *fr, int tail);
/* Names and number literals nest nothing, so they are read here and don't count as a level. */
/* Rule S17: reading a name shares its value, except at the name's last use, where the value
   moves out of its slot, so a value with one reference can be changed in place. */
static inline Value read_var(Node *n, Frame *fr) {
  Value *p = &up(fr, n->depth)->slots[n->slot], v = *p;
  if (n->move) { p->tag = V_UNIT; p->i = 0; } else vdup(v);
  return v;
}
static inline __attribute__((always_inline)) Value eval_in(Node *n, Frame *fr, int tail) {
  if (n->kind == N_VAR && n->slot >= 0) return read_var(n, fr);
  if (n->kind == N_INT) return v_int(n->ival);
  if (++call_depth > MAX_DEPTH) {
    call_depth = 0;
    runtime_error(n, "'%s' nests more than %d levels deep; make the recursion a last-step call by name, or loop with 'for'", cur_fn ? cur_fn->name : "main", MAX_DEPTH);
  }
#ifdef STACK_STATS
  if (stack_base && call_depth > worst_level && call_depth > 20000) {
    char here; if (!worst_level) atexit(stack_stats_report);
    worst_bytes_per_level = (double)(stack_base - &here) / call_depth; worst_level = call_depth;
  }
#endif
  Value r = eval_node(n, fr, tail);
  call_depth--;
  return r;
}
Value eval(Node *n, Frame *fr, int tail) { return eval_in(n, fr, tail); }
#define eval eval_in

/* Cases with big locals live outside eval_node, so each level of nesting needs little stack (rule S6). */
static Value interp_parts(Node *n, Value *parts);
__attribute__((noinline)) static Value eval_interp(Node *n, Frame *fr) {
  Value pv[8]; Value *parts = n->nkids <= 8 ? pv : malloc(sizeof(Value) * n->nkids);
  eval_parts(n->kids, n->nkids, parts, fr, 0);
  Value r = interp_parts(n, parts);
  if (parts != pv) free(parts);
  return r;
}
static Value interp_parts(Node *n, Value *parts) {   /* takes over the parts */
  char *buf = NULL; size_t len = 0;
  FILE *f = open_memstream(&buf, &len);
  for (int i = 0; i < n->nkids; i++) {
    Value v = parts[i];
    if (v.tag == V_TEXT) fwrite(v.t->s, 1, v.t->len, f);
    else if (v.tag == V_INT) fprintf(f, "%lld", (long long)v.i);
    else if (v.tag == V_BOOL) fputs(v.i ? "true" : "false", f);
    else runtime_error(n->kids[i], "an interpolation hole takes Int, Bool or Text, not %s", tag_name(v));
  }
  fclose(f);
  drop_n(parts, n->nkids);
  Value r = v_text(buf, (int64_t)len);
  free(buf);
  return r;
}

__attribute__((noinline)) static Value eval_ctor(Node *n, Frame *fr) {
  if (n->ctor && n->ctor->nfields == 0) {   /* one value for the run (rule S17: kept, not counted) */
    if (!__atomic_load_n(&n->cache, __ATOMIC_ACQUIRE)) { Value *v = malloc(sizeof(Value)); *v = kept_obj(n->ctor); __atomic_store_n(&n->cache, v, __ATOMIC_RELEASE); }
    return *(Value *)__atomic_load_n(&n->cache, __ATOMIC_ACQUIRE);
  }
  Value fb[8]; Value *f = n->nkids <= 8 ? fb : malloc(sizeof(Value) * n->nkids);
  eval_parts(n->kids, n->nkids, f, fr, n->kind == N_RECORD);
  for (int i = 0; i < n->nkids; i++)
    if (!check_val_type(f[i], n->ctor->ftypes[i], NULL) && !owner_tparam(n->ctor, n->ctor->ftypes[i]))
      runtime_error(n, "%s.%s is %s, not %s", n->ctor->name, n->ctor->fnames[i], type_str(n->ctor->ftypes[i]), tag_name(f[i]));
  Value r = v_obj(n->ctor, f, n->nkids);
  if (f != fb) free(f);
  return r;
}

__attribute__((noinline)) static Value eval_list(Node *n, Frame *fr) {
  Value tmp[8]; Value *items = n->nkids <= 8 ? tmp : malloc(sizeof(Value) * n->nkids);
  eval_parts(n->kids, n->nkids, items, fr, 0);
  Value r = v_list(items, n->nkids);
  if (items != tmp) free(items);
  return r;
}

static Value update_with(Node *n, Value o, Value *nv);
__attribute__((noinline)) static Value eval_update(Node *n, Frame *fr) {
  Value nb[8]; Value *nv = n->nkids <= 8 ? nb : malloc(sizeof(Value) * n->nkids);
  int eff0 = n->kids[0]->effectful;
  Value o = eff0 ? v_unit() : eval(n->kids[0], fr, 0);
  if (n->nkids > 1) eval_parts(n->kids + 1, n->nkids - 1, nv, fr, 1);
  if (eff0) o = eval(n->kids[0], fr, 0);
  Value r = update_with(n, o, nv);
  if (nv != nb) free(nv);
  return r;
}
static Value update_with(Node *n, Value o, Value *nv) {   /* 'o with ...', after o and the new fields */
  if (o.tag != V_OBJ || !o.o->ctor->owner->is_record) runtime_error(n, "'with' updates a record, but this is %s", tag_name(o));
  Ctor *c = o.o->ctor;
  Value r;
  /* rule S17: a record nothing else holds is updated in place */
  if (rc_unique(o.o)) r = o;
  else {
    Value fb[8]; Value *fs = o.o->n <= 8 ? fb : malloc(sizeof(Value) * o.o->n);
    for (int i = 0; i < o.o->n; i++) fs[i] = vdup(o.o->f[i]);
    r = v_obj(c, fs, o.o->n);
    if (fs != fb) free(fs);
    drop(o);
  }
  for (int i = 1; i < n->nkids; i++) {
    int k;
    for (k = 0; k < c->nfields; k++) if (c->fnames[k] == n->kids[i]->name) break;
    if (k == c->nfields) runtime_error(n, "%s has no field '%s'", c->name, n->kids[i]->name);
    slot_set(&r.o->f[k], nv[i - 1]);
  }
  return r;
}

/* '[x] ++ rest', after the short left list's items and rest: the left list is built on the C
   stack, since list_concat copies it */
static Value short_cat(Node *n, Value *items, Value b) {
  Node *ln = n->kids[0];
  if ((b.tag == V_LIST || b.tag == V_RANGE) && list_len(b) > 0) {
    ListBuf tb = { items, 0, ln->nkids, ln->nkids }; List tl = { &tb, 0, ln->nkids };
    Value a; a.tag = V_LIST; a.l = &tl;
    int mark = temps_mark();
    Value r = list_concat(a, b);
    temps_release(mark);
    drop_n(items, ln->nkids); drop(b);
    return r;
  }
  if (b.tag == V_LIST || b.tag == V_RANGE) { drop(b); return v_list(items, ln->nkids); }
  runtime_error(n, "++ needs two lists or two texts");
}

static Value eval_node(Node *n, Frame *fr, int tail) {
  switch (n->kind) {
  case N_INT: return v_int(n->ival);
  case N_BOOL: return v_bool((int)n->ival);
  case N_UNIT: return v_unit();
  case N_TEXT: {
    if (!__atomic_load_n(&n->cache, __ATOMIC_ACQUIRE)) {   /* a literal is kept for the run (rule S17) */
      int64_t len = (int64_t)strlen(n->name);
      Text *t = rc_keep(sizeof(Text) + (size_t)len + 1, K_TEXT); t->len = t->cap = len; memcpy(t->s, n->name, len);
      Value *v = malloc(sizeof(Value)); *v = v_text_take(t); __atomic_store_n(&n->cache, v, __ATOMIC_RELEASE);
    }
    return *(Value *)__atomic_load_n(&n->cache, __ATOMIC_ACQUIRE);
  }
  case N_INTERP: return eval_interp(n, fr);
  case N_VAR:
    if (n->slot >= 0) return read_var(n, fr);
    if (n->is_const) return const_value(n->fn);
    if (!__atomic_load_n(&n->cache, __ATOMIC_ACQUIRE)) { Value *v = malloc(sizeof(Value)); *v = kept_fn_value(n->fn); __atomic_store_n(&n->cache, v, __ATOMIC_RELEASE); }
    return *(Value *)__atomic_load_n(&n->cache, __ATOMIC_ACQUIRE);
  case N_QNAME:
    if (!__atomic_load_n(&n->cache, __ATOMIC_ACQUIRE)) { Value *v = malloc(sizeof(Value)); *v = fn_builtin_value(n->bi); __atomic_store_n(&n->cache, v, __ATOMIC_RELEASE); }
    return *(Value *)__atomic_load_n(&n->cache, __ATOMIC_ACQUIRE);
  case N_RESULT: return vdup(fr->slots[n->slot]);
  case N_CTOR: case N_RECORD: return eval_ctor(n, fr);
  case N_LIST: return eval_list(n, fr);
  case N_FIELD: {
    Value o = eval(n->kids[0], fr, 0);
    if (o.tag != V_OBJ || !o.o->ctor->owner->is_record) runtime_error(n, "'.%s' reads a record field, but this is %s", n->name, tag_name(o));
    if (o.o->ctor == n->ctor) { Value r = vdup(o.o->f[n->field_index]); drop(o); return r; }
    Ctor *c = o.o->ctor;
    for (int k = 0; k < c->nfields; k++) if (c->fnames[k] == n->name) { Value r = vdup(o.o->f[k]); drop(o); return r; }
    runtime_error(n, "%s has no field '%s'", c->name, n->name);
  }
  case N_UPDATE: return eval_update(n, fr);
  case N_CALL: return eval_call(n, fr, tail);
  case N_BIN: {
    int op = (int)n->ival;
    if (op == OP_AND) { if (!want_bool(eval(n->kids[0], fr, 0), n->kids[0])) return v_bool(0); return v_bool(want_bool(eval(n->kids[1], fr, 0), n->kids[1])); }
    if (op == OP_OR) { if (want_bool(eval(n->kids[0], fr, 0), n->kids[0])) return v_bool(1); return v_bool(want_bool(eval(n->kids[1], fr, 0), n->kids[1])); }
    if (op == OP_CAT && n->kids[0]->kind == N_LIST && n->kids[0]->nkids >= 1 && n->kids[0]->nkids <= 4 && !n->kids[0]->effectful) {
      /* [x] ++ rest: build the short left list on the C stack; list_concat copies it. */
      Node *ln = n->kids[0];
      Value items[4];
      for (int i = 0; i < ln->nkids; i++) items[i] = eval(ln->kids[i], fr, 0);
      Value b = eval(n->kids[1], fr, 0);
      return short_cat(n, items, b);
    }
    Value ab[2]; eval_parts(n->kids, 2, ab, fr, 0);
    Value a = ab[0], b = ab[1];
    int64_t r;
    cmp_site = n;
    switch (op) {
    case OP_ADD: { int64_t x = want_int(a, n), y = want_int(b, n); if (__builtin_add_overflow(x, y, &r)) runtime_error(n, "integer overflow in %s", node_src(n)); return v_int(r); }
    case OP_SUB: { int64_t x = want_int(a, n), y = want_int(b, n); if (__builtin_sub_overflow(x, y, &r)) runtime_error(n, "integer overflow in %s", node_src(n)); return v_int(r); }
    case OP_MUL: { int64_t x = want_int(a, n), y = want_int(b, n); if (__builtin_mul_overflow(x, y, &r)) runtime_error(n, "integer overflow in %s", node_src(n)); return v_int(r); }
    case OP_EQ: { int e = val_eq(a, b); drop(a); drop(b); return v_bool(e); }
    case OP_NE: { int e = val_eq(a, b); drop(a); drop(b); return v_bool(!e); }
    case OP_LT: case OP_LE: case OP_GT: case OP_GE: {
      if (a.tag != V_INT || b.tag != V_INT) runtime_error(n, "'<' and friends compare Int; compare text with text.compare(a, b)");
      int c = a.i < b.i ? -1 : a.i > b.i;
      return v_bool(op == OP_LT ? c < 0 : op == OP_LE ? c <= 0 : op == OP_GT ? c > 0 : c >= 0);
    }
    case OP_CAT:
      if (a.tag == V_TEXT && b.tag == V_TEXT) return text_concat(a, b);
      if ((a.tag == V_LIST || a.tag == V_RANGE) && (b.tag == V_LIST || b.tag == V_RANGE)) {
        int mark = temps_mark();
        Value r = list_concat(a, b);
        temps_release(mark);
        drop(a); drop(b);
        return r;
      }
      runtime_error(n, "'++' joins two Texts or two Lists, not %s and %s", tag_name(a), tag_name(b));
    }
    return v_unit();
  }
  case N_NOT: return v_bool(!want_bool(eval(n->kids[0], fr, 0), n));
  case N_IS: {
    Value v = eval(n->kids[0], fr, 0);
    if (v.tag != V_OBJ || v.o->ctor->owner != n->ctor->owner)
      runtime_error(n, "'%s is %s' needs a %s, but got %s", node_src(n->kids[0]), n->name, n->ctor->owner->name, tag_name(v));
    int r = v.o->ctor == n->ctor; drop(v);
    return v_bool(r);
  }
  case N_NEG: {
    int64_t x = want_int(eval(n->kids[0], fr, 0), n), r;
    if (__builtin_sub_overflow((int64_t)0, x, &r)) runtime_error(n, "integer overflow negating %lld", (long long)x);
    return v_int(r);
  }
  case N_IF: return want_bool(eval(n->kids[0], fr, 0), n->kids[0]) ? eval(n->kids[1], fr, tail) : eval(n->kids[2], fr, tail);
  case N_MATCH: {
    Value v = eval(n->kids[0], fr, 0);
    for (int i = 1; i < n->nkids; i++) {
      int mark = temps_mark();
      int hit = match_pat(n->kids[i]->kids[0], v, fr);   /* binds share parts of v (rule S17) */
      temps_release(mark);
      if (hit) { drop(v); return eval(n->kids[i]->kids[1], fr, tail); }
    }
    char *s = val_str(v);
    runtime_error(n, "no case matches %s", s);
  }
  case N_DO: return eval_block(n, fr, tail);
  case N_FOR: {
    Value src, acc = v_unit();
    if (n->kids[1] && n->kids[0]->effectful) { acc = eval(n->kids[1], fr, 0); src = eval(n->kids[0], fr, 0); }
    else { src = eval(n->kids[0], fr, 0); if (n->kids[1]) acc = eval(n->kids[1], fr, 0); }
    Node *body = n->kids[2];
    /* rule S17: the accumulator moves into its slot each step, so a body that uses it last
       can change it in place; the loop's names let go of their values when it ends */
    if (src.tag == V_RANGE) {
      for (int64_t i = src.r->lo; i < src.r->hi; i++) {
        if (++g_steps > step_budget) step_fail_for(n);   /* rule S20 */
        if (n->slot >= 0) slot_set(&fr->slots[n->slot], v_int(i));
        if (n->name2) slot_set(&fr->slots[n->slot2], acc);
        Value r = eval_block(body, fr, 0);
        if (n->name2) acc = r; else if (r.tag != V_UNIT) runtime_error(body, "the body of a 'for' without 'fold' must be Unit");
      }
    } else if (src.tag == V_LIST) {
      List *l = src.l;
      for (int64_t i = 0; i < l->len; i++) {
        if (++g_steps > step_budget) step_fail_for(n);   /* rule S20 */
        if (n->slot >= 0) slot_set(&fr->slots[n->slot], vdup(l->buf->items[l->off + i]));
        if (n->name2) slot_set(&fr->slots[n->slot2], acc);
        Value r = eval_block(body, fr, 0);
        if (n->name2) acc = r; else if (r.tag != V_UNIT) runtime_error(body, "the body of a 'for' without 'fold' must be Unit");
      }
    } else runtime_error(n->kids[0], "'for' walks a List or a range, not %s", tag_name(src));
    if (n->slot >= 0) slot_set(&fr->slots[n->slot], v_unit());
    if (n->name2) slot_set(&fr->slots[n->slot2], v_unit());
    drop(src);
    return acc;
  }
  case N_LAMBDA: return fn_value(n->fn, snapshot(fr));
  case N_RANGE: {
    Value lh[2]; eval_parts(n->kids, 2, lh, fr, 0);
    int64_t lo = want_int(lh[0], n), hi = want_int(lh[1], n);
    if (n->ival && __builtin_add_overflow(hi, (int64_t)1, &hi)) runtime_error(n, "range end overflows");
    int64_t span;
    if (hi > lo && __builtin_sub_overflow(hi, lo, &span)) runtime_error(n, "this range has more items than an Int can count");
    Range *r = rc_new(sizeof(Range), K_RANGE); r->lo = lo; r->hi = hi;
    Value v; v.tag = V_RANGE; v.r = r; return v;
  }
  default:
    runtime_error(n, "can't evaluate this node (%d)", n->kind);
  }
  return v_unit();
}

/* ---------- the native build's runtime (native.c compiles a body to LLVM IR that calls these) ----------
   Each helper does what the evaluator does at that step, with the same checks and messages, so
   a compiled body and an evaluated one can't differ. Values come in as tag and payload and go
   out through a pointer. */
#define IV(t, p) ((Value){ .tag = (ValTag)(t), .i = (p) })
void irt_eval(Value *out, Node *n, Frame *fr, int tail) { *out = eval_in(n, fr, tail); }
__attribute__((noreturn)) void irt_depth_fail(Node *n) {
  call_depth = 0;
  runtime_error(n, "'%s' nests more than %d levels deep; make the recursion a last-step call by name, or loop with 'for'", cur_fn ? cur_fn->name : "main", MAX_DEPTH);
}
__attribute__((noreturn)) void irt_int_fail(Node *at, int32_t t, int64_t p) { want_int(IV(t, p), at); abort(); }
__attribute__((noreturn)) void irt_bool_fail(Node *at, int32_t t, int64_t p) { want_bool(IV(t, p), at); abort(); }
__attribute__((noreturn)) void irt_ovf(Node *n) { runtime_error(n, "integer overflow in %s", node_src(n)); }
__attribute__((noreturn)) void irt_neg_ovf(Node *n, int64_t x) { runtime_error(n, "integer overflow negating %lld", (long long)x); }
__attribute__((noreturn)) void irt_cmp_fail(Node *n) { runtime_error(n, "'<' and friends compare Int; compare text with text.compare(a, b)"); }
int irt_eq(int32_t at, int64_t ap, int32_t bt, int64_t bp) {
  Value a = IV(at, ap), b = IV(bt, bp);
  int e = val_eq(a, b); drop(a); drop(b); return e;
}
void irt_cat(Value *out, Node *n, int32_t at, int64_t ap, int32_t bt, int64_t bp) {
  Value a = IV(at, ap), b = IV(bt, bp);
  if (a.tag == V_TEXT && b.tag == V_TEXT) { *out = text_concat(a, b); return; }
  if ((a.tag == V_LIST || a.tag == V_RANGE) && (b.tag == V_LIST || b.tag == V_RANGE)) {
    int mark = temps_mark();
    Value r = list_concat(a, b);
    temps_release(mark);
    drop(a); drop(b);
    *out = r; return;
  }
  runtime_error(n, "'++' joins two Texts or two Lists, not %s and %s", tag_name(a), tag_name(b));
}
/* a call whose callee is known: a builtin or a named function (eval_call after its arguments) */
void irt_call(Value *out, Node *n, Value *args, int tail) {
  Node *callee = n->kids[0];
  int nargs = n->nkids - 1;
  if (callee->kind == N_QNAME) { cmp_site = n; *out = builtin_owned(callee->bi, args, n); return; }
  Fn *f = n->fn;
  if (f->is_extern) { *out = call_fn(f, NULL, args, nargs); return; }
  if (tail) {
    tc.fn = f; tc.env = NULL; tc.n = nargs;
    memcpy(tc.args, args, sizeof(Value) * nargs);
    out->tag = V_TAIL; out->i = 0; return;
  }
  *out = call_fn(f, NULL, args, nargs);
}
/* a call through a function value, after the value and the arguments */
void irt_call_value(Value *out, Node *n, int32_t ft, int64_t fp, Value *args, int tail) {
  Value fv = IV(ft, fp);
  int nargs = n->nkids - 1;
  Node *callee = n->kids[0];
  if (fv.tag != V_FN) runtime_error(n, "'%s' is not a function", node_src(callee));
  if (fv.c->bi >= 0 || fv.c->fn->is_extern) { Value r = apply_value(fv, args, nargs); drop(fv); *out = r; return; }
  Fn *f = fv.c->fn; Frame *env = fv.c->env;
  if (f->nparams != nargs) runtime_error(n, "this function takes %d argument(s), not %d", f->nparams, nargs);
  if (f->effects & ~cur_effects) runtime_error(n, "this call uses %s, which isn't declared here", effects_str(f->effects & ~cur_effects));
  if (tail && (cur_effects & forever_bit)) {   /* rule S19: a call through a value nests, outside forever code */
    frame_inc(env);
    drop(fv);
    tc.fn = f; tc.env = env; tc.n = nargs;
    memcpy(tc.args, args, sizeof(Value) * nargs);
    out->tag = V_TAIL; out->i = 0; return;
  }
  Value r = call_fn(f, env, args, nargs);
  drop(fv);
  *out = r;
}
void irt_field(Value *out, Node *n, int32_t t, int64_t p) {
  Value o = IV(t, p);
  if (o.tag != V_OBJ || !o.o->ctor->owner->is_record) runtime_error(n, "'.%s' reads a record field, but this is %s", n->name, tag_name(o));
  if (o.o->ctor == n->ctor) { Value r = vdup(o.o->f[n->field_index]); drop(o); *out = r; return; }
  Ctor *c = o.o->ctor;
  for (int k = 0; k < c->nfields; k++) if (c->fnames[k] == n->name) { Value r = vdup(o.o->f[k]); drop(o); *out = r; return; }
  runtime_error(n, "%s has no field '%s'", c->name, n->name);
}
void irt_ctor(Value *out, Node *n, Value *f) {   /* eval_ctor after its fields, for a constructor with fields */
  for (int i = 0; i < n->nkids; i++)
    if (!check_val_type(f[i], n->ctor->ftypes[i], NULL) && !owner_tparam(n->ctor, n->ctor->ftypes[i]))
      runtime_error(n, "%s.%s is %s, not %s", n->ctor->name, n->ctor->fnames[i], type_str(n->ctor->ftypes[i]), tag_name(f[i]));
  *out = v_obj(n->ctor, f, n->nkids);
}
void irt_list(Value *out, Value *items, int64_t n) { *out = v_list(items, n); }
void irt_interp(Value *out, Node *n, Value *parts) { *out = interp_parts(n, parts); }
void irt_range(Value *out, Node *n, Value *lh) {
  int64_t lo = want_int(lh[0], n), hi = want_int(lh[1], n);
  if (n->ival && __builtin_add_overflow(hi, (int64_t)1, &hi)) runtime_error(n, "range end overflows");
  int64_t span;
  if (hi > lo && __builtin_sub_overflow(hi, lo, &span)) runtime_error(n, "this range has more items than an Int can count");
  Range *r = rc_new(sizeof(Range), K_RANGE); r->lo = lo; r->hi = hi;
  out->tag = V_RANGE; out->r = r;
}
int irt_is(Node *n, int32_t t, int64_t p) {
  Value v = IV(t, p);
  if (v.tag != V_OBJ || v.o->ctor->owner != n->ctor->owner)
    runtime_error(n, "'%s is %s' needs a %s, but got %s", node_src(n->kids[0]), n->name, n->ctor->owner->name, tag_name(v));
  int r = v.o->ctor == n->ctor; drop(v);
  return r;
}
int irt_match(Node *pat, int32_t t, int64_t p, Frame *fr) {
  int mark = temps_mark();
  int hit = match_pat(pat, IV(t, p), fr);
  temps_release(mark);
  return hit;
}
__attribute__((noreturn)) void irt_nomatch(Node *n, int32_t t, int64_t p) { char *s = val_str(IV(t, p)); runtime_error(n, "no case matches %s", s); }
void irt_try(Value *out, Node *s, int32_t t, int64_t p) {   /* 'let x = try e', after e */
  Value v = IV(t, p);
  if (v.tag != V_OBJ || (v.o->ctor != ctor_ok && v.o->ctor != ctor_err && v.o->ctor != ctor_some && v.o->ctor != ctor_none))
    runtime_error(s, "'try' needs a Result or an Option, but this is %s", tag_name(v));
  if (v.o->ctor == ctor_err || v.o->ctor == ctor_none) {
    if (!try_jmp) runtime_error(s, "'try' outside a function");
    try_val = v;
    longjmp(*try_jmp, 1);
  }
  Value x = vdup(v.o->f[0]); drop(v); *out = x;
}
__attribute__((noreturn)) void irt_unit_fail(Node *s, int32_t t, int64_t p) {
  runtime_error(s, "this statement's value (%s) would be thrown away; write 'let _ = ...' to drop it", tag_name(IV(t, p)));
}
__attribute__((noreturn)) void irt_for_fail(Node *src, int32_t t, int64_t p) { runtime_error(src, "'for' walks a List or a range, not %s", tag_name(IV(t, p))); }
__attribute__((noreturn)) void irt_forbody_fail(Node *body) { runtime_error(body, "the body of a 'for' without 'fold' must be Unit"); }
void irt_short_cat(Value *out, Node *n, Value *items, int32_t bt, int64_t bp) { *out = short_cat(n, items, IV(bt, bp)); }
void irt_update(Value *out, Node *n, int32_t ot, int64_t op, Value *nv) { *out = update_with(n, IV(ot, op), nv); }

#ifdef INTENT_NATIVE
/* ---------- the native build's direct calls (native.c) ----------
   A compiled call to a compiled function takes call_fn's steps in the IR when the contracts
   can't be checked on that call (rule S12: one recursion group, or no contracts) and the
   frame can live on the stack; these do the rare steps. */
/* what check_val_type asks of a value of type t: a tag, or -1 any value, -2 List or Range,
   -3 ask check_val_type at run time */
int irt_type_tag(Type *t, Fn *f) {
  if (t->kind == TY_FN) return V_FN;
  static pthread_once_t once = PTHREAD_ONCE_INIT;
  pthread_once(&once, core_type_names);
  const char *n = t->name;
  if (n == I) return V_INT;
  if (n == B) return V_BOOL;
  if (n == T) return V_TEXT;
  if (n == U) return V_UNIT;
  if (n == L) return -2;
  if (is_tparam(f, n)) return -1;
  return -3;
}
void irt_check_arg(Fn *f, int i, int32_t t, int64_t p) {
  if (!check_val_type(IV(t, p), f->ptypes[i], f))
    runtime_error(f->body, "'%s' expects %s for '%s' but got %s", f->name, type_str(f->ptypes[i]), f->pnames[i], tag_name(IV(t, p)));
}
void irt_check_ret(Fn *f, int32_t t, int64_t p) {
  if (!check_val_type(IV(t, p), f->ret, f))
    runtime_error(f->body, "'%s' promises %s but returned %s", f->name, type_str(f->ret), tag_name(IV(t, p)));
}
__attribute__((noreturn)) void irt_call_depth_fail(Fn *f) {
  call_depth = 0;
  runtime_error(f->body, "'%s' nests more than %d levels deep; make the recursion a last-step call by name, or loop with 'for'", f->name, MAX_DEPTH);
}
void irt_drop_slots(Frame *fr) { frame_release(fr); }
/* rule S19: call_fn's measure step, for a direct call (caller is cur_fn at the call) or for a
   body that goes round again (caller is f) */
void irt_measure(Fn *f, Frame *fr, Fn *caller) { measure_step(f, fr, caller && caller->group == f->group); }
/* f's body, run by native code on frame fr, gave back a last-step call: call_fn's steps from
   there. cur_fn is the caller's again; saved_eff is the caller's effects. */
void irt_tail_resume(Value *out, Fn *f, Frame *fr, uint32_t saved_eff) {
  frame_release(fr);
  cur_effects = saved_eff;
  resume_prev = f;
  *out = call_fn(tc.fn, tc.env, tc.args, tc.n);
}
#endif
