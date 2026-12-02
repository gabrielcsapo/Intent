/* Text -> syntax tree.
 *
 *   fn NAME(p: Type, ...) -> Type
 *     uses effect, ...        (optional)
 *     requires EXPR           (any number)
 *     ensures EXPR            (any number; `result` names the return value)
 *   = EXPR
 *
 * `--` starts a comment. Forms that can be read two ways are rejected here:
 * chained comparisons, `and` mixed with `or` without parentheses, and the
 * symbols `/` and `%`, whose rounding differs between languages. */
#include "intent.h"
#include <ctype.h>
#include <setjmp.h>
#include <stdlib.h>
#include <string.h>

typedef enum { K_IDENT, K_INT, K_SYM, K_EOF } TokKind;
typedef struct { TokKind k; char *text; int64_t ival; int line, col; } Tok;
typedef VEC(Tok) Toks;

static const char *KEYWORDS[] = {"fn", "requires", "ensures", "uses", "if", "then", "else",
                                 "true", "false", "and", "or", "not", "result", NULL};

static bool is_keyword(const char *s) {
    for (int i = 0; KEYWORDS[i]; i++)
        if (!strcmp(KEYWORDS[i], s)) return true;
    return false;
}

typedef struct { Toks t; int pos; jmp_buf fail; char *err; } P;

static void perr(P *p, char *msg) {
    p->err = msg;
    longjmp(p->fail, 1);
}

static bool lex(const char *src, Toks *out, char **err) {
    static const char *two[] = {"->", "==", "!=", "<=", ">=", NULL};
    static const char *one = "+-*/%(),:=<>";
    int line = 1, col = 1;
    for (const char *s = src; *s;) {
        if (*s == '\n') { s++; line++; col = 1; continue; }
        if (isspace((unsigned char)*s)) { s++; col++; continue; }
        if (s[0] == '-' && s[1] == '-') { while (*s && *s != '\n') s++; continue; }
        Tok t = {.line = line, .col = col};
        const char *start = s;
        if (isdigit((unsigned char)*s)) {
            while (isdigit((unsigned char)*s)) s++;
            t.text = fmt("%.*s", (int)(s - start), start);
            char *end;
            long long v = strtoll(t.text, &end, 10);
            if (strlen(t.text) > 19 || (strlen(t.text) == 19 && strcmp(t.text, "9223372036854775807") > 0)) {
                *err = fmt("line %d:%d: number %s does not fit in Int", line, col, t.text);
                return false;
            }
            t.k = K_INT;
            t.ival = v;
        } else if (isalpha((unsigned char)*s) || *s == '_') {
            while (isalnum((unsigned char)*s) || *s == '_') s++;
            t.k = K_IDENT;
            t.text = fmt("%.*s", (int)(s - start), start);
        } else {
            t.k = K_SYM;
            for (int i = 0; two[i]; i++)
                if (!strncmp(s, two[i], 2)) { t.text = xstrdup(two[i]); s += 2; break; }
            if (!t.text) {
                if (!strchr(one, *s)) {
                    *err = fmt("line %d:%d: unexpected character `%c`", line, col, *s);
                    return false;
                }
                t.text = fmt("%c", *s);
                s++;
            }
        }
        col += (int)(s - start);
        PUSH(*out, t);
    }
    Tok eof = {.k = K_EOF, .text = "end of file", .line = line, .col = col};
    PUSH(*out, eof);
    return true;
}

static Tok *peek(P *p) { return &p->t.v[p->pos]; }
static char *here(P *p) { return fmt("line %d:%d", peek(p)->line, peek(p)->col); }
static void bump(P *p) { if (p->pos < p->t.n - 1) p->pos++; }
static bool is_sym(P *p, const char *s) { return peek(p)->k == K_SYM && !strcmp(peek(p)->text, s); }
static bool is_kw(P *p, const char *s) { return peek(p)->k == K_IDENT && !strcmp(peek(p)->text, s); }
static bool eat_sym(P *p, const char *s) { if (is_sym(p, s)) { bump(p); return true; } return false; }
static bool eat_kw(P *p, const char *s) { if (is_kw(p, s)) { bump(p); return true; } return false; }

