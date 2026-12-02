/* Intent reference implementation of the round-1 grammar.
   Plain C11 plus POSIX threads and sockets. No other dependencies. */
#ifndef INTENT_REF_H
#define INTENT_REF_H
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <setjmp.h>
#include <pthread.h>

/* ---------- memory and strings ---------- */
void *xalloc(size_t n);               /* thread-local bump arena, zeroed, never freed */
char *xstrndup(const char *s, size_t n);
const char *intern(const char *s, size_t n);
const char *in(const char *s);        /* intern a C string */
__attribute__((noreturn)) void die(const char *fmt, ...);

/* ---------- tokens ---------- */
/* a logic, spec or contract hash: 128 bits, so two programs share one only by meaning */
typedef unsigned __int128 hv;
typedef enum { TK_EOF, TK_NL, TK_INT, TK_TEXT, TK_LID, TK_UID, TK_KW, TK_SYM } TokKind;
typedef struct {
  TokKind k;
  const char *s;      /* interned spelling (for TEXT: raw contents between quotes) */
  int64_t i;
  int line, col, off, end;
} Tok;

typedef struct {
  const char *file;
  const char *src;
} Source;

Tok *lex(const char *src, const char *file, int *ntok, int line0);

/* ---------- types ---------- */
typedef struct Type Type;
struct Type {
  enum { TY_NAMED, TY_FN } kind;
  const char *name;          /* Int, List, Point, T ... */
  Type **args; int nargs;    /* type arguments, or fn parameter types */
  Type *ret;                 /* fn result */
  unsigned effects;          /* fn effects */
  int parens;                /* written in parentheses */
  const char *qual;          /* module written before the name, as in net.Conn; NULL if bare */
  int resolved;              /* the checker has set name to the declaring type's qname */
};

typedef struct TypeDecl TypeDecl;
typedef struct Ctor {
  const char *name;
  TypeDecl *owner;
  int index;
  const char **fnames; Type **ftypes; int nfields;
} Ctor;

struct TypeDecl {
  const char *name;
  const char **tparams; int ntparams;
  int is_record;
  Ctor **ctors; int nctors;   /* a record has one ctor named like the type */
  int line, off;             /* off: where 'type' starts in its file, for fmt */
  const char *module;        /* NULL for the root file and the prelude */
  const char *qname;         /* "net.Conn" for a module's type; the bare name in the root and prelude */
  int prelude;               /* Option, Result: named the same everywhere */
  int opaque;                /* 'type Dict[K, V]' with no '=': only the module's primitives make one */
  const char *file;
  int rt;                    /* opaque: the runtime value its primitives make (see opaque_rt) */
};

/* ---------- AST ---------- */
typedef enum {
  N_INT, N_TEXT, N_INTERP, N_BOOL, N_UNIT, N_VAR, N_QNAME, N_CTOR, N_RECORD,
  N_FIELDINIT, N_LIST, N_FIELD, N_CALL, N_BIN, N_NOT, N_NEG, N_IF, N_MATCH,
  N_CASE, N_DO, N_LET, N_FOR, N_LAMBDA, N_UPDATE, N_RANGE, N_RESULT, N_CONCAT, N_IS,
  /* patterns */
  P_WILD, P_BIND, P_INT, P_TEXT, P_BOOL, P_CTOR, P_LIST
} NodeKind;

enum { OP_ADD, OP_SUB, OP_MUL, OP_EQ, OP_NE, OP_LT, OP_LE, OP_GT, OP_GE, OP_AND, OP_OR, OP_CAT };

typedef struct Fn Fn;
typedef struct Node Node;
struct Value; struct Frame;
struct Node {
  NodeKind kind;
  int line, col, off, end;
  const char *src;           /* source the offsets point into */
  const char *name;          /* identifier, field, module, ctor, let name, text literal */
  const char *name2;         /* member in module.member, fold accumulator, list-pattern rest */
  const char *qual;          /* module written before a constructor or record, as in text.Less */
  int64_t ival;              /* int value, bool value, op, inclusive flag, try flag */
  Node **kids; int nkids;
  int paren;
  /* resolution */
  int depth, slot;           /* N_VAR, binders */
  int slot2;                 /* fold accumulator slot, list rest slot */
  Fn *fn;                    /* callee for direct calls, lambda for N_LAMBDA, const */
  Ctor *ctor;                /* N_CTOR, N_RECORD, P_CTOR */
  int bi;                    /* builtin index for N_QNAME */
  int effectful;             /* contains an effect or try */
  int is_const;              /* N_VAR naming a const */
  int field_index;           /* cached for N_FIELD of a single-record name */
  void *cache;               /* evaluator cache: literal text, function value */
  int move;                  /* rule S17: N_VAR that is its slot's last use, so the value moves out instead of being shared */
};

