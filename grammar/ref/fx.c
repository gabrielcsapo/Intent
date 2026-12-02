/* Effects, in turns, recorded and replayed (semantics rules S10 and S11).

   Every effect a program has goes through fx_builtin, fx_ffi or the task functions here,
   and each one is an event. Events happen one at a time, in an order fixed by the program:

   - Tasks have ids: main is 0, and each task.spawn takes the next one.
   - The task whose turn it is does its next event, and the turn passes to the next task
     that can go, in id order, wrapping round. A task can't go while it waits in task.join,
     waits for the world (console.read_line, net.accept, net.read) or has finished.
   - Pure work runs at once on every thread; only effects wait for their turn.

   So the order of a run's events depends only on the program and on what its inputs were,
   and when an input that waits for the world arrived. --record writes each event and its
   result to a file; --replay runs the program again with every input taken from that file,
   touching nothing outside (no file is written and no socket opened; console output is
   written again, since it is the run's output), and stops at the first event that differs. */
#include "ref.h"
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <sched.h>

enum { TS_RUN, TS_WORLD, TS_JOIN, TS_DONE };
typedef struct TaskRec {
  int id, state, join_on;
  Value thunk, result; unsigned eff;
  int failed, reported, joined, thread_claimed, line; char msg[900];
  int64_t held, others0;   /* rule S17: its count at its last event; what the others held when it started */
  pthread_t th; void *stack;
  pthread_cond_t cv; int sleeping;
} TaskRec;

enum { CLS_OTHER, CLS_LOCAL, CLS_INPUT, CLS_WAIT, CLS_TASK };

int fx_mode;                                /* FX_PLAIN, FX_RECORD or FX_REPLAY */
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static TaskRec **tasks; static int ntasks, task_cap;
static int turn;                            /* the task whose turn it is, or -1 when none can go */
static long long seq;                       /* events so far */
static int64_t held_total;                  /* rule S17: every task's count at its last event */
static int64_t next_rid;                    /* names for Listener and Conn values, in the order they were made */
static FILE *logf; static const char *log_path;
static int *cls;                            /* class of each builtin */
static int spin_limit;                      /* 0 on one core, where spinning only delays the holder */
static __thread int my_task;                /* 0 on main's thread */
static __thread int holding;                /* this thread has the turn (or, in a replay, the current event) */

typedef struct { int task; char *op, *args, *result; } Ev;
static Ev *evs; static int nev, pos;
static int changed;                         /* replaying a changed program: 1 its logic, 2 only a contract (S15) */

/* ---------- text buffers and the value encoding ---------- */
typedef struct { char *s; size_t n, cap; } Buf;
static void put(Buf *b, const char *s, size_t n) {
  if (b->n + n + 1 > b->cap) { b->cap = (b->n + n + 1) * 2 + 64; b->s = realloc(b->s, b->cap); }
  memcpy(b->s + b->n, s, n); b->n += n; b->s[b->n] = 0;
}
static void puts_(Buf *b, const char *s) { put(b, s, strlen(s)); }
static void putf(Buf *b, const char *fmt, ...) {
  char tmp[64]; va_list ap; va_start(ap, fmt); int n = vsnprintf(tmp, sizeof tmp, fmt, ap); va_end(ap); put(b, tmp, n);
}
static void enc_text(Buf *b, const char *s, int64_t n) {
  put(b, "\"", 1);
  for (int64_t i = 0; i < n; i++) {
    unsigned char c = s[i];
    if (c == '"') puts_(b, "\\\""); else if (c == '\\') puts_(b, "\\\\");
    else if (c == '\n') puts_(b, "\\n"); else if (c == '\t') puts_(b, "\\t"); else if (c == '\r') puts_(b, "\\r");
    else if (c < 0x20 || c == 0x7f) putf(b, "\\x%02x", c);
    else put(b, (char *)&c, 1);
  }
  put(b, "\"", 1);
}
static const char kind_ch[] = "?LCT";
static void enc(Buf *b, Value v) {
  switch (v.tag) {
  case V_UNIT: puts_(b, "()"); break;
  case V_BOOL: puts_(b, v.i ? "true" : "false"); break;
  case V_INT: putf(b, "%lld", (long long)v.i); break;
  case V_TEXT: enc_text(b, v.t->s, v.t->len); break;
  case V_LIST: case V_RANGE: {
    int64_t n = list_len(v); put(b, "[", 1);
    for (int64_t i = 0; i < n; i++) { if (i) put(b, " ", 1); enc(b, list_at(v, i)); }
    put(b, "]", 1); break;
  }
  case V_OBJ:
    puts_(b, v.o->ctor->name);
    if (v.o->n) { put(b, "(", 1); for (int i = 0; i < v.o->n; i++) { if (i) put(b, " ", 1); enc(b, v.o->f[i]); } put(b, ")", 1); }
    break;
  case V_HANDLE: putf(b, "#%c%lld", kind_ch[v.h->kind & 3], (long long)v.h->rid); break;
  default: puts_(b, "?"); break;
  }
}
static void enc_args(Buf *b, Value *a, int n) { for (int i = 0; i < n; i++) { if (i) put(b, " ", 1); enc(b, a[i]); } }

