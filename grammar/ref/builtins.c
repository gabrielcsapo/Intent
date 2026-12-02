/* The round-1 standard library. Every function that can fail returns Option or Result. */
#include "ref.h"
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

Ctor *ctor_some, *ctor_none, *ctor_ok, *ctor_err, *ctor_less, *ctor_equal, *ctor_greater, *ctor_split;
static void text_ctors(void);
int g_argc; char **g_argv;

#define A(i) (a[i])
static int64_t I(Value v, Node *at) { if (v.tag != V_INT) runtime_error(at, "expected Int"); return v.i; }
static Text *T(Value v, Node *at) { if (v.tag != V_TEXT) runtime_error(at, "expected Text"); return v.t; }
static List *L(Value v, Node *at) { List *l = as_list(v); if (!l) runtime_error(at, "expected List"); return l; }
static Value item(List *l, int64_t i) { return l->buf->items[l->off + i]; }
/* Rule S17: a builtin borrows its arguments and returns a value of its own, so a part of an
   argument it hands back is shared with dup. pure_apply hands its arguments over. */
static Value new_list(int64_t n, Value **items) { Value out = list_with_cap(n, n); *items = out.l->buf->items; return out; }

static Value pure_apply(Value f, Value *args, int n, Node *at) {
  if (f.tag != V_FN) runtime_error(at, "expected a function");
  if (f.c->bi < 0 && f.c->fn->effects) runtime_error(at, "this library function takes a pure function, but the one given uses %s", effects_str(f.c->fn->effects));
  unsigned save = cur_effects; cur_effects = 0;
  Value r = apply_value(f, args, n);
  cur_effects = save;
  return r;
}
static int pure_bool(Value f, Value x, Node *at) {   /* x is borrowed */
  x = vdup(x);
  Value r = pure_apply(f, &x, 1, at);
  if (r.tag != V_BOOL) runtime_error(at, "the function must return Bool");
  return (int)r.i;
}

/* ---------- int ---------- */
static Value int_to_text(Value *a, Node *at) { char b[32]; snprintf(b, sizeof b, "%lld", (long long)I(A(0), at)); return v_cstr(b); }
static Value int_parse(Value *a, Node *at) {
  Text *t = T(A(0), at);
  int64_t i = 0, v = 0; int neg = 0;
  if (t->len == 0) return v_none();
  if (t->s[0] == '-') { neg = 1; i = 1; if (t->len == 1) return v_none(); }
  for (; i < t->len; i++) {
    char c = t->s[i];
    if (c < '0' || c > '9') return v_none();
    if (__builtin_mul_overflow(v, (int64_t)10, &v)) return v_none();
    if (neg ? __builtin_sub_overflow(v, (int64_t)(c - '0'), &v) : __builtin_add_overflow(v, (int64_t)(c - '0'), &v)) return v_none();
  }
  return v_some(v_int(v));
}
static void divcheck(int64_t x, int64_t y, Node *at) {
  if (y == 0) runtime_error(at, "division by zero");
  if (x == INT64_MIN && y == -1) runtime_error(at, "integer overflow in division");
}
static Value int_floor_div(Value *a, Node *at) { int64_t x = I(A(0), at), y = I(A(1), at); divcheck(x, y, at); int64_t q = x / y; if ((x % y != 0) && ((x < 0) != (y < 0))) q--; return v_int(q); }
static Value int_trunc_div(Value *a, Node *at) { int64_t x = I(A(0), at), y = I(A(1), at); divcheck(x, y, at); return v_int(x / y); }
static Value int_floor_mod(Value *a, Node *at) { int64_t x = I(A(0), at), y = I(A(1), at); divcheck(x, y, at); int64_t r = x % y; if (r != 0 && ((r < 0) != (y < 0))) r += y; return v_int(r); }
static Value int_trunc_rem(Value *a, Node *at) { int64_t x = I(A(0), at), y = I(A(1), at); divcheck(x, y, at); return v_int(x % y); }
static Value int_max(Value *a, Node *at) { int64_t x = I(A(0), at), y = I(A(1), at); return v_int(x > y ? x : y); }
static Value int_min(Value *a, Node *at) { int64_t x = I(A(0), at), y = I(A(1), at); return v_int(x < y ? x : y); }
static Value int_abs(Value *a, Node *at) { int64_t x = I(A(0), at); if (x == INT64_MIN) runtime_error(at, "integer overflow in abs"); return v_int(x < 0 ? -x : x); }
static Value bool_to_text(Value *a, Node *at) { if (A(0).tag != V_BOOL) runtime_error(at, "expected Bool"); return v_cstr(A(0).i ? "true" : "false"); }

