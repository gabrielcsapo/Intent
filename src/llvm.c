/* Native code: graph -> LLVM IR text -> clang.
 *
 * No LLVM library is linked; the IR is written as text, so the only tools
 * needed are clang and LLVM themselves. Every Intent guarantee survives
 * compilation: overflow and division are checked, contracts become checks,
 * and pure functions keep their shared work through the runtime cache, keyed
 * by the same content hash the interpreter uses.
 *
 * Where this goes next: once the prover discharges a clause, its check is
 * emitted as `llvm.assume` instead of a branch, so a proven fact stops costing
 * time and starts helping the optimizer. */
#include "intent.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    const Program *p;
    Buf *globals;
    int *gcount;
    Buf out;
    int tmp, lbl;
    char *cur;
    Hash f;
    const FnNode *fn;
    const char *name;
    char *names_g;   /* "n,k" for failure reports */
    const char *res; /* operand bound to `result` */
} G;

static const char *llty(Type t) { return t == T_BOOL ? "i1" : "i64"; }

static char *tmp(G *g) { return fmt("%%t%d", ++g->tmp); }
static char *label(G *g, const char *base) { return fmt("%s%d", base, ++g->lbl); }
static void block(G *g, char *l) { bprintf(&g->out, "%s:\n", l); g->cur = l; }

static char *str_global(G *g, const char *text) {
    Buf b = {0};
    size_t n = strlen(text);
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)text[i];
        if (c >= 0x20 && c < 0x7f && c != '"' && c != '\\') bprintf(&b, "%c", c);
        else bprintf(&b, "\\%02X", c);
    }
    char *name = fmt("@s%d", (*g->gcount)++);
    bprintf(g->globals, "%s = private unnamed_addr constant [%zu x i8] c\"%s\\00\"\n", name, n + 1, bdone(&b));
    return name;
}

/* printf-safe: the runtime uses the message as a format string */
static char *esc_pct(const char *s) {
    Buf b = {0};
    for (; *s; s++) bput(&b, *s == '%' ? "%%" : (char[]){*s, 0});
    return bdone(&b);
}

static void fail(G *g, const char *fmt_msg, const char *res, const char *a, const char *b) {
    char *msg = str_global(g, fmt_msg);
    bprintf(&g->out, "  call void @intent_fail(ptr %s, ptr %s, ptr %%argv, i32 %d, i32 %d, i64 %s, i64 %s, i64 %s)\n  unreachable\n",
            msg, g->names_g, g->fn->np, res ? 1 : 0, res ? res : "0", a ? a : "0", b ? b : "0");
}

static Type type_of(G *g, Hash e) {
    Node *n = store_get(g->p->store, e);
    switch (n->k) {
    case N_INT: return T_INT;
    case N_BOOL: return T_BOOL;
    case N_PARAM: return g->fn->ptypes[n->ival];
    case N_RESULT: return g->fn->ret;
    case N_UNARY: return n->op == U_NEG ? T_INT : T_BOOL;
    case N_BINARY: return (op_is_cmp(n->op) || n->op == OP_AND || n->op == OP_OR) ? T_BOOL : T_INT;
    case N_IF: return type_of(g, n->b);
    case N_CALL:
        if (n->ck == C_PRINT) return T_INT;
        return n->ck == C_RECUR ? g->fn->ret : prog_fn_node(g->p, n->callee)->ret;
    default: abort();
    }
}

static char *gen(G *g, Hash e);

/* Checked add/sub/mul via LLVM's overflow intrinsics. */
static char *checked(G *g, const char *intr, const char *sym, char *a, char *b) {
    char *pair = tmp(g), *v = tmp(g), *o = tmp(g);
    bprintf(&g->out, "  %s = call {i64, i1} @llvm.%s.with.overflow.i64(i64 %s, i64 %s)\n", pair, intr, a, b);
    bprintf(&g->out, "  %s = extractvalue {i64, i1} %s, 0\n  %s = extractvalue {i64, i1} %s, 1\n", v, pair, o, pair);
    char *bad = label(g, "overflow"), *ok = label(g, "ok");
    bprintf(&g->out, "  br i1 %s, label %%%s, label %%%s\n", o, bad, ok);
    block(g, bad);
    fail(g, fmt("runtime error in `%s`: overflow: %%lld %s %%lld does not fit in Int", g->name, sym), NULL, a, b);
    block(g, ok);
    return v;
}