static void skipsp(const char **p) { while (**p == ' ') (*p)++; }
static int dec_fail;
static Value dec(const char **p) {
  skipsp(p);
  const char *s = *p;
  if (*s == '"') {
    Buf b = {0}; s++;
    while (*s && *s != '"') {
      if (*s == '\\') {
        s++;
        if (*s == 'n') put(&b, "\n", 1); else if (*s == 't') put(&b, "\t", 1); else if (*s == 'r') put(&b, "\r", 1);
        else if (*s == 'x' && s[1] && s[2]) { char h[3] = {s[1], s[2], 0}; char c = (char)strtol(h, NULL, 16); put(&b, &c, 1); s += 2; }
        else if (*s) put(&b, s, 1);
        if (*s) s++;
      } else put(&b, s++, 1);
    }
    if (*s != '"') dec_fail = 1; else s++;
    *p = s; Value v = v_text(b.s ? b.s : "", b.n); free(b.s); return v;
  }
  if (*s == '[') {
    s++; *p = s; Value *items = NULL; int64_t n = 0, cap = 0;
    for (;;) {
      skipsp(p); if (**p == ']') { (*p)++; break; }
      if (!**p) { dec_fail = 1; break; }
      if (n == cap) { cap = cap * 2 + 8; items = realloc(items, sizeof(Value) * cap); }
      items[n++] = dec(p);
    }
    Value r = v_list(items, n); free(items);
    return r;
  }
  if (s[0] == '(' && s[1] == ')') { *p = s + 2; return v_unit(); }
  if (*s == '#') {
    int kind = s[1] == 'L' ? 1 : s[1] == 'C' ? 2 : s[1] == 'T' ? 3 : 0;
    char *end; long long rid = strtoll(s + 2, &end, 10);
    if (!kind || end == s + 2) dec_fail = 1;
    *p = end; Value h = mk_handle(kind ? kind : 2, -1); h.h->rid = rid; return h;
  }
  if (*s == '-' || (*s >= '0' && *s <= '9')) { char *end; long long x = strtoll(s, &end, 10); if (end == s) dec_fail = 1; *p = end; return v_int(x); }
  const char *e = s; while ((*e >= 'a' && *e <= 'z') || (*e >= 'A' && *e <= 'Z') || (*e >= '0' && *e <= '9') || *e == '_') e++;
  if (e == s) { dec_fail = 1; *p = s + (*s ? 1 : 0); return v_unit(); }
  const char *name = intern(s, e - s); *p = e;
  if (name == in("true")) return v_bool(1);
  if (name == in("false")) return v_bool(0);
  Ctor *c = find_ctor(name);
  if (!c) { dec_fail = 1; return v_unit(); }
  Value f[8]; int n = 0;
  if (**p == '(') {
    (*p)++;
    for (;;) { skipsp(p); if (**p == ')') { (*p)++; break; } if (!**p || n == 8) { dec_fail = 1; break; } f[n++] = dec(p); }
  }
  return v_obj(c, f, n);
}