struct Fn {
  const char *name;
  int line, off;              /* off: where the item starts in its file, for fmt */
  const char **tparams; int ntparams;
  const char **pnames; Type **ptypes; int nparams;
  Type *ret;
  unsigned effects;
  Node **requires; int nreq;
  Node **ensures; int nens;
  Node *decreases;           /* rule S19: what each call of its recursion group makes smaller, or NULL */
  int decreases_inferred;     /* rule S19: check worked the decreases out (eval.c infer_measure) */
  int dec_off;                /* rule S19: where the written 'decreases' starts in its file, for fmt */
  int dec_redundant;          /* rule S19: the written decreases is the one check works out, so fmt leaves it out */
  int mplan[12], mplan_n;     /* rule S19: the decreases as a few stack steps when it is simple (eval.c), else 0 */
  int64_t mconst[4];
  Node **examples; int nex;
  Node *body;
  int is_extern, is_lambda, is_const, is_test, is_law;
  const char *symbol; void *sym;
  int prim;                  /* extern: 0 not looked up yet, -1 a C function, else 1 + builtin index */
  int nslots;                /* frame size (params + locals + result slot) */
  int result_slot;
  int heap_frame;            /* has lambdas or tasks inside: frame must outlive call */
  int group, tj_index, tj_low, tj_on;   /* rule S12: recursion group (functions that call each other) */
  int self_call, recursive;  /* rule S19: calls itself directly; is in a recursion group that can go round */
  int has_try;
  Fn *parent;                /* lexical parent for lambdas */
  hv hash, spec_hash; int hash_state;
  int *prank;                /* hash: canonical position of each parameter */
  /* tests */
  int nforall;
  /* consts */
  int const_ready; struct Value *const_val; pthread_t const_owner; int const_line; char *const_msg;
  const char *src_file;
  const char *module;        /* NULL for the root file, else the library module's path */
  void (*native)(struct Value *out, struct Frame *fr, int tail);   /* the native build: the body, compiled (native.c) */
};

/* ---------- program ---------- */
typedef struct {
  const char *path;          /* full module path, e.g. "text" or "net.http" */
  const char *file;
  const char *uses[32]; const char *alias[32]; int use_line[32]; int use_used[32]; int nuses;
  int use_other[32]; Fn *use_meas[32][4]; int use_nmeas[32];   /* fmt: a use only written measures need (rule S19) */
  int declares_effect, effect_line;
  int loaded;
} Module;

typedef struct {
  const char *module;
  Module *mods[64]; int nmods;  /* mods[0] is the root file */
  Fn **fns; int nfns;
  Fn **consts; int nconsts;
  Fn **tests; int ntests;
  Fn **laws; int nlaws;        /* every loaded module's laws, in load order */
  Fn **lambdas; int nlambdas;
  TypeDecl **types; int ntypes;
  Ctor **ctors; int nctors;
  const char *file; const char *src;
  int warnings, errors;
} Program;

extern Program prog;

void parse_file(const char *src, const char *file, int is_prelude);
Type *mk_type(const char *name);
Fn *find_fn(const char *name);
void check_unread_errors(void);
Module *find_module(const char *path);
Module *add_module(const char *path);
extern const char *cur_module;   /* module whose items are being parsed or checked; NULL for the root */
const char *qualify(const char *module, const char *name);
Fn *resolve_fn(const char *bare);
void set_cur_file(const char *file);
int effect_count(void);
const char *effect_name(int bit);
TypeDecl *find_type(const char *name);   /* by qname */
TypeDecl *find_type_in(const char *module, const char *name);   /* module NULL: root; falls back to the prelude */
Ctor *find_ctor_in(const char *module, const char *name);
Module *use_target(const char *alias);   /* the module a 'use' line of the current file names, or NULL */
Ctor *find_ctor(const char *name);
void check_program(int strict);
void type_program(void);   /* rule S13: every expression has one type before the program runs */
void error_at(int line, int col, const char *fmt, ...);
void warn_at(int line, int col, const char *fmt, ...);
const char *node_src(Node *n);   /* source text of a node */
int fmt_file(const char *file, int write, int width);   /* fmt.c: the file in its one written form */

