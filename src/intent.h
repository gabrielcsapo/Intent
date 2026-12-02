/* Intent prototype: shared declarations.
 *
 * The program is a content-addressed graph (graph.c). Text is one view of it:
 * parser.c reads text into a syntax tree, check.c validates it, graph.c lowers
 * it into hash-consed nodes (normalizing equivalent spellings on the way),
 * print.c shows it again in the one canonical form, eval.c runs it with shared
 * work and contract checks, verify.c looks for counterexamples, and llvm.c
 * compiles it to native code through LLVM IR.
 *
 * Plain C11. No dependencies beyond a C compiler (and clang/LLVM for `build`). */
#ifndef INTENT_H
#define INTENT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* ---------- small utilities (util.c) ---------- */

#define VEC(T) struct { T *v; int n, cap; }
#define PUSH(vec, x)                                                              \
    do {                                                                          \
        if ((vec).n == (vec).cap) {                                               \
            (vec).cap = (vec).cap ? (vec).cap * 2 : 8;                            \
            (vec).v = xrealloc((vec).v, (size_t)(vec).cap * sizeof(*(vec).v));    \
        }                                                                         \
        (vec).v[(vec).n++] = (x);                                                 \
    } while (0)

typedef VEC(char *) StrVec;
typedef uint64_t Hash;
typedef VEC(Hash) HashVec;

void *xmalloc(size_t n);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
char *fmt(const char *f, ...) __attribute__((format(printf, 1, 2)));
char *short_hash(Hash h);
char *read_file(const char *path);
char *indent(const char *s, const char *prefix);

typedef struct { char *s; size_t n, cap; } Buf;
void bput(Buf *b, const char *s);
void bprintf(Buf *b, const char *f, ...) __attribute__((format(printf, 2, 3)));
char *bdone(Buf *b);

/* ---------- types and operators ---------- */

typedef enum { T_INT, T_BOOL } Type;
const char *type_name(Type t);

typedef enum { U_NEG, U_NOT } UnOp;
typedef enum {
    OP_ADD, OP_SUB, OP_MUL,
    /* Division is always named: `/` rounds differently across languages. */
    OP_FLOOR_DIV, OP_TRUNC_DIV, OP_FLOOR_MOD, OP_TRUNC_REM,
    OP_EQ, OP_NE, OP_LT, OP_LE, OP_GT, OP_GE,
    OP_AND, OP_OR
} BinOp;
const char *op_symbol(int op);
int op_prec(int op);          /* 1 or .. 5 mul, 7 named (prints as a call) */
bool op_named(int op);
int op_from_name(const char *name); /* -1 if not a named op */
bool op_is_cmp(int op);

/* ---------- syntax tree (input form only) ---------- */

typedef enum { E_INT, E_BOOL, E_VAR, E_RESULT, E_UNARY, E_BINARY, E_IF, E_CALL } ExprKind;
typedef struct Expr Expr;
struct Expr {
    ExprKind k;
    int64_t ival;
    char *name;
    int op;
    Expr *a, *b, *c;
    Expr **args;
    int nargs;
};

typedef struct {
    char *name;
    char **pnames;
    Type *ptypes;
    int np;
    Type ret;
    char **effects;
    int neff;
    Expr **req;
    int nreq;
    Expr **ens;
    int nens;
    Expr *body;
} FnDef;
typedef VEC(FnDef) Defs;

bool parse_program(const char *src, Defs *out, char **err);
bool check_defs(const Defs *defs, int **order, StrVec *errors);
bool is_reserved(const char *name);

/* ---------- the graph (graph.c) ---------- */

typedef enum { N_INT, N_BOOL, N_PARAM, N_RESULT, N_UNARY, N_BINARY, N_IF, N_CALL, N_FN } NodeKind;
typedef enum { C_RECUR, C_FN, C_PRINT } CalleeKind;

typedef struct {
    Type *ptypes;
    int np;
    Type ret;
    char **effects; /* sorted */
    int neff;
    Hash *req;
    int nreq;
    Hash *ens;
    int nens;
    Hash body;
} FnNode;

typedef struct {
    NodeKind k;
    int64_t ival;      /* Int value, Bool 0/1, Param index */
    int op;            /* UnOp or BinOp */
    Hash a, b, c;      /* children */
    CalleeKind ck;     /* call */
    Hash callee;
    Hash *args;
    int nargs;
    FnNode fn;         /* N_FN */
} Node;