/* ---------- the log ---------- */
static const char *who(int id) { static __thread char b[32]; if (id == 0) return "main"; snprintf(b, sizeof b, "task %d", id); return b; }
static void log_event(int me, const char *op, const char *args, const char *res) {
  if (fx_mode != FX_RECORD) return;
  if (args && *args) fprintf(logf, "%lld t%d %s %s = %s\n", seq + 1, me, op, args, res);
  else fprintf(logf, "%lld t%d %s = %s\n", seq + 1, me, op, res);
}
__attribute__((noreturn, format(printf, 1, 2))) static void diverge(const char *fmt, ...) {
  char msg[2000]; va_list ap; va_start(ap, fmt); vsnprintf(msg, sizeof msg, fmt, ap); va_end(ap);
  fflush(stdout);
  fprintf(stderr, "intent: the replay of %s differs at event %d of %d: %s%s\n", log_path, pos + 1, nev, msg,
          changed == 1 ? " (the program has changed since it was recorded)" :
          changed == 2 ? " (a contract has changed since it was recorded; the logic hasn't)" : "");
  exit(3);
}
static void ev_text(Buf *b, int task, const char *op, const char *args) {
  putf(b, "%s ", who(task)); puts_(b, op);
  if (args && *args) { put(b, " ", 1); size_t n = strlen(args); if (n > 200) { put(b, args, 200); puts_(b, "..."); } else put(b, args, n); }
}

/* ---------- tasks and turns ---------- */
static TaskRec *new_task(void) {   /* mu held */
  if (ntasks == task_cap) { task_cap = task_cap * 2 + 8; tasks = realloc(tasks, sizeof(TaskRec *) * task_cap); }
  TaskRec *t = calloc(1, sizeof(TaskRec));
  t->id = ntasks; pthread_cond_init(&t->cv, NULL);
  tasks[ntasks++] = t;
  return t;
}
static int next_after(int me) {
  for (int k = 1; k <= ntasks; k++) { int i = (me + k) % ntasks; if (tasks[i]->state == TS_RUN) return i; }
  return -1;
}
/* Waiting for the turn spins a little before it sleeps, since a turn often comes back
   within microseconds and waking a sleeping thread costs more than that. */
static void take_turn(int me) {    /* mu held */
  if (holding) return;
  for (int spun = 0;; spun = 1) {
    if (turn == -1 && tasks[me]->state == TS_RUN) __atomic_store_n(&turn, me, __ATOMIC_RELAXED);
    if (turn == me) break;
    if (!spun) {
      pthread_mutex_unlock(&mu);
      for (int i = 0; i < spin_limit && __atomic_load_n(&turn, __ATOMIC_RELAXED) != me; i++) {
#if defined(__x86_64__) || defined(__i386__)
        __builtin_ia32_pause();
#endif
      }
      pthread_mutex_lock(&mu);
      continue;
    }
    tasks[me]->sleeping = 1;
    pthread_cond_wait(&tasks[me]->cv, &mu);
    tasks[me]->sleeping = 0;
  }
  holding = 1;
}
static void pass_turn(int me) {    /* mu held */
  holding = 0;
  int t = next_after(me);
  __atomic_store_n(&turn, t, __ATOMIC_RELAXED);
  if (t >= 0 && t != me && tasks[t]->sleeping) pthread_cond_signal(&tasks[t]->cv);
}
/* Rule S17: one cap for the whole program. At the start of each of its events a task's count
   is published, and the program's total is every task's count at its own last event. Events
   come in turn order (S10), so the total at each event is the same on every run, though pure
   work goes on in between on every thread. If this task's count and the others' come to more
   than the cap, it fails at this turn, before the event; between its events it may hold the
   cap less what the others held, so it fails at the same allocation every time. */