/* ---------- effects ---------- */
enum { EF_CONSOLE = 1, EF_FS = 2, EF_ENV = 4, EF_CLOCK = 8, EF_NET = 16, EF_TASK = 32, EF_FFI = 64 };
unsigned effect_bit(const char *name);
const char *effects_str(unsigned e);

/* ---------- values ---------- */
typedef enum { V_UNIT, V_BOOL, V_INT, V_TEXT, V_LIST, V_RANGE, V_OBJ, V_FN, V_DICT, V_HANDLE } ValTag;

typedef struct Text { int64_t len, cap; char s[]; } Text;   /* s[len] is 0; cap bytes fit before it */
typedef struct ListBuf { struct Value *items; int64_t start, used, cap; } ListBuf; /* items[start..used) hold values; slack on both sides */
typedef struct List { ListBuf *buf; int64_t off, len; } List;
typedef struct Range { int64_t lo, hi; } Range;   /* hi exclusive */
typedef struct Obj { Ctor *ctor; int n; struct Value *f; } Obj;
typedef struct Frame Frame;
typedef struct Closure { Fn *fn; Frame *env; int bi; } Closure;   /* bi >= 0: builtin */
typedef struct Dict { int64_t n, cap; struct Value *keys, *vals; } Dict;
typedef struct Handle { int kind; int64_t fd; void *p; int64_t rid; } Handle; /* 1 listener 2 conn 3 task; rid: its name in a recording */

typedef struct Value {
  ValTag tag;
  union { int64_t i; Text *t; List *l; Range *r; Obj *o; Closure *c; Dict *d; Handle *h; void *p; };
} Value;

struct Frame { Frame *parent; Fn *fn; int heap, n; Value slots[]; };   /* heap: counted like a value (rule S17); n slots */

static inline Value v_int(int64_t i) { Value v; v.tag = V_INT; v.i = i; return v; }
static inline Value v_bool(int b) { Value v; v.tag = V_BOOL; v.i = b ? 1 : 0; return v; }
static inline Value v_unit(void) { Value v; v.tag = V_UNIT; v.i = 0; return v; }
Value v_text(const char *s, int64_t n);
Value v_cstr(const char *s);
Value v_list(Value *items, int64_t n);   /* takes over the items */
Value list_with_cap(int64_t n, int64_t cap);   /* n unit items, room for cap */
Value list_view(ListBuf *b, int64_t off, int64_t len);   /* shares b */
Value v_obj(Ctor *c, Value *f, int n);
Value v_some(Value x);
Value v_none(void);
Value v_ok(Value x);
Value v_err(Value x);
Value v_err_text(const char *s);
Value list_from_range(Range *r);
List *as_list(Value v);           /* materialize ranges */
int64_t list_len(Value v);
Value list_at(Value v, int64_t i);
Value list_concat(Value a, Value b);
int val_eq(Value a, Value b);
int val_cmp(Value a, Value b);
void val_print(FILE *f, Value v, int quote);
char *val_str(Value v);           /* for reports */

/* ---------- memory (rule S17): values are counted, freed when the last reference goes,
   and updated in place when nothing else holds them (mem.c) ---------- */
typedef struct Hdr { int32_t rc; uint8_t kind, shared, counted, pad; int64_t bytes; } Hdr;   /* counted: shared with list.par_map's workers, still this thread's */   /* before every counted object */
enum { K_TEXT = 1, K_LIST, K_BUF, K_RANGE, K_OBJ, K_CLOSURE, K_DICT, K_HANDLE, K_FRAME };
/* rc > 0: one thread's, with that many references; rc < 0: shared between threads, counted
   atomically; rc == 0: kept for the whole run (constants, literals) */