/* ---------- text ---------- */
static Value text_byte_length(Value *a, Node *at) { return v_int(T(A(0), at)->len); }
static Value text_char_count(Value *a, Node *at) {
  Text *t = T(A(0), at); int64_t n = 0;
  for (int64_t i = 0; i < t->len; i++) if (((unsigned char)t->s[i] & 0xC0) != 0x80) n++;
  return v_int(n);
}
static const char *find_bytes(const char *h, int64_t hn, const char *nd, int64_t nn) {
  if (nn == 0) return h;
  for (int64_t i = 0; i + nn <= hn; i++) if (h[i] == nd[0] && memcmp(h + i, nd, nn) == 0) return h + i;
  return NULL;
}
static Value text_split(Value *a, Node *at) {
  Text *t = T(A(0), at), *sep = T(A(1), at);
  if (sep->len == 0) runtime_error(at, "text.split needs a non-empty separator; use text.chars or text.bytes to take text apart");
  const char *p = t->s, *end = t->s + t->len, *q;
  int64_t count = 1;
  while ((q = find_bytes(p, end - p, sep->s, sep->len))) { count++; p = q + sep->len; }
  Value *items; Value out = new_list(count, &items);
  p = t->s;
  for (int64_t k = 0;; k++) {
    q = find_bytes(p, end - p, sep->s, sep->len);
    items[k] = v_text(p, q ? q - p : end - p);
    if (!q) break;
    p = q + sep->len;
  }
  return out;
}
static Value text_split_once(Value *a, Node *at) {
  Text *t = T(A(0), at), *sep = T(A(1), at);
  if (sep->len == 0) runtime_error(at, "text.split_once needs a non-empty separator");
  const char *q = find_bytes(t->s, t->len, sep->s, sep->len);
  if (!q) return v_none();
  Value f[2] = { v_text(t->s, q - t->s), v_text(q + sep->len, t->s + t->len - q - sep->len) };
  text_ctors();
  return v_some(v_obj(ctor_split, f, 2));
}
static Value text_join(Value *a, Node *at) {
  List *l = L(A(0), at); Text *sep = T(A(1), at);
  int64_t n = 0;
  for (int64_t i = 0; i < l->len; i++) n += T(item(l, i), at)->len + (i ? sep->len : 0);
  Text *r = text_new(n);
  char *p = r->s;
  for (int64_t i = 0; i < l->len; i++) {
    if (i) { memcpy(p, sep->s, sep->len); p += sep->len; }
    Text *x = item(l, i).t; memcpy(p, x->s, x->len); p += x->len;
  }
  *p = 0;
  return v_text_take(r);
}
static int is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; }
static Value int_parse_natural(Value *a, Node *at) {
  Text *t = T(A(0), at);
  int64_t v = 0;
  if (t->len == 0) return v_none();
  for (int64_t i = 0; i < t->len; i++) {
    char c = t->s[i];
    if (c < '0' || c > '9') return v_none();
    if (__builtin_mul_overflow(v, (int64_t)10, &v) || __builtin_add_overflow(v, (int64_t)(c - '0'), &v)) return v_none();
  }
  return v_some(v_int(v));
}
static Value text_words(Value *a, Node *at) {
  Text *t = T(A(0), at);
  int64_t count = 0;
  for (int64_t i = 0; i < t->len;) { while (i < t->len && is_space(t->s[i])) i++; if (i < t->len) count++; while (i < t->len && !is_space(t->s[i])) i++; }
  Value out = list_with_cap(count, count);
  ListBuf *b = out.l->buf;
  int64_t k = 0;
  for (int64_t i = 0; i < t->len;) {
    while (i < t->len && is_space(t->s[i])) i++;
    int64_t s = i;
    while (i < t->len && !is_space(t->s[i])) i++;
    if (i > s) b->items[k++] = v_text(t->s + s, i - s);
  }
  b->used = k; out.l->len = k;
  return out;
}
static Value text_count(Value *a, Node *at) {
  Text *t = T(A(0), at), *nd = T(A(1), at);
  if (nd->len == 0) runtime_error(at, "text.count needs a non-empty needle");
  int64_t n = 0;
  if (nd->len == 1) { char c = nd->s[0]; for (int64_t i = 0; i < t->len; i++) n += t->s[i] == c; return v_int(n); }
  const char *p = t->s, *end = t->s + t->len;
  while ((p = find_bytes(p, end - p, nd->s, nd->len))) { n++; p += nd->len; }
  return v_int(n);
}
static Value text_contains(Value *a, Node *at) { Text *t = T(A(0), at), *n = T(A(1), at); return v_bool(find_bytes(t->s, t->len, n->s, n->len) != NULL); }
static Value text_starts_with(Value *a, Node *at) { Text *t = T(A(0), at), *p = T(A(1), at); return v_bool(t->len >= p->len && memcmp(t->s, p->s, p->len) == 0); }
static Value text_ends_with(Value *a, Node *at) { Text *t = T(A(0), at), *p = T(A(1), at); return v_bool(t->len >= p->len && memcmp(t->s + t->len - p->len, p->s, p->len) == 0); }
static Value text_strip_prefix(Value *a, Node *at) {
  Text *t = T(A(0), at), *p = T(A(1), at);
  if (t->len >= p->len && memcmp(t->s, p->s, p->len) == 0) return v_some(v_text(t->s + p->len, t->len - p->len));
  return v_none();
}
static Value text_find(Value *a, Node *at) { Text *t = T(A(0), at), *n = T(A(1), at); const char *q = find_bytes(t->s, t->len, n->s, n->len); return q ? v_some(v_int(q - t->s)) : v_none(); }
static Value text_find_from(Value *a, Node *at) {
  Text *t = T(A(0), at), *n = T(A(1), at); int64_t s = I(A(2), at);
  if (s < 0 || s > t->len) return v_none();
  const char *q = find_bytes(t->s + s, t->len - s, n->s, n->len); return q ? v_some(v_int(q - t->s)) : v_none();
}
static Value text_slice(Value *a, Node *at) {
  Text *t = T(A(0), at); int64_t s = I(A(1), at), e = I(A(2), at);
  if (s < 0 || e < s || e > t->len) return v_none();
  return v_some(v_text(t->s + s, e - s));
}
static Value text_trim(Value *a, Node *at) {
  Text *t = T(A(0), at); int64_t s = 0, e = t->len;
  while (s < e && is_space(t->s[s])) s++;
  while (e > s && is_space(t->s[e - 1])) e--;
  return v_text(t->s + s, e - s);
}
static Value text_case(Value *a, Node *at, int upper) {
  Text *t = T(A(0), at); Value r = v_text(t->s, t->len);
  for (int64_t i = 0; i < t->len; i++) {
    char c = r.t->s[i];
    if (upper && c >= 'a' && c <= 'z') r.t->s[i] = c - 32;
    if (!upper && c >= 'A' && c <= 'Z') r.t->s[i] = c + 32;
  }
  return r;
}
static Value text_ascii_lower(Value *a, Node *at) { return text_case(a, at, 0); }
static Value text_ascii_upper(Value *a, Node *at) { return text_case(a, at, 1); }
static Value text_replace(Value *a, Node *at) {
  Text *t = T(A(0), at), *from = T(A(1), at), *to = T(A(2), at);
  if (from->len == 0) runtime_error(at, "text.replace needs a non-empty pattern");
  char *buf = NULL; size_t len = 0; FILE *f = open_memstream(&buf, &len);
  const char *p = t->s, *end = t->s + t->len, *q;
  while ((q = find_bytes(p, end - p, from->s, from->len))) { fwrite(p, 1, q - p, f); fwrite(to->s, 1, to->len, f); p = q + from->len; }
  fwrite(p, 1, end - p, f);
  fclose(f);
  Value r = v_text(buf, (int64_t)len); free(buf); return r;
}
static Value text_repeat(Value *a, Node *at) {
  Text *t = T(A(0), at); int64_t n = I(A(1), at);
  if (n < 0) runtime_error(at, "text.repeat needs a count >= 0");
  int64_t total;
  if (__builtin_mul_overflow(t->len, n, &total) || total > ((int64_t)1 << 40)) runtime_error(at, "text.repeat would make more than 2^40 bytes");
  Text *r = text_new(total);   /* rule S17: more than a task may hold fails here, before any copying */
  for (int64_t i = 0; i < n; i++) memcpy(r->s + i * t->len, t->s, t->len);
  r->s[r->len] = 0;
  return v_text_take(r);
}
static Value text_pad_left(Value *a, Node *at) {
  Text *t = T(A(0), at); int64_t w = I(A(1), at); Text *fill = T(A(2), at);
  if (fill->len != 1) runtime_error(at, "text.pad_left needs a one-byte fill");
  if (t->len >= w) return vdup(A(0));
  if (w > ((int64_t)1 << 40)) runtime_error(at, "text.pad_left would make more than 2^40 bytes");
  Text *r = text_new(w);
  memset(r->s, fill->s[0], w - t->len); memcpy(r->s + w - t->len, t->s, t->len); r->s[w] = 0;
  return v_text_take(r);
}
static Value text_byte_at(Value *a, Node *at) {
  Text *t = T(A(0), at); int64_t i = A(1).i;
  return i >= 0 && i < t->len ? v_some(v_int((unsigned char)t->s[i])) : v_none();
}
static Value text_bytes(Value *a, Node *at) {
  Text *t = T(A(0), at);
  Value out = list_with_cap(t->len, t->len);
  ListBuf *b = out.l->buf;
  for (int64_t i = 0; i < t->len; i++) b->items[i] = v_int((unsigned char)t->s[i]);
  return out;
}
static Value text_chars(Value *a, Node *at) {
  Text *t = T(A(0), at);
  Value out = list_with_cap(t->len, t->len);
  ListBuf *b = out.l->buf;
  int64_t k = 0;
  for (int64_t i = 0; i < t->len;) {
    int64_t s = i++;
    while (i < t->len && ((unsigned char)t->s[i] & 0xC0) == 0x80) i++;
    b->items[k++] = v_text(t->s + s, i - s);
  }
  b->used = k; out.l->len = k;
  return out;
}
static Value order(int c) { text_ctors(); return v_obj(c < 0 ? ctor_less : c > 0 ? ctor_greater : ctor_equal, NULL, 0); }
static Value text_compare(Value *a, Node *at) { T(A(0), at); T(A(1), at); return order(val_cmp(A(0), A(1))); }

