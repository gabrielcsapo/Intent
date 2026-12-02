/* Rule S17: memory. Every value the evaluator makes is counted: it is freed when its last
   reference goes, and a value with one reference can be changed in place, since nothing else can
   see the change. A thread's values are counted without atomics; a value is marked shared before
   it reaches another thread, and from then on it is counted atomically and never changed in
   place. Constants and literals are kept for the whole run.

   heap_live is the bytes of values this thread holds. It is the same in every build, because it
   counts what was asked for, not what malloc rounds it to. */
#include "ref.h"
#include <stdlib.h>
#include <string.h>
#include <pthread.h>

__thread int64_t heap_live, heap_peak;
__thread int64_t heap_cap = MAX_HEAP, heap_others;   /* rule S17: set at each of this task's events (fx.c) */
__thread const char *heap_peak_fn;

/* Small blocks (up to 256 bytes with the header) are cut from 64 KB chunks and reused through
   one free list per size, per thread; a thread that ends hands its free lists to the others.
   Chunks are kept for the run, so the memory a program's small values use at most stays
   reserved for reuse. Bigger blocks come from malloc and go back to it. */
#define NCLASS 17                      /* totals up to 16 * 16 = 256 bytes */
#define CHUNK (64 << 10)
static __thread void *free_list[NCLASS];
static __thread char *bump, *bump_end;
static void *pool[NCLASS];             /* blocks left by threads that ended */
static pthread_mutex_t pool_mu = PTHREAD_MUTEX_INITIALIZER;

#if defined(__SANITIZE_ADDRESS__)
#define PLAIN_MALLOC 1   /* under ASan every block comes from malloc, so a use after free is caught */
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define PLAIN_MALLOC 1
#endif
#endif
#ifdef PLAIN_MALLOC
static inline int size_class(size_t total) { (void)total; return 0; }
#else
static inline int size_class(size_t total) { size_t c = (total + 15) / 16; return c < NCLASS ? (int)c : 0; }
#endif

static void *block_new(size_t total) {
  int c = size_class(total);
  void *p;
  if (!c) { p = calloc(1, total); if (!p) die("out of memory"); return p; }
  if (!free_list[c] && __atomic_load_n(&pool[c], __ATOMIC_RELAXED)) {
    pthread_mutex_lock(&pool_mu); free_list[c] = pool[c]; pool[c] = NULL; pthread_mutex_unlock(&pool_mu);
  }
  size_t sz = (size_t)c * 16;
  if (free_list[c]) { p = free_list[c]; free_list[c] = *(void **)p; }
  else {
    if (bump + sz > bump_end) { bump = malloc(CHUNK); if (!bump) die("out of memory"); bump_end = bump + CHUNK; }
    p = bump; bump += sz;
  }
  memset(p, 0, sz);
  return p;
}
static void block_free(void *p, size_t total) {
  int c = size_class(total);
  if (!c) { free(p); return; }
  *(void **)p = free_list[c]; free_list[c] = p;
}
void mem_thread_exit(void) {
  pthread_mutex_lock(&pool_mu);
  for (int c = 1; c < NCLASS; c++) {
    if (!free_list[c]) continue;
    void *t = free_list[c]; while (*(void **)t) t = *(void **)t;
    *(void **)t = pool[c]; pool[c] = free_list[c]; free_list[c] = NULL;
  }
  pthread_mutex_unlock(&pool_mu);
  bump = bump_end = NULL;   /* the rest of its chunk is left unused */
}

static inline void count(int64_t bytes) {
  if (bytes > 0 && heap_live + bytes > heap_peak) { heap_peak = heap_live + bytes; heap_peak_fn = cur_fn_name(); }
  if (bytes > 0 && heap_live + bytes > heap_cap) heap_over(bytes);
  heap_live += bytes;
}

void *rc_new(size_t payload, int kind) {
  size_t total = sizeof(Hdr) + payload;
  count((int64_t)total);
  Hdr *h = block_new(total);
  h->rc = 1; h->kind = (uint8_t)kind; h->bytes = (int64_t)total;
  return h + 1;
}
void *rc_keep(size_t payload, int kind) {
  Hdr *h = calloc(1, sizeof(Hdr) + payload);
  if (!h) die("out of memory");
  h->rc = 0; h->kind = (uint8_t)kind; h->bytes = 0;
  return h + 1;
}
void *raw_new(size_t bytes) {
  count((int64_t)bytes);
  void *p = calloc(1, bytes ? bytes : 1);
  if (!p) die("out of memory");
  return p;
}
void raw_free(void *p, size_t bytes) { heap_live -= (int64_t)bytes; free(p); }
void *raw_grow(void *p, size_t old, size_t now) {
  count((int64_t)now - (int64_t)old);
  void *q = realloc(p, now ? now : 1);
  if (!q) die("out of memory");
  if (now > old) memset((char *)q + old, 0, now - old);
  return q;
}

Text *text_new(int64_t len) {
  Text *t = rc_new(sizeof(Text) + (size_t)len + 1, K_TEXT);
  t->len = len; t->cap = len;
  return t;
}
Value v_text_take(Text *t) { Value v; v.tag = V_TEXT; v.t = t; return v; }

Frame *frame_new(Fn *f, int nslots, Frame *parent) {
  Frame *fr = rc_new(sizeof(Frame) + sizeof(Value) * (size_t)nslots, K_FRAME);
  fr->heap = 1; fr->n = nslots; fr->fn = f; fr->parent = parent;
  frame_inc(parent);
  return fr;
}