#define MAX_HEAP ((int64_t)2 << 30)   /* rule S17: bytes of values a program may hold at once */
extern __thread int64_t heap_cap;      /* what this thread may hold: MAX_HEAP less the other tasks' counts at its last event */
extern __thread int64_t heap_others;   /* those counts */
extern __thread int64_t heap_live;     /* bytes of values this thread holds, by the same count in every build */
extern __thread int64_t heap_peak;     /* the most heap_live + a request has been since it was last set */
extern __thread const char *heap_peak_fn;   /* the function that made that request */
const char *cur_fn_name(void);
void *rc_new(size_t payload, int kind);         /* zeroed, one reference */
void *rc_keep(size_t payload, int kind);        /* zeroed, kept for the whole run, not counted */
void *raw_new(size_t bytes);                    /* zeroed array owned by a counted object */
void raw_free(void *p, size_t bytes);
void *raw_grow(void *p, size_t old, size_t now);
void rc_release(void *p);
void heap_over(int64_t want);
void heap_over_at(const char *fn, int64_t total);                   /* eval.c: the rule S17 failure */
void val_share(Value v);                        /* before a value reaches another thread */
void val_lend(Value v);                         /* before list.par_map's workers read it: shared, still counted here */
void val_keep(Value v);                         /* a value kept for the whole run */
void frame_share(Frame *f);
void mem_thread_exit(void);
static inline int val_heap(Value v) { return v.tag >= V_TEXT && v.tag <= V_HANDLE; }
static inline Hdr *hdr(void *p) { return (Hdr *)p - 1; }
static inline void rc_inc(void *p) {
  Hdr *h = hdr(p); int32_t rc = __atomic_load_n(&h->rc, __ATOMIC_RELAXED);
  if (rc > 0) h->rc = rc + 1; else if (rc < 0) __atomic_fetch_sub(&h->rc, 1, __ATOMIC_RELAXED);
}
static inline void rc_dec(void *p) {
  Hdr *h = hdr(p); int32_t rc = __atomic_load_n(&h->rc, __ATOMIC_RELAXED);
  if (rc > 1) h->rc = rc - 1; else if (rc != 0) rc_release(p);
}
static inline int rc_unique(void *p) { return hdr(p)->rc == 1; }   /* only this reference: safe to change in place */
static inline Value vdup(Value v) { if (val_heap(v)) rc_inc(v.p); return v; }
static inline void drop(Value v) { if (val_heap(v)) rc_dec(v.p); }
static inline void drop_n(Value *v, int64_t n) { for (int64_t i = 0; i < n; i++) drop(v[i]); }
static inline void frame_inc(Frame *f) { if (f && f->heap) rc_inc(f); }
static inline void frame_dec(Frame *f) { if (f && f->heap) rc_dec(f); }
Frame *frame_new(Fn *f, int nslots, Frame *parent);   /* a counted frame; holds a reference to parent */
Text *text_new(int64_t len);                    /* counted, len bytes plus the 0 */
Value v_text_take(Text *t);
Value fn_builtin_value(int bi);                 /* a builtin as a function value, kept for the run */
void temps_push(Value v);                       /* builtins.c: a list made from a range for one call */
int temps_mark(void);                           /* temps made after the mark are dropped by temps_release */
void temps_release(int mark);

/* ---------- evaluation ---------- */
Value eval(Node *n, Frame *fr, int tail);
Value call_fn(Fn *f, Frame *env, Value *args, int nargs);
Value apply_value(Value f, Value *args, int nargs);
Value const_value(Fn *c);
__attribute__((noreturn)) void runtime_error(Node *at, const char *fmt, ...);
void contract_groups(void);   /* rule S12: find recursion groups, before anything runs */
void termination_check(void); /* rule S19: every recursion says what makes it finish, or uses forever */
hv measure_hash(Fn *f, Node *m);   /* rule S19: the hash a measure adds to the spec */
Node *parse_expr_text(const char *text, const char *file, int line, const char *module);   /* rule S19: a worked-out measure */
int is_length_call(Node *n);  /* rule S19: a call of list.length */
void check_measure(Fn *f);    /* rule S19: resolve a worked-out measure */
void type_measure(Fn *f);     /* rule S19: type a worked-out measure */
void measure_step(Fn *f, struct Frame *fr, int in_group);   /* rule S19: work out the decreases of a call and check it */
extern unsigned forever_bit;  /* rule S19: the 'forever' effect, or 0 if no program uses it */
__attribute__((noreturn)) void runtime_error_line(int line, const char *msg);   /* re-raise a failure caught on another thread */
extern __thread int err_line;                /* line of the last failure caught with test_jmp */
extern __thread char err_raw[900];            /* its message, without the line */
/* Semantics rule S6: evaluation may nest at most MAX_DEPTH levels, on every thread and build.
   A level is one expression evaluated inside another, plus 1 + slots/8 for each call's frame. */
#define MAX_DEPTH 4000000
#define EVAL_STACK ((size_t)8 << 30)          /* every evaluator thread reserves this much stack, committed only as used:
                                                 MAX_DEPTH levels took at most 1,130 bytes each in every build measured */
int eval_thread_start(pthread_t *th, void *(*fn)(void *), void *arg, void **stack);
void eval_thread_join(pthread_t th, void *stack);
extern __thread int64_t dec_m;           /* rule S19: the measure of the running body whose function has a 'decreases' */
extern __thread int dec_fresh;           /* rule S19: 1 while a clause is worked out, and in calls a primitive makes: they start afresh */
extern __thread int call_depth;           /* levels in use on this thread (rule S6) */
void stack_note_base(void);
extern __thread jmp_buf *test_jmp;
extern __thread char test_msg[1024];
extern __thread unsigned cur_effects;