static int mem_gate(int me) {   /* mu held, me has the turn */
  TaskRec *t = tasks[me];
  held_total += heap_live - t->held; t->held = heap_live;
  heap_others = held_total - heap_live;
  heap_cap = MAX_HEAP - heap_others;
  return heap_live > heap_cap;
}
static void mem_fail(void) {   /* mu held: fails at this turn, which it keeps */
  pthread_mutex_unlock(&mu);
  heap_over_at(cur_fn_name(), heap_live);
}

/* In a replay the log says whose event is next. With gate, a task whose count is over the cap
   at its turn gets NULL: the recording then has its failure here. */
static Ev *replay_wait_g(int me, const char *op, const char *args, int gate) {   /* mu held */
  if (holding) return &evs[pos];
  for (;;) {
    if (pos >= nev) { Buf b = {0}; ev_text(&b, me, op, args); diverge("the recording has ended, but %s", b.s); }
    Ev *e = &evs[pos];
    if (e->task == me) {
      if (gate && mem_gate(me)) {
        if (strcmp(e->op, "fail") && strcmp(e->op, "task.finish")) {
          Buf r = {0}; ev_text(&r, e->task, e->op, e->args);
          diverge("the recording has %s, but the program runs out of memory there (rule S17)", r.s);
        }
        holding = 1; return NULL;
      }
      if (strcmp(e->op, op) || (args && strcmp(e->args, args))) {
        Buf r = {0}, g = {0}; ev_text(&r, e->task, e->op, e->args); ev_text(&g, me, op, args);
        diverge("the recording has %s, but the program has %s", r.s, g.s);
      }
      holding = 1; return e;
    }
    if (e->task >= ntasks || tasks[e->task]->state == TS_DONE) {
      Buf r = {0}; ev_text(&r, e->task, e->op, e->args);
      diverge("the recording has %s, but %s %s", r.s, who(e->task), e->task >= ntasks ? "was never started" : "has finished");
    }
    pthread_cond_wait(&tasks[me]->cv, &mu);
  }
}
static Ev *replay_wait(int me, const char *op, const char *args) { return replay_wait_g(me, op, args, 0); }
static void replay_next(void) {    /* mu held */
  holding = 0; pos++;
  if (pos < nev && evs[pos].task < ntasks) pthread_cond_signal(&tasks[evs[pos].task]->cv);
}
static void start_event(int me, const char *op, const char *args) { if (fx_mode == FX_REPLAY) replay_wait(me, op, args); else take_turn(me); }
/* the same, for an event the program asked for: its turn checks the program's memory first */
static Ev *start_gated(int me, const char *op, const char *args) {
  Ev *e = NULL;
  if (fx_mode == FX_REPLAY) { if (!(e = replay_wait_g(me, op, args, 1))) mem_fail(); }
  else { take_turn(me); if (mem_gate(me)) mem_fail(); }
  return e;
}
static void end_event(int me) { seq++; if (fx_mode == FX_REPLAY) replay_next(); else pass_turn(me); }