static void expected(P *p, const char *what) {
    Tok *t = peek(p);
    perr(p, fmt("%s: expected %s, found %s%s%s", here(p), what, t->k == K_EOF ? "" : "`", t->text, t->k == K_EOF ? "" : "`"));
}
static void expect_sym(P *p, const char *s) { if (!eat_sym(p, s)) expected(p, fmt("`%s`", s)); }
static void expect_kw(P *p, const char *s) { if (!eat_kw(p, s)) expected(p, fmt("`%s`", s)); }

static char *ident(P *p) {
    Tok *t = peek(p);
    if (t->k != K_IDENT || is_keyword(t->text)) expected(p, "a name");
    bump(p);
    return t->text;
}

static Type ty(P *p) {
    char *at = here(p);
    char *n = ident(p);
    if (!strcmp(n, "Int")) return T_INT;
    if (!strcmp(n, "Bool")) return T_BOOL;
    perr(p, fmt("%s: unknown type `%s` (the prototype has Int and Bool)", at, n));
    return T_INT;
}

static Expr *mk(ExprKind k) { Expr *e = xmalloc(sizeof *e); e->k = k; return e; }
static Expr *bin(int op, Expr *a, Expr *b) { Expr *e = mk(E_BINARY); e->op = op; e->a = a; e->b = b; return e; }

static Expr *expr(P *p);

static Expr *primary(P *p) {
    Tok *t = peek(p);
    if (t->k == K_INT) { bump(p); Expr *e = mk(E_INT); e->ival = t->ival; return e; }
    if (t->k == K_IDENT && (!strcmp(t->text, "true") || !strcmp(t->text, "false"))) {
        bump(p);
        Expr *e = mk(E_BOOL);
        e->ival = !strcmp(t->text, "true");
        return e;
    }
    if (is_kw(p, "result")) { bump(p); return mk(E_RESULT); }
    if (t->k == K_IDENT && !is_keyword(t->text)) {
        bump(p);
        if (!eat_sym(p, "(")) { Expr *e = mk(E_VAR); e->name = t->text; return e; }
        VEC(Expr *) args = {0};
        if (!is_sym(p, ")")) {
            do PUSH(args, expr(p)); while (eat_sym(p, ","));
        }
        expect_sym(p, ")");
        int op = op_from_name(t->text);
        if (op >= 0) {
            if (args.n != 2) perr(p, fmt("%s: `%s` takes 2 arguments, got %d", here(p), t->text, args.n));
            return bin(op, args.v[0], args.v[1]);
        }
        Expr *e = mk(E_CALL);
        e->name = t->text;
        e->args = args.v;
        e->nargs = args.n;
        return e;
    }
    if (eat_sym(p, "(")) {
        Expr *e = expr(p);
        expect_sym(p, ")");
        return e;
    }
    expected(p, "an expression");
    return NULL;
}

static Expr *unary(P *p) {
    if (eat_sym(p, "-")) { Expr *e = mk(E_UNARY); e->op = U_NEG; e->a = unary(p); return e; }
    if (eat_kw(p, "not")) { Expr *e = mk(E_UNARY); e->op = U_NOT; e->a = unary(p); return e; }
    return primary(p);
}

static Expr *mul(P *p) {
    Expr *l = unary(p);
    for (;;) {
        if (is_sym(p, "/") || is_sym(p, "%")) {
            bool div = is_sym(p, "/");
            perr(p, fmt("%s: `%s` can be read two ways for negative numbers (-7 / 2 is -4 in Python and -3 in C); "
                        "write `%s(a, b)` or `%s(a, b)`",
                        here(p), div ? "/" : "%", div ? "floor_div" : "floor_mod", div ? "trunc_div" : "trunc_rem"));
        }
        if (!eat_sym(p, "*")) return l;
        l = bin(OP_MUL, l, unary(p));
    }
}