extern int opt_trace_calls;
extern __thread long long stat_calls;
/* Semantics rule S20: a task may take at most step_budget steps between two effects. A step is
   a call (each turn of a last-step chain too) or a turn of a 'for', counted the same in every
   build, so a computation that runs too long fails at the same step everywhere. */
#define STEP_BUDGET_DEFAULT 1000000000LL
extern __thread int64_t g_steps;           /* steps since this task's last effect */
extern int64_t step_budget;
__attribute__((noreturn)) void step_fail_call(Fn *f);
__attribute__((noreturn)) void step_fail_for(Node *n);
__attribute__((noreturn)) void step_fail_map(Node *at);

/* ---------- builtins ---------- */
typedef Value (*BuiltinFn)(Value *args, Node *at);
typedef struct {
  const char *module, *name;
  int arity;
  unsigned effect;
  BuiltinFn f;
  const char *ret;          /* return type name for static checks: "Unit", "Int", ... or NULL */
  int higher_order;         /* takes a function that must be pure */
} Builtin;
extern Builtin builtins[];
extern int nbuiltins;
int find_builtin(const char *module, const char *name);
int is_module_name(const char *s);
int is_std_module(const char *s);
int opaque_rt(const char *module, const char *name);   /* 1 dict.Dict 2 net.Listener 3 net.Conn 4 task.Task, 0 none */
int find_primitive(const char *symbol);
extern Ctor *ctor_some, *ctor_none, *ctor_ok, *ctor_err, *ctor_less, *ctor_equal, *ctor_greater, *ctor_split;
void builtins_init(void);
void own_program(void);
void native_load(void);     /* native.c: compile every body to LLVM IR and load it; only in a -DINTENT_NATIVE build */     /* own.c, rule S17: mark each name's last use, before anything runs */
extern int g_argc; extern char **g_argv;
void join_all_tasks(void);
Value mk_handle(int kind, int64_t fd);

/* ---------- effects in turns, recorded and replayed (fx.c, rules S10 and S11) ---------- */
enum { FX_PLAIN, FX_RECORD, FX_REPLAY };
extern int fx_mode;
void fx_open(int mode, const char *path, const char *what, int *argc, char ***argv);
void fx_header(hv hash, hv contracts);
Value fx_builtin(int bi, Value *args, Node *at);
Value fx_ffi(Fn *f, Value *args, Value (*call)(Fn *, Value *));
Value fx_task_spawn(Value *args, Node *at);
Value fx_task_join(Value *args, Node *at);
void fx_exit(int code);
void fx_failing(void);
/* Rule S17: the evaluator owns the values it passes. A builtin borrows its arguments unless it
   consumes them (dict.put and dict.remove update a dict in place when nothing else holds it). */
Value builtin_owned(int bi, Value *args, Node *at);      /* the arguments are the callee's */
Value builtin_borrowed(int bi, Value *args, Node *at);   /* the caller keeps the arguments */
int builtin_consumes(int bi);

/* ---------- laws ---------- */
#define LAW_MAXSLOTS 96
typedef struct {
  Node *node[16];            /* what each metavariable matched */
  int miller[16], nb[16], bslot[16][4];   /* applied metavariable: its body binds these slots */
  int lmap[LAW_MAXSLOTS];    /* a name the law binds -> the slot it matched, -2 none yet */
} LawBind;
Node *law_lhs(Fn *law);
Node *law_rhs(Fn *law);
const char *law_module(Fn *law);
void law_bind_init(LawBind *b);
Fn *law_match(Node *t, const char *home, int loops_only, LawBind *b);
char *law_fix(Fn *law, LawBind *b, const char *alias, Node *subject);
char *law_head(Fn *law, const char *alias);
int law_names_call(Fn *law);
int node_eq(Node *a, Node *b);
int node_total(Node *t);          /* can't fail and has no effect (rule S3) */

/* ---------- hashing ---------- */
hv fn_logic_hash(Fn *f);
hv fn_spec_hash(Fn *f);
hv fn_contract_hash(Fn *f);
char *hv_hex(hv h, char out[33]);   /* 32 hex digits */
int hv_parse(const char *s, hv *out);   /* rule S15: every contract the function can reach */
Node *canon(Node *n);
int is_irrefutable_args(Node *p);
int check_val_type(Value v, Type *t, Fn *f);
const char *type_str(Type *t);

#endif