/* ---------- builtins with effects ---------- */
static int class_of(Builtin *b) {
  if (!strcmp(b->module, "task")) return CLS_TASK;
  if (!strcmp(b->module, "console")) return strcmp(b->name, "read_line") ? CLS_LOCAL : CLS_WAIT;
  if (!strcmp(b->module, "net") && (!strcmp(b->name, "accept") || !strcmp(b->name, "read"))) return CLS_WAIT;
  return CLS_INPUT;
}
static void name_handles(Value v) {   /* a Listener or Conn made by this event gets the next name */
  if (v.tag == V_HANDLE && v.h->kind != 3 && !v.h->rid) v.h->rid = ++next_rid;
  else if (v.tag == V_OBJ) for (int i = 0; i < v.o->n; i++) name_handles(v.o->f[i]);
}
Value fx_builtin(int bi, Value *a, Node *at) {
  g_steps = 0;   /* rule S20: an effect starts the task's steps afresh */
  Builtin *b = &builtins[bi];
  int c = cls[bi];
  if (c == CLS_TASK) return b->f(a, at);
  if (!strcmp(b->name, "read") && !strcmp(b->module, "net") && a[1].tag == V_INT && a[1].i <= 0) runtime_error(at, "net.read needs a size > 0");
  int me = my_task;
  char op[64]; snprintf(op, sizeof op, "%s.%s", b->module, b->name);
  Buf args = {0};
  if (fx_mode != FX_PLAIN) enc_args(&args, a, b->arity);
  const char *as = args.s ? args.s : "";
  Value r;
  pthread_mutex_lock(&mu);
  if (fx_mode == FX_REPLAY) {
    Ev *e = start_gated(me, op, as);
    pthread_mutex_unlock(&mu);
    if (c == CLS_LOCAL) r = b->f(a, at);
    else {
      const char *p = e->result; dec_fail = 0; r = dec(&p);
      if (dec_fail) diverge("the recorded result '%s' of %s can't be read", e->result, op);
    }
    pthread_mutex_lock(&mu); end_event(me); pthread_mutex_unlock(&mu);
    free(args.s);
    return r;
  }
  start_gated(me, op, as);
  if (c == CLS_WAIT) {
    tasks[me]->state = TS_WORLD; pass_turn(me);
    pthread_mutex_unlock(&mu);
    r = b->f(a, at);
    pthread_mutex_lock(&mu);
    tasks[me]->state = TS_RUN; take_turn(me);
  } else {
    pthread_mutex_unlock(&mu);
    r = b->f(a, at);
    pthread_mutex_lock(&mu);
  }
  name_handles(r);
  if (fx_mode == FX_RECORD) { Buf res = {0}; enc(&res, r); log_event(me, op, as, res.s); free(res.s); }
  end_event(me);
  pthread_mutex_unlock(&mu);
  free(args.s);
  return r;
}

/* A C function called through ffi: its result is recorded, and a replay doesn't call it. */
Value fx_ffi(Fn *f, Value *a, Value (*call)(Fn *, Value *)) {
  g_steps = 0;   /* rule S20 */
  int me = my_task;
  char op[160]; snprintf(op, sizeof op, "ffi.%s", f->symbol);
  Buf args = {0};
  if (fx_mode != FX_PLAIN) enc_args(&args, a, f->nparams);
  const char *as = args.s ? args.s : "";
  Value r;
  pthread_mutex_lock(&mu);
  if (fx_mode == FX_REPLAY) {
    Ev *e = start_gated(me, op, as);
    const char *p = e->result; dec_fail = 0; r = dec(&p);
    if (dec_fail) diverge("the recorded result '%s' of %s can't be read", e->result, op);
    end_event(me); pthread_mutex_unlock(&mu); free(args.s);
    return r;
  }
  start_gated(me, op, as);
  pthread_mutex_unlock(&mu);
  r = call(f, a);
  pthread_mutex_lock(&mu);
  if (fx_mode == FX_RECORD) { Buf res = {0}; enc(&res, r); log_event(me, op, as, res.s); free(res.s); }
  end_event(me);
  pthread_mutex_unlock(&mu);
  free(args.s);
  return r;
}