/* ---------- list ---------- */
static Value list_length(Value *a, Node *at) { L(A(0), at); return v_int(list_len(A(0))); }
static Value list_get(Value *a, Node *at) {
  int64_t i = I(A(1), at), n = list_len(A(0));
  if (i < 0 || i >= n) return v_none();
  return v_some(vdup(list_at(A(0), i)));
}
static Value list_first(Value *a, Node *at) { L(A(0), at); return list_len(A(0)) ? v_some(vdup(list_at(A(0), 0))) : v_none(); }
static Value list_last(Value *a, Node *at) { L(A(0), at); int64_t n = list_len(A(0)); return n ? v_some(vdup(list_at(A(0), n - 1))) : v_none(); }
/* Rule S20: each item of a map starts from the steps the map started with, so par_map can run
   them apart and fail at the same step as map; afterwards their steps add up. */
static void map_steps_done(int64_t s0, int64_t used, Node *at) {
  g_steps = s0 + used;
  if (used > step_budget || g_steps > step_budget) step_fail_map(at);
}
static Value list_map(Value *a, Node *at) {
  List *l = L(A(0), at); Value *out; Value r = new_list(l->len, &out);
  int64_t s0 = g_steps, used = 0;
  for (int64_t i = 0; i < l->len; i++) {
    g_steps = s0;
    Value x = vdup(item(l, i)); out[i] = pure_apply(A(1), &x, 1, at);
    used += g_steps - s0; if (used > step_budget) break;
  }
  map_steps_done(s0, used, at);
  return r;
}

/* Workers take the next item from a shared counter, so uneven items balance out.
   Rule S4: par_map has map's outcome, failures included. A worker that fails records the
   index; items after the lowest failing index are skipped; once every worker is done, the
   failure at the lowest index is the one reported, as map would report it. An item before
   it that never finishes keeps par_map from finishing, as it would keep map. */
/* Rule S17: each item records the most memory it held over what it started with (peak) and what
   its result holds (kept). Afterwards the items are walked in order, as list.map would run
   them, each starting with what the items before it kept, so par_map runs out of memory
   exactly where map would. */