static char *division(G *g, int op, char *a, char *b) {
    const char *nm = op_symbol(op);
    char *z = tmp(g), *zero = label(g, "divzero"), *nz = label(g, "nonzero");
    bprintf(&g->out, "  %s = icmp eq i64 %s, 0\n  br i1 %s, label %%%s, label %%%s\n", z, b, z, zero, nz);
    block(g, zero);
    fail(g, fmt("runtime error in `%s`: division by zero: %s(%%lld, %%lld)", g->name, nm), NULL, a, b);
    block(g, nz);
    char *m1 = tmp(g), *m2 = tmp(g), *m = tmp(g), *bad = label(g, "overflow"), *ok = label(g, "ok");
    bprintf(&g->out, "  %s = icmp eq i64 %s, -9223372036854775808\n  %s = icmp eq i64 %s, -1\n  %s = and i1 %s, %s\n",
            m1, a, m2, b, m, m1, m2);
    bprintf(&g->out, "  br i1 %s, label %%%s, label %%%s\n", m, bad, ok);
    block(g, bad);
    fail(g, fmt("runtime error in `%s`: overflow: %s(%%lld, %%lld) does not fit in Int", g->name, nm), NULL, a, b);
    block(g, ok);
    char *q = tmp(g), *r = tmp(g);
    bprintf(&g->out, "  %s = sdiv i64 %s, %s\n  %s = srem i64 %s, %s\n", q, a, b, r, a, b);
    if (op == OP_TRUNC_DIV) return q;
    if (op == OP_TRUNC_REM) return r;
    /* floor: adjust when the remainder is nonzero and signs differ */
    char *rnz = tmp(g), *sa = tmp(g), *sb = tmp(g), *diff = tmp(g), *adj = tmp(g);
    const char *lhs_sign = op == OP_FLOOR_DIV ? a : r;
    bprintf(&g->out, "  %s = icmp ne i64 %s, 0\n  %s = icmp slt i64 %s, 0\n  %s = icmp slt i64 %s, 0\n", rnz, r, sa, lhs_sign, sb, b);
    bprintf(&g->out, "  %s = xor i1 %s, %s\n  %s = and i1 %s, %s\n", diff, sa, sb, adj, rnz, diff);
    char *out = tmp(g);
    if (op == OP_FLOOR_DIV) {
        char *d = tmp(g);
        bprintf(&g->out, "  %s = zext i1 %s to i64\n  %s = sub i64 %s, %s\n", d, adj, out, q, d);
    } else {
        char *d = tmp(g);
        bprintf(&g->out, "  %s = select i1 %s, i64 %s, i64 0\n  %s = add i64 %s, %s\n", d, adj, b, out, r, d);
    }
    return out;
}