/* ---------- task.spawn and task.join (rule S7, in turns) ---------- */
static void task_end(TaskRec *t) {
  pthread_mutex_lock(&mu);
  t->state = TS_RUN;   /* a failure may have come while it waited for the world */
  start_event(t->id, "task.finish", t->failed ? "failed" : "ok");
  t->state = TS_DONE;
  held_total -= t->held; t->held = 0;   /* rule S17: what it held is freed or handed on */
  for (int i = 0; i < ntasks; i++) if (tasks[i]->state == TS_JOIN && tasks[i]->join_on == t->id) tasks[i]->state = TS_RUN;
  log_event(t->id, "task.finish", t->failed ? "failed" : "ok", "()");
  end_event(t->id);
  if (fx_mode == FX_REPLAY) for (int i = 0; i < ntasks; i++) pthread_cond_signal(&tasks[i]->cv);   /* to see that it finished */
  pthread_mutex_unlock(&mu);
}
static void *task_main(void *p) {
  TaskRec *t = p;
  my_task = t->id;
  heap_others = t->others0; heap_cap = MAX_HEAP - heap_others;   /* rule S17 */
  stack_note_base();
  cur_effects = t->eff;
  jmp_buf jb; test_jmp = &jb;
  if (setjmp(jb)) { t->failed = 1; t->line = err_line; snprintf(t->msg, sizeof t->msg, "%s", err_raw); }
  else {
    Value thunk = vdup(t->thunk);
    t->result = apply_value(thunk, NULL, 0);
    drop(thunk);
    val_share(t->result);   /* rule S17: the joining thread reads it */
  }
  test_jmp = NULL;
  holding = 0;
  mem_thread_exit();
  task_end(t);
  return NULL;
}
Value fx_task_spawn(Value *a, Node *at) {
  Value f = a[0];
  if (f.tag != V_FN || f.c->bi >= 0 || f.c->fn->nparams != 0) runtime_error(at, "task.spawn takes a function with no parameters");
  if (f.c->fn->effects & ~cur_effects) runtime_error(at, "the task uses %s, which isn't declared here", effects_str(f.c->fn->effects & ~cur_effects));
  int me = my_task;
  pthread_mutex_lock(&mu);
  start_gated(me, "task.spawn", "");
  TaskRec *t = new_task();
  t->others0 = held_total;
  val_share(f);   /* rule S17: the task's thread reads the function and what it holds */
  t->thunk = vdup(f); t->eff = f.c->fn->effects; t->state = TS_RUN;
  char res[32]; snprintf(res, sizeof res, "#T%d", t->id);
  if (fx_mode == FX_REPLAY && strcmp(evs[pos].result, res)) diverge("the recording started %s here, but the program starts task %d", evs[pos].result, t->id);
  if (eval_thread_start(&t->th, task_main, t, &t->stack)) die("can't start a thread for task.spawn");
  log_event(me, "task.spawn", "", res);
  end_event(me);
  pthread_mutex_unlock(&mu);
  Value h = mk_handle(3, -1); h.h->p = t; h.h->rid = t->id;
  return h;
}
static Value join_task(TaskRec *t, int explicit_join, Node *at) {
  int me = my_task;
  char args[32]; snprintf(args, sizeof args, "#T%d", t->id);
  pthread_mutex_lock(&mu);
  if (fx_mode == FX_REPLAY) {
    start_gated(me, "task.join", args);
    if (t->state != TS_DONE) diverge("the recording has %s join task %d after it finished, but it hasn't finished", who(me), t->id);
  } else {
    start_gated(me, "task.join", args);
    if (t->state != TS_DONE) {
      tasks[me]->state = TS_JOIN; tasks[me]->join_on = t->id;
      pass_turn(me);
      take_turn(me);   /* it can go again once the task has finished */
    }
  }
  t->joined = 1;
  log_event(me, "task.join", args, "()");
  end_event(me);
  int claim = !t->thread_claimed; t->thread_claimed = 1;
  int report = t->failed && (explicit_join || !t->reported); if (report) t->reported = 1;
  pthread_mutex_unlock(&mu);
  if (claim) eval_thread_join(t->th, t->stack);
  if (report) runtime_error_line(t->line, t->msg);
  (void)at;
  return vdup(t->result);
}
Value fx_task_join(Value *a, Node *at) {
  if (a[0].tag != V_HANDLE || a[0].h->kind != 3) runtime_error(at, "expected a Task");
  return join_task(a[0].h->p, 1, at);
}
/* Rule S7: at the end, main joins every task nobody joined, in id order. */
void join_all_tasks(void) {
  for (int i = 1;; i++) {
    pthread_mutex_lock(&mu);
    if (i >= ntasks) { pthread_mutex_unlock(&mu); return; }
    TaskRec *t = tasks[i];
    int skip = t->joined;
    pthread_mutex_unlock(&mu);
    if (!skip) join_task(t, 0, NULL);
  }
}