typedef struct { int64_t peak, kept; const char *fn; int64_t steps; } ItemMem;
typedef struct { List *l; Value f; int64_t *next; Value *out; int64_t *fail_at; int64_t failed; int line; int depth0; int64_t heap0, cap, others, steps0; ItemMem *mem; char msg[900]; } MapJob;
static void *map_worker(void *p) {
  MapJob *j = p;
  stack_note_base();
  cur_effects = 0;
  heap_cap = j->cap; heap_others = j->others;   /* rule S17: the caller's share of the program's cap */
  j->failed = -1;
  jmp_buf jb; test_jmp = &jb;
  volatile int64_t i = 0;
  if (setjmp(jb)) {
    j->failed = i; j->line = err_line; snprintf(j->msg, sizeof j->msg, "%s", err_raw);
    j->mem[i].peak = heap_peak - j->heap0; j->mem[i].fn = heap_peak_fn;
    int64_t cur = __atomic_load_n(j->fail_at, __ATOMIC_RELAXED);
    while (i < cur && !__atomic_compare_exchange_n(j->fail_at, &cur, i, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
    test_jmp = NULL;
    mem_thread_exit();
    return NULL;
  }
  for (;;) {
    i = __atomic_fetch_add(j->next, 1, __ATOMIC_RELAXED);
    if (i >= j->l->len || i > __atomic_load_n(j->fail_at, __ATOMIC_RELAXED)) break;
    call_depth = j->depth0;   /* each item starts as deep as list.map would start it (rule S6) */
    g_steps = j->steps0;      /* and from the same steps (rule S20) */
    heap_live = heap_peak = j->heap0;   /* and with no more memory than list.map would (rule S17) */
    heap_peak_fn = NULL;
    Value x = vdup(item(j->l, i)); j->out[i] = apply_value(j->f, &x, 1);
    j->mem[i].peak = heap_peak - j->heap0; j->mem[i].fn = heap_peak_fn; j->mem[i].kept = heap_live - j->heap0;
    j->mem[i].steps = g_steps - j->steps0;
  }
  test_jmp = NULL;
  mem_thread_exit();
  return NULL;
}
static Value list_par_map(Value *a, Node *at) {
  List *l = L(A(0), at);
  if (A(1).tag != V_FN) runtime_error(at, "expected a function");
  if (A(1).c->bi < 0 && A(1).c->fn->effects) runtime_error(at, "list.par_map takes a pure function");
  Value *out; Value r = new_list(l->len, &out);
  long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
  int k = ncpu < 1 ? 1 : ncpu > 16 ? 16 : (int)ncpu;
  if (l->len < k) k = (int)l->len;
  if (k <= 1) {
    int64_t s0 = g_steps, used = 0;
    for (int64_t i = 0; i < l->len; i++) {
      g_steps = s0;
      Value x = vdup(item(l, i)); out[i] = pure_apply(A(1), &x, 1, at);
      used += g_steps - s0; if (used > step_budget) break;
    }
    map_steps_done(s0, used, at);
    return r;
  }
  /* rule S17: every worker reads the list and the function, so they are shared, but still
     counted here, as list.map would count them */
  Value lv; lv.tag = V_LIST; lv.l = l; val_lend(lv); val_lend(A(1));
  pthread_t th[16]; void *stk[16]; MapJob *jobs = calloc(16, sizeof(MapJob));
  ItemMem *mem = calloc((size_t)l->len, sizeof(ItemMem));
  if (!mem) die("out of memory");
  int64_t next = 0, fail_at = INT64_MAX;
  for (int t = 0; t < k; t++) {
    jobs[t].l = l; jobs[t].f = A(1); jobs[t].out = out; jobs[t].next = &next; jobs[t].fail_at = &fail_at; jobs[t].depth0 = call_depth;
    jobs[t].heap0 = heap_live; jobs[t].cap = heap_cap; jobs[t].others = heap_others; jobs[t].mem = mem; jobs[t].steps0 = g_steps;
    if (eval_thread_start(&th[t], map_worker, &jobs[t], &stk[t])) die("can't start a thread for list.par_map");
  }
  for (int t = 0; t < k; t++) eval_thread_join(th[t], stk[t]);
  int64_t base = heap_live, upto = fail_at == INT64_MAX ? l->len : fail_at + 1;
  int64_t s0 = g_steps, used = 0;
  for (int64_t i = 0; i < upto; i++) {   /* list.map's order: the first item to run out is the one reported */
    int64_t tot = base + mem[i].peak;
    if (tot > heap_cap) { const char *fn = mem[i].fn ? mem[i].fn : "main"; free(mem); free(jobs); heap_over_at(fn, tot); }
    if (tot > heap_peak) { heap_peak = tot; heap_peak_fn = mem[i].fn; }   /* for a par_map this one runs inside */
    base += mem[i].kept;
    if (i != fail_at && (used += mem[i].steps) > step_budget) { free(mem); free(jobs); map_steps_done(s0, used, at); }   /* rule S20, as list.map checks after each item */
  }
  free(mem);
  if (fail_at != INT64_MAX)
    for (int t = 0; t < k; t++) if (jobs[t].failed == fail_at) { MapJob *j = &jobs[t]; runtime_error_line(j->line, j->msg); }
  free(jobs);
  heap_live = base;   /* the results are this thread's now */
  map_steps_done(s0, used, at);
  return r;
}
static Value list_filter(Value *a, Node *at) {
  List *l = L(A(0), at); Value *out; Value r = new_list(l->len, &out); int64_t k = 0;
  for (int64_t i = 0; i < l->len; i++) if (pure_bool(A(1), item(l, i), at)) out[k++] = vdup(item(l, i));
  r.l->len = k; r.l->buf->used = k;
  return r;
}
static Value list_sum(Value *a, Node *at) {
  List *l = L(A(0), at); int64_t s = 0;
  for (int64_t i = 0; i < l->len; i++) if (__builtin_add_overflow(s, I(item(l, i), at), &s)) runtime_error(at, "integer overflow in list.sum");
  return v_int(s);
}
static Value list_count(Value *a, Node *at) { List *l = L(A(0), at); int64_t n = 0; for (int64_t i = 0; i < l->len; i++) n += pure_bool(A(1), item(l, i), at); return v_int(n); }
static Value list_any(Value *a, Node *at) { List *l = L(A(0), at); for (int64_t i = 0; i < l->len; i++) if (pure_bool(A(1), item(l, i), at)) return v_bool(1); return v_bool(0); }
static Value list_all(Value *a, Node *at) { List *l = L(A(0), at); for (int64_t i = 0; i < l->len; i++) if (!pure_bool(A(1), item(l, i), at)) return v_bool(0); return v_bool(1); }
static Value list_reverse(Value *a, Node *at) { List *l = L(A(0), at); Value *out; Value r = new_list(l->len, &out); for (int64_t i = 0; i < l->len; i++) out[i] = vdup(item(l, l->len - 1 - i)); return r; }
static void msort(Value *v, Value *tmp, int64_t n) {
  if (n < 2) return;
  int64_t m = n / 2;
  msort(v, tmp, m); msort(v + m, tmp, n - m);
  int64_t i = 0, j = m, k = 0;
  while (i < m && j < n) tmp[k++] = val_cmp(v[j], v[i]) < 0 ? v[j++] : v[i++];
  while (i < m) tmp[k++] = v[i++];
  while (j < n) tmp[k++] = v[j++];
  memcpy(v, tmp, sizeof(Value) * n);
}
static Value list_sort(Value *a, Node *at) {
  List *l = L(A(0), at); Value *out; Value r = new_list(l->len, &out);
  for (int64_t i = 0; i < l->len; i++) out[i] = vdup(item(l, i));
  Value *tmp = malloc(sizeof(Value) * (l->len ? l->len : 1)); msort(out, tmp, l->len); free(tmp);
  return r;
}
static Value slice(List *l, int64_t off, int64_t len) { return list_view(l->buf, l->off + off, len); }
static Value list_take(Value *a, Node *at) { List *l = L(A(0), at); int64_t n = I(A(1), at); if (n < 0) runtime_error(at, "list.take needs a count >= 0"); return slice(l, 0, n < l->len ? n : l->len); }
static Value list_drop(Value *a, Node *at) { List *l = L(A(0), at); int64_t n = I(A(1), at); if (n < 0) runtime_error(at, "list.drop needs a count >= 0"); if (n > l->len) n = l->len; return slice(l, n, l->len - n); }
static Value list_contains(Value *a, Node *at) { List *l = L(A(0), at); for (int64_t i = 0; i < l->len; i++) if (val_eq(item(l, i), A(1))) return v_bool(1); return v_bool(0); }
static Value list_find(Value *a, Node *at) { List *l = L(A(0), at); for (int64_t i = 0; i < l->len; i++) if (pure_bool(A(1), item(l, i), at)) return v_some(vdup(item(l, i))); return v_none(); }
static Value list_concat_all(Value *a, Node *at) {
  List *l = L(A(0), at); int64_t n = 0;
  for (int64_t i = 0; i < l->len; i++) { Value x = item(l, i); if (x.tag != V_LIST && x.tag != V_RANGE) runtime_error(at, "list.concat takes a list of lists"); n += list_len(x); }
  Value *out; Value r = new_list(n, &out); int64_t k = 0;
  for (int64_t i = 0; i < l->len; i++) { Value x = item(l, i); int64_t m = list_len(x); for (int64_t j = 0; j < m; j++) out[k++] = vdup(list_at(x, j)); }
  return r;
}

/* ---------- dict (sorted; changed in place when nothing else holds it, else copied: rule S17) ---------- */
static Value dict_new(int64_t n) {
  Dict *d = rc_new(sizeof(Dict), K_DICT); d->n = n; d->cap = n < 4 ? 4 : n;
  d->keys = raw_new(sizeof(Value) * d->cap); d->vals = raw_new(sizeof(Value) * d->cap);
  Value v; v.tag = V_DICT; v.d = d; return v;
}
static void dict_room(Dict *d) {   /* room for one more entry */
  if (d->n < d->cap) return;
  int64_t cap = d->cap * 2;
  d->keys = raw_grow(d->keys, sizeof(Value) * d->cap, sizeof(Value) * cap);
  d->vals = raw_grow(d->vals, sizeof(Value) * d->cap, sizeof(Value) * cap);
  d->cap = cap;
}
static Dict *D(Value v, Node *at) { if (v.tag != V_DICT) runtime_error(at, "expected Dict"); return v.d; }
static int64_t dfind(Dict *d, Value k, int *found) {
  int64_t lo = 0, hi = d->n;
  while (lo < hi) { int64_t m = (lo + hi) / 2; int c = val_cmp(d->keys[m], k); if (c == 0) { *found = 1; return m; } if (c < 0) lo = m + 1; else hi = m; }
  *found = 0; return lo;
}
static Value dict_empty(Value *a, Node *at) { (void)a; (void)at; return dict_new(0); }
/* dict.put and dict.remove take over their arguments (see builtin_consumes) */
static Value dict_put(Value *a, Node *at) {
  Dict *d = D(A(0), at); int found; int64_t i = dfind(d, A(1), &found);
  if (rc_unique(d)) {
    if (found) { drop(A(1)); Value old = d->vals[i]; d->vals[i] = A(2); drop(old); return A(0); }
    dict_room(d);
    memmove(d->keys + i + 1, d->keys + i, sizeof(Value) * (d->n - i)); memmove(d->vals + i + 1, d->vals + i, sizeof(Value) * (d->n - i));
    d->keys[i] = A(1); d->vals[i] = A(2); d->n++;
    return A(0);
  }
  Value r = dict_new(d->n + !found);
  for (int64_t j = 0; j < i; j++) { r.d->keys[j] = vdup(d->keys[j]); r.d->vals[j] = vdup(d->vals[j]); }
  r.d->keys[i] = A(1); r.d->vals[i] = A(2);
  for (int64_t j = i + found; j < d->n; j++) { r.d->keys[j - found + 1] = vdup(d->keys[j]); r.d->vals[j - found + 1] = vdup(d->vals[j]); }
  drop(A(0));
  return r;
}
static Value dict_get(Value *a, Node *at) { Dict *d = D(A(0), at); int found; int64_t i = dfind(d, A(1), &found); return found ? v_some(vdup(d->vals[i])) : v_none(); }
static Value dict_has(Value *a, Node *at) { Dict *d = D(A(0), at); int found; dfind(d, A(1), &found); return v_bool(found); }
static Value dict_remove(Value *a, Node *at) {
  Dict *d = D(A(0), at); int found; int64_t i = dfind(d, A(1), &found);
  drop(A(1));
  if (!found) return A(0);
  if (rc_unique(d)) {
    drop(d->keys[i]); drop(d->vals[i]);
    memmove(d->keys + i, d->keys + i + 1, sizeof(Value) * (d->n - i - 1)); memmove(d->vals + i, d->vals + i + 1, sizeof(Value) * (d->n - i - 1));
    d->n--; d->keys[d->n] = v_unit(); d->vals[d->n] = v_unit();
    return A(0);
  }
  Value r = dict_new(d->n - 1);
  for (int64_t j = 0, k = 0; j < d->n; j++) if (j != i) { r.d->keys[k] = vdup(d->keys[j]); r.d->vals[k] = vdup(d->vals[j]); k++; }
  drop(A(0));
  return r;
}
static Value dup_list(Value *v, int64_t n) { Value *out; Value r = new_list(n, &out); for (int64_t i = 0; i < n; i++) out[i] = vdup(v[i]); return r; }
static Value dict_keys(Value *a, Node *at) { Dict *d = D(A(0), at); return dup_list(d->keys, d->n); }
static Value dict_values(Value *a, Node *at) { Dict *d = D(A(0), at); return dup_list(d->vals, d->n); }
static Value dict_size(Value *a, Node *at) { return v_int(D(A(0), at)->n); }

/* ---------- option ---------- */
static Value option_unwrap_or(Value *a, Node *at) {
  Value o = A(0);
  if (o.tag != V_OBJ || (o.o->ctor != ctor_some && o.o->ctor != ctor_none)) runtime_error(at, "option.unwrap_or takes an Option");
  return vdup(o.o->ctor == ctor_some ? o.o->f[0] : A(1));
}

/* ---------- console, fs, env, clock ---------- */
static Value console_write(Value *a, Node *at) { Text *t = T(A(0), at); fwrite(t->s, 1, t->len, stdout); return v_unit(); }
static Value console_write_line(Value *a, Node *at) { Text *t = T(A(0), at); flockfile(stdout); fwrite(t->s, 1, t->len, stdout); fputc('\n', stdout); funlockfile(stdout); return v_unit(); }
static Value console_error(Value *a, Node *at) { Text *t = T(A(0), at); fflush(stdout); fwrite(t->s, 1, t->len, stderr); return v_unit(); }
static Value console_error_line(Value *a, Node *at) { Text *t = T(A(0), at); fflush(stdout); flockfile(stderr); fwrite(t->s, 1, t->len, stderr); fputc('\n', stderr); funlockfile(stderr); return v_unit(); }
static Value console_read_line(Value *a, Node *at) {
  (void)a; (void)at;
  char *line = NULL; size_t cap = 0; ssize_t n = getline(&line, &cap, stdin);
  if (n < 0) { free(line); return v_none(); }
  if (n && line[n - 1] == '\n') n--;
  Value r = v_some(v_text(line, n)); free(line); return r;
}
static Value fs_read_text(Value *a, Node *at) {
  Text *p = T(A(0), at);
  FILE *f = fopen(p->s, "rb");
  if (!f) return v_err_text(strerror(errno));
  fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
  if (n < 0) { fclose(f); return v_err_text("not a regular file"); }
  Text *t = text_new(n); t->len = (int64_t)fread(t->s, 1, n, f); t->s[t->len] = 0;
  fclose(f);
  return v_ok(v_text_take(t));
}
static Value fs_write_text(Value *a, Node *at) {
  Text *p = T(A(0), at), *t = T(A(1), at);
  FILE *f = fopen(p->s, "wb");
  if (!f) return v_err_text(strerror(errno));
  fwrite(t->s, 1, t->len, f); fclose(f);
  return v_ok(v_unit());
}
static Value env_args(Value *a, Node *at) {
  (void)a; (void)at;
  Value *items; Value r = new_list(g_argc, &items);
  for (int i = 0; i < g_argc; i++) items[i] = v_cstr(g_argv[i]);
  return r;
}
static Value clock_monotonic_ms(Value *a, Node *at) { (void)a; (void)at; struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return v_int(ts.tv_sec * 1000 + ts.tv_nsec / 1000000); }
static Value clock_unix_ms(Value *a, Node *at) { (void)a; (void)at; struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); return v_int(ts.tv_sec * 1000 + ts.tv_nsec / 1000000); }

/* ---------- net (TCP on 127.0.0.1) ---------- */
Value mk_handle(int kind, int64_t fd) { Handle *h = rc_new(sizeof(Handle), K_HANDLE); h->kind = kind; h->fd = fd; Value v; v.tag = V_HANDLE; v.h = h; return v; }
#define handle mk_handle
static Handle *H(Value v, int kind, Node *at) { if (v.tag != V_HANDLE || (kind && v.h->kind != kind)) runtime_error(at, kind == 1 ? "expected a Listener" : "expected a Conn"); return v.h; }
static Value net_listen(Value *a, Node *at) {
  int64_t port = I(A(0), at);
  if (port < 0 || port > 65535) return v_err_text("port out of range");
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return v_err_text(strerror(errno));
  int one = 1; setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  struct sockaddr_in sa; memset(&sa, 0, sizeof sa);
  sa.sin_family = AF_INET; sa.sin_port = htons((uint16_t)port); sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (bind(fd, (struct sockaddr *)&sa, sizeof sa) < 0 || listen(fd, 128) < 0) { Value e = v_err_text(strerror(errno)); close(fd); return e; }
  return v_ok(handle(1, fd));
}
static Value net_accept(Value *a, Node *at) {
  Handle *h = H(A(0), 1, at);
  int fd = accept((int)h->fd, NULL, NULL);
  if (fd < 0) return v_err_text(strerror(errno));
  return v_ok(handle(2, fd));
}
static Value net_read(Value *a, Node *at) {
  Handle *h = H(A(0), 2, at); int64_t max = I(A(1), at);
  if (max <= 0) runtime_error(at, "net.read needs a size > 0");
  char *buf = malloc(max);
  ssize_t n = recv((int)h->fd, buf, max, 0);
  if (n < 0) { free(buf); return v_err_text(strerror(errno)); }
  Value r = v_ok(v_text(buf, n)); free(buf); return r;
}
static Value net_write(Value *a, Node *at) {
  Handle *h = H(A(0), 2, at); Text *t = T(A(1), at);
  int64_t off = 0;
  while (off < t->len) {
    ssize_t n = send((int)h->fd, t->s + off, t->len - off, MSG_NOSIGNAL);
    if (n < 0) return v_err_text(strerror(errno));
    off += n;
  }
  return v_ok(v_unit());
}
static Value net_close(Value *a, Node *at) { Handle *h = H(A(0), 0, at); if (h->fd >= 0) close((int)h->fd); h->fd = -1; return v_unit(); }

/* ---------- evaluator threads (rule S6) ---------- */
/* Every thread that evaluates Intent gets the same stack: EVAL_STACK of address space, reserved
   without committing memory, so the depth limit is reached before the stack runs out. */
int eval_thread_start(pthread_t *th, void *(*fn)(void *), void *arg, void **stack) {
  void *p = mmap(NULL, EVAL_STACK, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_STACK, -1, 0);
  if (p == MAP_FAILED) return -1;
  mprotect(p, 1 << 16, PROT_NONE);          /* guard at the low end */
  pthread_attr_t attr; pthread_attr_init(&attr); pthread_attr_setstack(&attr, p, EVAL_STACK);
  int r = pthread_create(th, &attr, fn, arg);
  pthread_attr_destroy(&attr);
  if (r) { munmap(p, EVAL_STACK); return -1; }
  *stack = p;
  return 0;
}
void eval_thread_join(pthread_t th, void *stack) { pthread_join(th, NULL); munmap(stack, EVAL_STACK); }

/* ---------- task: in fx.c, since tasks take turns (rule S10) ---------- */
static Value task_spawn(Value *a, Node *at) { return fx_task_spawn(a, at); }
static Value task_join(Value *a, Node *at) { return fx_task_join(a, at); }

/* ---------- table ---------- */
/* ---------- inputs for laws: functions the property runner passes as fn parameters ---------- */
static int64_t as_num(Value v) {
  if (v.tag == V_INT || v.tag == V_BOOL) return v.i;
  if (v.tag == V_TEXT) return v.t->len;
  if (v.tag == V_LIST || v.tag == V_RANGE) return list_len(v);
  return 0;
}
static Value law_half(Value *a, Node *at) { int64_t x = as_num(A(0)); return v_int(x >= 0 ? x / 2 : -((-x) / 2) - ((-x) % 2)); }
static Value law_negate(Value *a, Node *at) { int64_t x = as_num(A(0)); return v_int(x == INT64_MIN ? 0 : -x); }
static Value law_succ(Value *a, Node *at) { int64_t x = as_num(A(0)); return v_int(x == INT64_MAX ? 0 : x + 1); }
static Value law_seven(Value *a, Node *at) { return v_int(7); }
static Value law_positive(Value *a, Node *at) { return v_bool(as_num(A(0)) > 0); }
static Value law_even(Value *a, Node *at) { return v_bool(as_num(A(0)) % 2 == 0); }
static Value law_zero(Value *a, Node *at) { return v_bool(as_num(A(0)) == 0); }
static Value law_show(Value *a, Node *at) { char *s = val_str(A(0)); Value r = v_cstr(s); free(s); return r; }
/* for a fn parameter whose result is an Option, like option.and_then's */
static Value law_some_succ(Value *a, Node *at) { int64_t x = as_num(A(0)); return v_some(v_int(x == INT64_MAX ? 0 : x + 1)); }
static Value law_some_if_even(Value *a, Node *at) { int64_t x = as_num(A(0)); return x % 2 == 0 ? v_some(v_int(x)) : v_none(); }
static Value law_nothing(Value *a, Node *at) { return v_none(); }

#define B(m, n, ar, ef, ret, ho) { #m, #n, ar, ef, m##_##n, ret, ho }
Builtin builtins[] = {
  B(int, to_text, 1, 0, "Text", 0), B(int, parse, 1, 0, "Option", 0), B(int, parse_natural, 1, 0, "Option", 0), B(int, floor_div, 2, 0, "Int", 0),
  B(int, trunc_div, 2, 0, "Int", 0), B(int, floor_mod, 2, 0, "Int", 0), B(int, trunc_rem, 2, 0, "Int", 0),
  B(int, max, 2, 0, "Int", 0), B(int, min, 2, 0, "Int", 0), B(int, abs, 1, 0, "Int", 0),
  B(bool, to_text, 1, 0, "Text", 0),
  B(text, byte_length, 1, 0, "Int", 0), B(text, byte_at, 2, 0, "Option", 0), B(text, char_count, 1, 0, "Int", 0), B(text, split, 2, 0, "List", 0),
  B(text, split_once, 2, 0, "Option", 0), B(text, join, 2, 0, "Text", 0), B(text, words, 1, 0, "List", 0),
  B(text, count, 2, 0, "Int", 0), B(text, contains, 2, 0, "Bool", 0), B(text, starts_with, 2, 0, "Bool", 0),
  B(text, ends_with, 2, 0, "Bool", 0), B(text, strip_prefix, 2, 0, "Option", 0), B(text, find, 2, 0, "Option", 0), B(text, find_from, 3, 0, "Option", 0),
  B(text, slice, 3, 0, "Option", 0), B(text, trim, 1, 0, "Text", 0), B(text, ascii_lower, 1, 0, "Text", 0),
  B(text, ascii_upper, 1, 0, "Text", 0), B(text, replace, 3, 0, "Text", 0), B(text, repeat, 2, 0, "Text", 0),
  B(text, pad_left, 3, 0, "Text", 0), B(text, bytes, 1, 0, "List", 0), B(text, chars, 1, 0, "List", 0),
  B(text, compare, 2, 0, "Order", 0),
  B(list, length, 1, 0, "Int", 0), B(list, get, 2, 0, "Option", 0), B(list, first, 1, 0, "Option", 0),
  B(list, last, 1, 0, "Option", 0), B(list, map, 2, 0, "List", 1), B(list, par_map, 2, 0, "List", 1),
  B(list, filter, 2, 0, "List", 1), B(list, sum, 1, 0, "Int", 0), B(list, count, 2, 0, "Int", 1),
  B(list, any, 2, 0, "Bool", 1), B(list, all, 2, 0, "Bool", 1), B(list, reverse, 1, 0, "List", 0),
  B(list, sort, 1, 0, "List", 0), B(list, take, 2, 0, "List", 0), B(list, drop, 2, 0, "List", 0),
  B(list, contains, 2, 0, "Bool", 0), B(list, find, 2, 0, "Option", 1),
  { "list", "concat", 1, 0, list_concat_all, "List", 0 },
  B(dict, empty, 0, 0, "Dict", 0), B(dict, put, 3, 0, "Dict", 0), B(dict, get, 2, 0, "Option", 0),
  B(dict, remove, 2, 0, "Dict", 0), B(dict, has, 2, 0, "Bool", 0), B(dict, keys, 1, 0, "List", 0),
  B(dict, values, 1, 0, "List", 0), B(dict, size, 1, 0, "Int", 0),
  B(option, unwrap_or, 2, 0, NULL, 0),
  B(console, write, 1, EF_CONSOLE, "Unit", 0), B(console, write_line, 1, EF_CONSOLE, "Unit", 0),
  B(console, read_line, 0, EF_CONSOLE, "Option", 0),
  B(console, error, 1, EF_CONSOLE, "Unit", 0), B(console, error_line, 1, EF_CONSOLE, "Unit", 0),
  B(fs, read_text, 1, EF_FS, "Result", 0), B(fs, write_text, 2, EF_FS, "Result", 0),
  B(env, args, 0, EF_ENV, "List", 0),
  B(clock, monotonic_ms, 0, EF_CLOCK, "Int", 0), B(clock, unix_ms, 0, EF_CLOCK, "Int", 0),
  B(net, listen, 1, EF_NET, "Result", 0), B(net, accept, 1, EF_NET, "Result", 0), B(net, read, 2, EF_NET, "Result", 0),
  B(net, write, 2, EF_NET, "Result", 0), B(net, close, 1, EF_NET, "Unit", 0),
  B(task, spawn, 1, EF_TASK, "Task", 1), B(task, join, 1, EF_TASK, NULL, 0),
  B(law, half, 1, 0, "Int", 0), B(law, negate, 1, 0, "Int", 0), B(law, succ, 1, 0, "Int", 0), B(law, seven, 1, 0, "Int", 0),
  B(law, positive, 1, 0, "Bool", 0), B(law, even, 1, 0, "Bool", 0), B(law, zero, 1, 0, "Bool", 0), B(law, show, 1, 0, "Text", 0),
  B(law, some_succ, 1, 0, "Option", 0), B(law, some_if_even, 1, 0, "Option", 0), B(law, nothing, 1, 0, "Option", 0),
};
int nbuiltins = sizeof builtins / sizeof builtins[0];

static const char *modules[] = {"int", "bool", "text", "list", "dict", "option", "console", "fs", "env", "clock", "net", "task", "ffi", NULL};
/* A name is a module here if the current file uses it, or if it names a standard module
   (so that a missing 'use' line gets its own error with the fix). */
int is_module_name(const char *s) {
  Module *m = cur_module ? find_module(cur_module) : (prog.nmods ? prog.mods[0] : NULL);
  if (m) for (int i = 0; i < m->nuses; i++) if (!strcmp(m->alias[i], s)) return 1;
  for (int i = 0; modules[i]; i++) if (!strcmp(s, modules[i])) return 1;
  return 0;
}
/* The opaque types whose values the C primitives make. A module's file declares the type;
   this says which runtime value it is, so contracts and tests can tell them apart. */
int opaque_rt(const char *module, const char *name) {
  static const char *known[][2] = {{"dict", "Dict"}, {"net", "Listener"}, {"net", "Conn"}, {"task", "Task"}};
  for (int i = 0; i < 4; i++) if (module && !strcmp(module, known[i][0]) && !strcmp(name, known[i][1])) return i + 1;
  return 0;
}
int is_std_module(const char *s) { for (int i = 0; modules[i]; i++) if (!strcmp(s, modules[i])) return 1; return 0; }
/* the primitive bound by an extern symbol "intent_<module>_<name>", or -1 */
int find_primitive(const char *symbol) {
  char buf[128];
  for (int i = 0; i < nbuiltins; i++) {
    snprintf(buf, sizeof buf, "intent_%s_%s", builtins[i].module, builtins[i].name);
    if (!strcmp(buf, symbol)) return i;
  }
  return -1;
}
/* ---------- calling a builtin (rule S17) ---------- */
/* Lists made from ranges for one builtin call; each call drops the ones made during it. */
static __thread Value *temps; static __thread int ntemps, captemps;
void temps_push(Value v) {
  if (ntemps == captemps) { captemps = captemps * 2 + 16; temps = realloc(temps, sizeof(Value) * captemps); if (!temps) die("out of memory"); }
  temps[ntemps++] = v;
}
int temps_mark(void) { return ntemps; }
void temps_release(int mark) { while (ntemps > mark) drop(temps[--ntemps]); }
int builtin_consumes(int bi) { return builtins[bi].f == dict_put || builtins[bi].f == dict_remove; }
static inline Value raw_call(int bi, Value *args, Node *at) { return builtins[bi].effect ? fx_builtin(bi, args, at) : builtins[bi].f(args, at); }
Value builtin_borrowed(int bi, Value *args, Node *at) {
  int mark = temps_mark();
  Value r;
  if (builtin_consumes(bi)) {
    Value own[8]; int n = builtins[bi].arity;
    for (int i = 0; i < n; i++) own[i] = vdup(args[i]);
    r = raw_call(bi, own, at);
  } else r = raw_call(bi, args, at);
  temps_release(mark);
  return r;
}
Value builtin_owned(int bi, Value *args, Node *at) {
  if (builtin_consumes(bi)) return raw_call(bi, args, at);
  int mark = temps_mark();
  Value r = raw_call(bi, args, at);
  temps_release(mark);
  drop_n(args, builtins[bi].arity);
  return r;
}
int find_builtin(const char *m, const char *n) {
  for (int i = 0; i < nbuiltins; i++) if (!strcmp(builtins[i].module, m) && !strcmp(builtins[i].name, n)) return i;
  return -1;
}

static const char *prelude =
  "type Option[T] = Some(value: T) | None\n"
  "type Result[T, E] = Ok(value: T) | Err(error: E)\n";

void builtins_init(void) {
  parse_file(prelude, "<prelude>", 1);
  ctor_some = find_ctor(in("Some")); ctor_none = find_ctor(in("None"));
  ctor_ok = find_ctor(in("Ok")); ctor_err = find_ctor(in("Err"));
}
/* text.Order and text.Split are declared in lib/text; their primitives find them once text is loaded */
static void text_ctors(void) {
  if (ctor_split) return;
  const char *t = in("text");
  if (prog.module == t && !find_module(t)) t = NULL;   /* testing lib/text itself as the root file */
  ctor_less = find_ctor_in(t, in("Less")); ctor_equal = find_ctor_in(t, in("Equal")); ctor_greater = find_ctor_in(t, in("Greater"));
  TypeDecl *s = find_type_in(t, in("Split"));
  if (!ctor_less || !ctor_equal || !ctor_greater || !s || s->module != t || !s->is_record) die("lib/text must declare 'type Order = Less | Equal | Greater' and 'type Split = { before: Text, after: Text }'");
  ctor_split = s->ctors[0];
}