static Expr *add(P *p) {
    Expr *l = mul(p);
    for (;;) {
        if (eat_sym(p, "+")) l = bin(OP_ADD, l, mul(p));
        else if (eat_sym(p, "-")) l = bin(OP_SUB, l, mul(p));
        else return l;
    }
}

static int cmp_op(P *p) {
    static const char *s[] = {"==", "!=", "<", "<=", ">", ">="};
    static const int ops[] = {OP_EQ, OP_NE, OP_LT, OP_LE, OP_GT, OP_GE};
    for (int i = 0; i < 6; i++)
        if (is_sym(p, s[i])) return ops[i];
    return -1;
}

static Expr *cmp(P *p) {
    Expr *l = add(p);
    int op = cmp_op(p);
    if (op < 0) return l;
    bump(p);
    Expr *r = add(p);
    if (cmp_op(p) >= 0) perr(p, fmt("%s: chained comparisons can be read two ways; write `a < b and b < c`", here(p)));
    return bin(op, l, r);
}

/* Also reports whether a bare (unparenthesized) `and` was used. */
static Expr *and_(P *p, bool *bare) {
    Expr *l = cmp(p);
    *bare = false;
    while (eat_kw(p, "and")) { *bare = true; l = bin(OP_AND, l, cmp(p)); }
    return l;
}

static Expr *or_(P *p) {
    char *at = here(p);
    bool bare, any_bare;
    Expr *l = and_(p, &bare);
    any_bare = bare;
    bool saw_or = false;
    while (eat_kw(p, "or")) {
        saw_or = true;
        Expr *r = and_(p, &bare);
        any_bare |= bare;
        l = bin(OP_OR, l, r);
    }
    if (saw_or && any_bare)
        perr(p, fmt("%s: `and` mixed with `or` without parentheses can be read two ways; "
                    "write `(a and b) or c` or `a and (b or c)`", at));
    return l;
}

static Expr *expr(P *p) {
    if (eat_kw(p, "if")) {
        Expr *e = mk(E_IF);
        e->a = expr(p);
        expect_kw(p, "then");
        e->b = expr(p);
        expect_kw(p, "else");
        e->c = expr(p);
        return e;
    }
    return or_(p);
}

static FnDef fndef(P *p) {
    FnDef d = {0};
    expect_kw(p, "fn");
    d.name = ident(p);
    expect_sym(p, "(");
    VEC(char *) pn = {0};
    VEC(Type) pt = {0};
    if (!is_sym(p, ")")) {
        do {
            PUSH(pn, ident(p));
            expect_sym(p, ":");
            PUSH(pt, ty(p));
        } while (eat_sym(p, ","));
    }
    expect_sym(p, ")");
    expect_sym(p, "->");
    d.ret = ty(p);
    d.pnames = pn.v;
    d.ptypes = pt.v;
    d.np = pn.n;
    VEC(char *) eff = {0};
    if (eat_kw(p, "uses")) {
        do PUSH(eff, ident(p)); while (eat_sym(p, ","));
    }
    d.effects = eff.v;
    d.neff = eff.n;
    VEC(Expr *) req = {0}, ens = {0};
    for (;;) {
        if (eat_kw(p, "requires")) PUSH(req, expr(p));
        else if (eat_kw(p, "ensures")) PUSH(ens, expr(p));
        else break;
    }
    d.req = req.v; d.nreq = req.n;
    d.ens = ens.v; d.nens = ens.n;
    expect_sym(p, "=");
    d.body = expr(p);
    return d;
}

bool parse_program(const char *src, Defs *out, char **err) {
    P *p = xmalloc(sizeof *p); /* on the heap, so it survives longjmp intact */
    if (!lex(src, &p->t, err)) return false;
    if (setjmp(p->fail)) { *err = p->err; return false; }
    while (peek(p)->k != K_EOF) PUSH(*out, fndef(p));
    return true;
}