/* ---------- the end of a run ---------- */
void fx_exit(int code) {
  if (fx_mode == FX_PLAIN) return;
  char args[16]; snprintf(args, sizeof args, "%d", code);
  pthread_mutex_lock(&mu);
  start_event(my_task, "exit", args);
  log_event(my_task, "exit", args, "()");
  end_event(my_task);
  if (fx_mode == FX_REPLAY && pos < nev) diverge("the program has ended, but the recording goes on");
  if (logf) fflush(logf);
  pthread_mutex_unlock(&mu);
}
/* A failure that ends the program happens at its thread's turn, so other tasks have done
   exactly the same events by then on every run. Called with nothing locked; never returns
   the lock, so no other task's event can come after it. */
void fx_failing(void) {
  if (!tasks) return;
  pthread_mutex_lock(&mu);
  start_event(my_task, "fail", "");
  log_event(my_task, "fail", "", "()");
  seq++;
  if (logf) fflush(logf);
}

/* ---------- setup ---------- */
static char *slurp(const char *path, size_t *n) {
  FILE *f = fopen(path, "rb"); if (!f) return NULL;
  Buf b = {0}; char tmp[65536]; size_t k;
  while ((k = fread(tmp, 1, sizeof tmp, f)) > 0) put(&b, tmp, k);
  fclose(f); *n = b.n; return b.s ? b.s : calloc(1, 1);
}
/* the args part of an event line: from after the op to " = " or "= " outside a text */
static char *split_event(char *s, char **res) {
  int q = 0;
  for (char *p = s; *p; p++) {
    if (q) { if (*p == '\\' && p[1]) p++; else if (*p == '"') q = 0; continue; }
    if (*p == '"') { q = 1; continue; }
    if (*p == '=' && (p == s || p[-1] == ' ') && p[1] == ' ') {
      char *end = p; while (end > s && end[-1] == ' ') end--; *end = 0;
      *res = p + 2; return s;
    }
  }
  return NULL;
}
static char *hdr_program, *hdr_args; static hv hdr_hash, hdr_contracts; static int hdr_has_hash, hdr_has_contracts, hdr_has_steps;
/* Opens a recording or a replay. For a replay, argv and argc become the recorded ones. */
void fx_open(int mode, const char *path, const char *what, int *argc, char ***argv) {
  fx_mode = mode; log_path = path;
  cls = calloc(nbuiltins, sizeof(int));
  for (int i = 0; i < nbuiltins; i++) cls[i] = builtins[i].effect ? class_of(&builtins[i]) : CLS_OTHER;
  cpu_set_t cpus; spin_limit = sched_getaffinity(0, sizeof cpus, &cpus) == 0 && CPU_COUNT(&cpus) > 1 ? 4000 : 0;
  pthread_mutex_lock(&mu);
  TaskRec *m = new_task(); m->state = TS_RUN; m->joined = 1; m->thread_claimed = 1;
  turn = 0;
  pthread_mutex_unlock(&mu);
  if (mode == FX_RECORD) {
    logf = fopen(path, "w");
    if (!logf) die("can't write the recording '%s'", path);
    setvbuf(logf, NULL, _IOLBF, 0);
    hdr_program = strdup(what);
    Buf b = {0};
    for (int i = 0; i < *argc; i++) { put(&b, " ", 1); enc_text(&b, (*argv)[i], strlen((*argv)[i])); }
    hdr_args = b.s ? b.s : strdup("");
  } else if (mode == FX_REPLAY) {
    size_t n; char *src = slurp(path, &n);
    if (!src) die("can't read the recording '%s'", path);
    char *save = NULL, *line = strtok_r(src, "\n", &save);
    if (line && !strcmp(line, "intent-recording 1")) die("'%s' was made before contracts were part of the meaning (rule S12); record it again", path);
    if (line && (!strcmp(line, "intent-recording 2") || !strcmp(line, "intent-recording 3"))) die("'%s' was made before hashes were 128 bits; record it again", path);
    if (!line || strcmp(line, "intent-recording 4")) die("'%s' is not a recording made with --record", path);
    int cap = 0;
    while ((line = strtok_r(NULL, "\n", &save))) {
      if (!strncmp(line, "program ", 8)) hdr_program = line + 8;
      else if (!strncmp(line, "hash ", 5)) { if (!hv_parse(line + 5, &hdr_hash)) die("%s: can't read its hash", path); hdr_has_hash = 1; }
      else if (!strncmp(line, "contracts ", 10) && !nev) { if (!hv_parse(line + 10, &hdr_contracts)) die("%s: can't read its contracts", path); hdr_has_contracts = 1; }
      else if (!strncmp(line, "steps ", 6) && !nev) { char *e; step_budget = strtoll(line + 6, &e, 10); if (*e || step_budget < 1) die("%s: can't read its steps", path); hdr_has_steps = 1; }
      else if (!strncmp(line, "args", 4) && !hdr_args && !nev) hdr_args = line + 4;
      else {
        char *p = line; while (*p >= '0' && *p <= '9') p++;
        if (p == line || *p++ != ' ' || *p++ != 't') die("%s: can't read the line '%.60s'", path, line);
        int task = (int)strtol(p, &p, 10);
        if (*p++ != ' ') die("%s: can't read the line '%.60s'", path, line);
        char *op = p; while (*p && *p != ' ') p++;
        if (!*p) die("%s: can't read the line '%.60s'", path, line);
        *p++ = 0;
        char *res = NULL; char *args = split_event(p, &res);
        if (!args) die("%s: can't read the line '%.60s'", path, line);
        if (nev == cap) { cap = cap * 2 + 64; evs = realloc(evs, sizeof(Ev) * cap); }
        evs[nev].task = task; evs[nev].op = op; evs[nev].args = args; evs[nev].result = res; nev++;
      }
    }
    if (!hdr_program || !hdr_has_hash || !hdr_has_steps || !hdr_args) die("'%s' is missing its header", path);
    if (strcmp(hdr_program, what)) die("'%s' is a recording of '%s', not '%s'", path, hdr_program, what);
    const char *p = hdr_args; int k = 0; char **av = malloc(sizeof(char *) * (strlen(hdr_args) + 1));
    for (;;) { skipsp(&p); if (!*p) break; dec_fail = 0; Value v = dec(&p); if (dec_fail || v.tag != V_TEXT) die("%s: can't read its args", path); av[k++] = v.t->s; }
    *argv = av; *argc = k;
  }
}
void fx_header(hv hash, hv contracts) {
  char a[33], b[33];
  if (fx_mode == FX_RECORD)
    fprintf(logf, "intent-recording 4\nprogram %s\nhash %s\ncontracts %s\nsteps %lld\nargs%s\n", hdr_program,
            hv_hex(hash, a), hv_hex(contracts, b), (long long)step_budget, hdr_args);
  /* a recording made before S15 has no contracts line, and only its logic can be compared */
  if (fx_mode == FX_REPLAY) changed = hdr_hash != hash ? 1 : hdr_has_contracts && hdr_contracts != contracts ? 2 : 0;
}