static char *gen(G *g, Hash e) {
    Node *n = store_get(g->p->store, e);
    switch (n->k) {
    case N_INT: return fmt("%lld", (long long)n->ival);
    case N_BOOL: return xstrdup(n->ival ? "true" : "false");
    case N_PARAM: return fmt("%%a%lld", (long long)n->ival);
    case N_RESULT: return xstrdup(g->res);
    case N_UNARY: {
        char *a = gen(g, n->a);
        if (n->op == U_NEG) return checked(g, "ssub", "-", "0", a);
        char *t = tmp(g);
        bprintf(&g->out, "  %s = xor i1 %s, true\n", t, a);
        return t;
    }
    case N_BINARY: {
        if (n->op == OP_AND || n->op == OP_OR) {
            bool and = n->op == OP_AND;
            char *l = gen(g, n->a);
            char *from = g->cur, *rhs = label(g, "rhs"), *join = label(g, "join");
            bprintf(&g->out, "  br i1 %s, label %%%s, label %%%s\n", l, and ? rhs : join, and ? join : rhs);
            block(g, rhs);
            char *r = gen(g, n->b);
            char *rend = g->cur;
            bprintf(&g->out, "  br label %%%s\n", join);
            block(g, join);
            char *t = tmp(g);
            bprintf(&g->out, "  %s = phi i1 [ %s, %%%s ], [ %s, %%%s ]\n", t, and ? "false" : "true", from, r, rend);
            return t;
        }
        char *a = gen(g, n->a), *b = gen(g, n->b);
        switch (n->op) {
        case OP_ADD: return checked(g, "sadd", "+", a, b);
        case OP_SUB: return checked(g, "ssub", "-", a, b);
        case OP_MUL: return checked(g, "smul", "*", a, b);
        case OP_FLOOR_DIV: case OP_TRUNC_DIV: case OP_FLOOR_MOD: case OP_TRUNC_REM: return division(g, n->op, a, b);
        default: {
            static const char *pred[] = {[OP_EQ] = "eq", [OP_NE] = "ne", [OP_LT] = "slt", [OP_LE] = "sle", [OP_GT] = "sgt", [OP_GE] = "sge"};
            char *t = tmp(g);
            bprintf(&g->out, "  %s = icmp %s %s %s, %s\n", t, pred[n->op], llty(type_of(g, n->a)), a, b);
            return t;
        }
        }
    }
    case N_IF: {
        char *c = gen(g, n->a);
        char *th = label(g, "then"), *el = label(g, "else"), *join = label(g, "join");
        bprintf(&g->out, "  br i1 %s, label %%%s, label %%%s\n", c, th, el);
        block(g, th);
        char *tv = gen(g, n->b), *tend = g->cur;
        bprintf(&g->out, "  br label %%%s\n", join);
        block(g, el);
        char *ev = gen(g, n->c), *eend = g->cur;
        bprintf(&g->out, "  br label %%%s\n", join);
        block(g, join);
        char *t = tmp(g);
        bprintf(&g->out, "  %s = phi %s [ %s, %%%s ], [ %s, %%%s ]\n", t, llty(type_of(g, e)), tv, tend, ev, eend);
        return t;
    }
    case N_CALL: {
        char **vals = xmalloc(sizeof(char *) * (size_t)(n->nargs + 1));
        for (int i = 0; i < n->nargs; i++) vals[i] = gen(g, n->args[i]);
        if (n->ck == C_PRINT) {
            bprintf(&g->out, "  call void @intent_print(i64 %s)\n", vals[0]);
            return vals[0];
        }
        Hash target = n->ck == C_RECUR ? g->f : n->callee;
        const FnNode *tf = prog_fn_node(g->p, target);
        char *t = tmp(g);
        bprintf(&g->out, "  %s = call %s @\"intent.%s\"(", t, llty(tf->ret), n->ck == C_RECUR ? g->name : prog_name_of(g->p, target));
        for (int i = 0; i < n->nargs; i++) bprintf(&g->out, "%s%s %s", i ? ", " : "", llty(tf->ptypes[i]), vals[i]);
        bput(&g->out, ")\n");
        return t;
    }
    default: abort();
    }
}