/* ---------- freeing: a work list, so a long chain doesn't use the C stack ---------- */
static __thread void **work; static __thread int64_t nwork, capwork; static __thread int freeing;

static void free_one(void *p) {
  Hdr *h = hdr(p);
  switch (h->kind) {
  case K_TEXT: case K_RANGE: case K_HANDLE: break;
  case K_LIST: { List *l = p; rc_dec(l->buf); break; }
  case K_BUF: {
    ListBuf *b = p;
    drop_n(b->items + b->start, b->used - b->start);
    if (!h->shared || h->counted) heap_live -= (int64_t)(sizeof(Value) * b->cap);
    free(b->items);
    break;
  }
  case K_OBJ: { Obj *o = p; drop_n(o->f, o->n); break; }
  case K_CLOSURE: { Closure *c = p; frame_dec(c->env); break; }
  case K_DICT: {
    Dict *d = p;
    drop_n(d->keys, d->n); drop_n(d->vals, d->n);
    if (!h->shared || h->counted) heap_live -= (int64_t)(2 * sizeof(Value) * d->cap);
    free(d->keys); free(d->vals);
    break;
  }
  case K_FRAME: { Frame *f = p; drop_n(f->slots, f->n); frame_dec(f->parent); break; }
  }
  if (!h->shared || h->counted) heap_live -= h->bytes;
  block_free(h, (size_t)h->bytes ? (size_t)h->bytes : 0);
}

void rc_release(void *p) {
  Hdr *h = hdr(p);
  int32_t rc = __atomic_load_n(&h->rc, __ATOMIC_RELAXED);
  if (rc == 1) h->rc = 0;
  else if (rc < 0) { if (__atomic_fetch_add(&h->rc, 1, __ATOMIC_ACQ_REL) != -1) return; }
  else if (rc > 1) { h->rc = rc - 1; return; }
  else return;
  if (nwork == capwork) { capwork = capwork * 2 + 256; work = realloc(work, sizeof(void *) * capwork); if (!work) die("out of memory"); }
  work[nwork++] = p;
  if (freeing) return;
  freeing = 1;
  while (nwork) free_one(work[--nwork]);
  freeing = 0;
}

/* ---------- sharing and keeping: walk what a value reaches ---------- */
static void walk(void *p, int mode);   /* 0 share, 1 keep, 2 lend */
static void walk(void *p, int mode) {
  /* a work list here too: a long list of records would otherwise recurse once per item */
  void **st = NULL; int64_t n = 0, cap = 0;
#define PUSH(q) do { if (n == cap) { cap = cap * 2 + 64; st = realloc(st, sizeof(void *) * cap); if (!st) die("out of memory"); } st[n++] = (q); } while (0)
  PUSH(p);
  while (n) {
    void *q = st[--n];
    Hdr *h = hdr(q);
    /* kept, or already shared: nothing to do, except that a value lent to list.par_map's
       workers is still this thread's, so sharing or keeping it uncounts it as for any other */
    if (h->rc == 0) continue;
    if (h->rc < 0 && (mode == 2 || !h->counted)) continue;
    int64_t extra = 0;
    switch (h->kind) {
    case K_LIST: PUSH(((List *)q)->buf); break;
    case K_BUF: { ListBuf *b = q; extra = (int64_t)(sizeof(Value) * b->cap); for (int64_t i = b->start; i < b->used; i++) if (val_heap(b->items[i])) PUSH(b->items[i].p); break; }
    case K_OBJ: { Obj *o = q; for (int i = 0; i < o->n; i++) if (val_heap(o->f[i])) PUSH(o->f[i].p); break; }
    case K_CLOSURE: { Closure *c = q; if (c->env && c->env->heap) PUSH(c->env); break; }
    case K_DICT: { Dict *d = q; extra = (int64_t)(2 * sizeof(Value) * d->cap);
      for (int64_t i = 0; i < d->n; i++) { if (val_heap(d->keys[i])) PUSH(d->keys[i].p); if (val_heap(d->vals[i])) PUSH(d->vals[i].p); } break; }
    case K_FRAME: { Frame *f = q; for (int i = 0; i < f->n; i++) if (val_heap(f->slots[i])) PUSH(f->slots[i].p); if (f->parent && f->parent->heap) PUSH(f->parent); break; }
    default: break;
    }
    /* a shared or kept value no longer counts as this thread's: which thread frees it is timing.
       A lent one still does: the workers are joined before this thread goes on, so this thread
       still frees it, at the same step as if it had never been lent. */
    if (mode == 2) { h->counted = 1; h->shared = 1; h->rc = -h->rc; }
    else {
      heap_live -= h->bytes + extra;
      if (h->rc < 0) { h->counted = 0; if (mode == 1) h->rc = 0; }
      else { h->shared = 1; h->rc = mode == 1 ? 0 : -h->rc; }
    }
  }
  free(st);
#undef PUSH
}
void val_share(Value v) { if (val_heap(v)) walk(v.p, 0); }
void val_keep(Value v) { if (val_heap(v)) walk(v.p, 1); }
void frame_share(Frame *f) { if (f && f->heap) walk(f, 0); }
void val_lend(Value v) { if (val_heap(v)) walk(v.p, 2); }