typedef struct { Hash h; Node *node; } Slot;
typedef struct {
    Slot *slots;
    size_t cap, count;
    size_t requested; /* nodes asked for, counting repeats */
} Store;

Store *store_new(void);
Hash store_intern(Store *s, Node n);
Node *store_get(Store *s, Hash h);
int node_children(const Node *n, Hash *out, int max);

/* Labels live outside the graph: renaming only touches these. */
/* `flipped` lists the nodes whose operands the author wrote in the other
 * order. The hash ignores operand order; the printer uses this to give back
 * the order the author chose. */
typedef struct { char *name; Hash h; char **pnames; HashVec flipped; } Label;
typedef VEC(Label) Labels;

typedef struct {
    Store *store;
    Defs defs;     /* source order, used by the printer and by edits */
    Labels labels;
    StrVec warnings;
} Program;

bool program_load(const char *src, Program *p, StrVec *errs);
Hash prog_fn(const Program *p, const char *name); /* 0 when missing */
FnNode *prog_fn_node(const Program *p, Hash h);
const char *prog_name_of(const Program *p, Hash h);
const HashVec *prog_flipped(const Program *p, Hash fn);
const HashVec *prog_flipped_named(const Program *p, const char *name);
char **prog_param_names(const Program *p, Hash h);
Program prog_clone(const Program *p);

typedef struct { char *name; Hash old, now; } EditEntry;
typedef struct { VEC(EditEntry) changed; StrVec unchanged; size_t new_nodes; } EditReport;
bool prog_edit(Program *p, const char *fn_src, EditReport *rep, StrVec *errs);

/* ---------- canonical text and views (print.c) ---------- */

char *print_program(const Program *p);
char *print_fn(const Program *p, const char *name);
/* args != NULL substitutes values for parameters (and `result` when has_result). */
char *print_expr(const Program *p, Hash fh, Hash e, const int64_t *args, bool has_result, int64_t result);
char *value_str(Type t, int64_t v);
char *describe_graph(const Program *p, const char *name);
char *to_dot(const Program *p, const char *name);

/* ---------- evaluation (eval.c) ---------- */

typedef struct Cache Cache;
Cache *cache_new(void);
bool cache_get(Cache *c, Hash f, const int64_t *args, int n, int64_t *out);
void cache_put(Cache *c, Hash f, const int64_t *args, int n, int64_t v);

typedef enum { F_NONE, F_REQUIRES, F_ENSURES, F_RUNTIME } FailKind;
typedef struct {
    FailKind kind;
    Hash f, clause, caller; /* caller 0 = top-level */
    int64_t *args;
    int nargs;
    bool has_result;
    int64_t result;
    char *msg;
} Failure;

/* One finished call: the time-travel record. */
typedef struct {
    int depth;
    Hash f;
    int64_t *args;
    int nargs;
    int64_t result;
    bool cached, in_contract;
} Event;
typedef VEC(Event) Events;

typedef struct { uint64_t calls, evaluated, hits; } Stats;

typedef struct {
    const Program *p;
    Cache *cache;
    bool memo, echo, tracing;
    Stats st;
    Events trace;
    Failure fail;
    HashVec stack;
    int contract_depth;
} Machine;

#define MAX_DEPTH 20000
void machine_init(Machine *m, const Program *p, Cache *c);
bool m_call(Machine *m, Hash f, const int64_t *args, int nargs, int64_t *out);
bool m_eval(Machine *m, Hash f, Hash e, const int64_t *args, bool has_res, int64_t res, int64_t *out);
bool binop_eval(int op, int64_t a, int64_t b, int64_t *out, char **err);
char *explain(const Program *p, const Failure *f);

/* ---------- static contract checking (verify.c) ---------- */

typedef enum { V_HELD, V_CEX, V_SKIP } VerdictKind;
typedef struct {
    VerdictKind k;
    int tried;
    int64_t *inputs;
    int nin;
    Failure fail;
    char *why;
} Verdict;
Verdict bounded_check(const Program *p, Cache *c, Hash f, int radius);

/* ---------- native code (llvm.c) ---------- */

char *emit_llvm(const Program *p, const char *entry, bool memo);
int build_native(const Program *p, const char *entry, const char *out, bool memo, bool keep_ll);

#endif