static void gen_fn(const Program *p, const Label *l, bool memo, Buf *globals, int *gcount, Buf *mod) {
    G g = {.p = p, .globals = globals, .gcount = gcount, .f = l->h, .fn = prog_fn_node(p, l->h), .name = l->name};
    const FnNode *fn = g.fn;
    Buf names = {0};
    for (int i = 0; i < fn->np; i++) bprintf(&names, "%s%s", i ? "," : "", l->pnames[i]);
    g.names_g = str_global(&g, bdone(&names));
    bool cached = memo && fn->neff == 0 && fn->np <= 4;
    int slots = fn->np ? fn->np : 1;

    bprintf(&g.out, "\n; %s = %s\ndefine %s @\"intent.%s\"(", l->name, short_hash(l->h), llty(fn->ret), l->name);
    for (int i = 0; i < fn->np; i++) bprintf(&g.out, "%s%s %%a%d", i ? ", " : "", llty(fn->ptypes[i]), i);
    bput(&g.out, ") {\nentry:\n");
    g.cur = "entry";
    bprintf(&g.out, "  %%argv = alloca [%d x i64]\n", slots);
    for (int i = 0; i < fn->np; i++) {
        char *slot = tmp(&g), *v = fmt("%%a%d", i);
        if (fn->ptypes[i] == T_BOOL) { char *z = tmp(&g); bprintf(&g.out, "  %s = zext i1 %s to i64\n", z, v); v = z; }
        bprintf(&g.out, "  %s = getelementptr [%d x i64], ptr %%argv, i64 0, i64 %d\n  store i64 %s, ptr %s\n", slot, slots, i, v, slot);
    }
    if (cached) {
        char *hit = tmp(&g), *yes = label(&g, "cached"), *no = label(&g, "run");
        bput(&g.out, "  %slot = alloca i64\n");
        bprintf(&g.out, "  %s = call zeroext i1 @intent_memo_get(i64 %llu, ptr %%argv, i32 %d, ptr %%slot)\n",
                hit, (unsigned long long)l->h, fn->np);
        bprintf(&g.out, "  br i1 %s, label %%%s, label %%%s\n", hit, yes, no);
        block(&g, yes);
        char *v = tmp(&g);
        bprintf(&g.out, "  %s = load i64, ptr %%slot\n", v);
        if (fn->ret == T_BOOL) { char *t = tmp(&g); bprintf(&g.out, "  %s = trunc i64 %s to i1\n", t, v); v = t; }
        bprintf(&g.out, "  ret %s %s\n", llty(fn->ret), v);
        block(&g, no);
    }
    char *c0 = tmp(&g), *c1 = tmp(&g);
    bprintf(&g.out, "  %s = load i64, ptr @intent_evals\n  %s = add i64 %s, 1\n  store i64 %s, ptr @intent_evals\n", c0, c1, c0, c1);

    for (int i = 0; i < fn->nreq; i++) {
        char *c = gen(&g, fn->req[i]);
        char *bad = label(&g, "requires_failed"), *ok = label(&g, "requires_ok");
        bprintf(&g.out, "  br i1 %s, label %%%s, label %%%s\n", c, ok, bad);
        block(&g, bad);
        fail(&g, esc_pct(fmt("requires failed: `%s` was called with an input it does not accept\n  clause:  %s", l->name,
                             print_expr(p, l->h, fn->req[i], NULL, false, 0))), NULL, NULL, NULL);
        block(&g, ok);
    }
    char *r = gen(&g, fn->body);
    g.res = r;
    char *rz = r;
    if (fn->ret == T_BOOL) { rz = tmp(&g); bprintf(&g.out, "  %s = zext i1 %s to i64\n", rz, r); }
    for (int i = 0; i < fn->nens; i++) {
        char *c = gen(&g, fn->ens[i]);
        char *bad = label(&g, "ensures_failed"), *ok = label(&g, "ensures_ok");
        bprintf(&g.out, "  br i1 %s, label %%%s, label %%%s\n", c, ok, bad);
        block(&g, bad);
        fail(&g, esc_pct(fmt("ensures failed: `%s` broke its own promise\n  clause:  %s", l->name,
                             print_expr(p, l->h, fn->ens[i], NULL, false, 0))), rz, NULL, NULL);
        block(&g, ok);
    }
    if (cached)
        bprintf(&g.out, "  call void @intent_memo_put(i64 %llu, ptr %%argv, i32 %d, i64 %s)\n", (unsigned long long)l->h, fn->np, rz);
    bprintf(&g.out, "  ret %s %s\n}\n", llty(fn->ret), r);
    bput(mod, bdone(&g.out));
}

char *emit_llvm(const Program *p, const char *entry, bool memo) {
    Buf globals = {0}, fns = {0};
    int gcount = 0;
    for (int i = 0; i < p->labels.n; i++) gen_fn(p, &p->labels.v[i], memo, &globals, &gcount, &fns);

    Hash eh = prog_fn(p, entry);
    const FnNode *ef = prog_fn_node(p, eh);
    G g = {.p = p, .globals = &globals, .gcount = &gcount};
    Buf usage = {0};
    bprintf(&usage, "usage: %s", entry);
    for (int i = 0; i < ef->np; i++) bprintf(&usage, " <%s: %s>", prog_param_names(p, eh)[i], type_name(ef->ptypes[i]));
    char *usage_g = str_global(&g, bdone(&usage));

    Buf m = {0};
    bput(&m, "; Generated by the Intent prototype. Every function below is one function node of the graph.\n\n");
    bput(&m, bdone(&globals));
    bput(&m, "\n@intent_evals = external global i64\n"
             "declare {i64, i1} @llvm.sadd.with.overflow.i64(i64, i64)\n"
             "declare {i64, i1} @llvm.ssub.with.overflow.i64(i64, i64)\n"
             "declare {i64, i1} @llvm.smul.with.overflow.i64(i64, i64)\n"
             "declare void @intent_fail(ptr, ptr, ptr, i32, i32, i64, i64, i64) noreturn\n"
             "declare void @intent_usage(ptr) noreturn\n"
             "declare void @intent_print(i64)\n"
             "declare zeroext i1 @intent_memo_get(i64, ptr, i32, ptr)\n"
             "declare void @intent_memo_put(i64, ptr, i32, i64)\n"
             "declare i64 @intent_arg_int(ptr, i32, i32)\n"
             "declare zeroext i1 @intent_arg_bool(ptr, i32, i32)\n"
             "declare void @intent_start()\n"
             "declare void @intent_finish(i64, i32)\n");
    bput(&m, bdone(&fns));
    bprintf(&m, "\ndefine i32 @main(i32 %%argc, ptr %%argv) {\nentry:\n"
                "  %%ok = icmp eq i32 %%argc, %d\n  br i1 %%ok, label %%go, label %%usage\n"
                "usage:\n  call void @intent_usage(ptr %s)\n  unreachable\ngo:\n",
            ef->np + 1, usage_g);
    for (int i = 0; i < ef->np; i++)
        bprintf(&m, "  %%a%d = call %s @intent_arg_%s(ptr %%argv, i32 %%argc, i32 %d)\n", i,
                ef->ptypes[i] == T_BOOL ? "zeroext i1" : "i64", ef->ptypes[i] == T_BOOL ? "bool" : "int", i + 1);
    bput(&m, "  call void @intent_start()\n");
    bprintf(&m, "  %%r = call %s @\"intent.%s\"(", llty(ef->ret), entry);
    for (int i = 0; i < ef->np; i++) bprintf(&m, "%s%s %%a%d", i ? ", " : "", llty(ef->ptypes[i]), i);
    bput(&m, ")\n");
    if (ef->ret == T_BOOL) bput(&m, "  %rz = zext i1 %r to i64\n  call void @intent_finish(i64 %rz, i32 1)\n");
    else bput(&m, "  call void @intent_finish(i64 %r, i32 0)\n");
    bput(&m, "  ret i32 0\n}\n");
    return bdone(&m);
}

extern const char *g_argv0;

static char *find_runtime(void) {
    const char *env = getenv("INTENT_RUNTIME");
    if (env && access(env, R_OK) == 0) return xstrdup(env);
    char *dir = xstrdup(g_argv0 ? g_argv0 : ".");
    char *slash = strrchr(dir, '/');
    if (slash) *slash = 0; else dir = xstrdup(".");
    const char *tries[] = {"%s/runtime/intent_rt.c", "%s/../runtime/intent_rt.c", NULL};
    for (int i = 0; tries[i]; i++) {
        char *pth = fmt(tries[i], dir);
        if (access(pth, R_OK) == 0) return pth;
    }
    if (access("runtime/intent_rt.c", R_OK) == 0) return xstrdup("runtime/intent_rt.c");
    return NULL;
}

int build_native(const Program *p, const char *entry, const char *out, bool memo, bool keep_ll) {
    char *rt = find_runtime();
    if (!rt) { fprintf(stderr, "can't find runtime/intent_rt.c (set INTENT_RUNTIME)\n"); return 1; }
    char *ll = fmt("%s.ll", out);
    FILE *f = fopen(ll, "w");
    if (!f) { perror(ll); return 1; }
    fputs(emit_llvm(p, entry, memo), f);
    fclose(f);
    char *cmd = fmt("clang -O2 -w -o '%s' '%s' '%s'", out, ll, rt);
    int rc = system(cmd);
    if (!keep_ll) remove(ll);
    if (rc != 0) { fprintf(stderr, "clang failed: %s\n", cmd); return 1; }
    return 0;
}
