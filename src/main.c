/* Intent prototype command line.
 *
 *   intent demo                               guided tour of every idea
 *   intent run <file> <fn> [args] [--no-memo] [--trace]
 *   intent check <file>                       static checks + bounded contract check
 *   intent fmt <file>                         print the canonical text
 *   intent graph <file> <fn> [--dot]          show the node graph
 *   intent build <file> <fn> [-o out] [--no-memo] [--emit-ll]
 *                                             compile to native code through LLVM */
#include "intent.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

const char *g_argv0;
static int g_argc;
static char **g_argv;

static double now_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

static char *time_str(double us) {
    if (us < 1000) return fmt("%.1f us", us);
    if (us < 1e6) return fmt("%.2f ms", us / 1000);
    return fmt("%.2f s", us / 1e6);
}

static void print_errors(StrVec *e) {
    for (int i = 0; i < e->n; i++) fprintf(stderr, "error: %s\n", e->v[i]);
}

static bool load_file(const char *path, Program *p) {
    char *src = read_file(path);
    if (!src) { fprintf(stderr, "can't read %s\n", path); return false; }
    StrVec errs = {0};
    if (!program_load(src, p, &errs)) { print_errors(&errs); return false; }
    return true;
}

static bool has_flag(const char *f) {
    for (int i = 1; i < g_argc; i++)
        if (!strcmp(g_argv[i], f)) return true;
    return false;
}

static char *args_str(const Program *p, Hash f, const int64_t *a, int n) {
    const FnNode *fn = prog_fn_node(p, f);
    Buf b = {0};
    for (int i = 0; i < n; i++) bprintf(&b, "%s%s", i ? ", " : "", value_str(fn->ptypes[i], a[i]));
    return bdone(&b);
}

static void print_trace(const Program *p, const Events *t) {
    for (int i = 0; i < t->n; i++) {
        const Event *e = &t->v[i];
        const char *note = e->in_contract ? (e->cached ? "   (contract check, from cache)" : "   (contract check)")
                                          : (e->cached ? "   (from cache)" : "");
        printf("    step %-3d %*s%s(%s) = %s%s\n", i + 1, 2 * e->depth, "", prog_name_of(p, e->f),
               args_str(p, e->f, e->args, e->nargs), value_str(prog_fn_node(p, e->f)->ret, e->result), note);
    }
}

/* Returns true when a counterexample was found. */
static bool report_verdict(const Program *p, const char *name, Verdict v) {
    if (v.k == V_HELD) {
        printf("  ok    %-14s held for all %d inputs tried (bounded check, not a proof)\n", name, v.tried);
        return false;
    }
    if (v.k == V_SKIP) {
        printf("  skip  %-14s %s\n", name, v.why);
        return false;
    }
    printf("  FAIL  %-14s counterexample: %s(%s)\n", name, name, args_str(p, prog_fn(p, name), v.inputs, v.nin));
    printf("%s\n", indent(explain(p, &v.fail), "          "));
    return true;
}

static bool parse_value(const char *s, Type t, int64_t *out) {
    if (t == T_BOOL) {
        if (!strcmp(s, "true")) { *out = 1; return true; }
        if (!strcmp(s, "false")) { *out = 0; return true; }
        return false;
    }
    char *end;
    *out = strtoll(s, &end, 10);
    return *s && !*end;
}

/* ---------- commands ---------- */

static int cmd_run(const char *path, const char *name, char **raw, int nraw) {
    Program p;
    if (!load_file(path, &p)) return 1;
    Hash f = prog_fn(&p, name);
    if (!f) { fprintf(stderr, "no function named `%s`\n", name); return 1; }
    const FnNode *fn = prog_fn_node(&p, f);
    if (nraw != fn->np) { fprintf(stderr, "`%s` takes %d argument(s), got %d\n", name, fn->np, nraw); return 1; }
    int64_t args[16];
    for (int i = 0; i < nraw; i++)
        if (!parse_value(raw[i], fn->ptypes[i], &args[i])) { fprintf(stderr, "`%s` is not a valid %s\n", raw[i], type_name(fn->ptypes[i])); return 1; }
    Machine m;
    machine_init(&m, &p, cache_new());
    m.memo = !has_flag("--no-memo");
    m.tracing = has_flag("--trace");
    m.echo = true;
    double t0 = now_us();
    int64_t r;
    bool ok = m_call(&m, f, args, nraw, &r);
    double dt = now_us() - t0;
    if (m.tracing) print_trace(&p, &m.trace);
    if (!ok) { fprintf(stderr, "%s\n", explain(&p, &m.fail)); return 1; }
    printf("%s\n", value_str(fn->ret, r));
    fflush(stdout);
    fprintf(stderr, "  %llu body evaluations, %llu calls, %llu answered from cache, %s\n", (unsigned long long)m.st.evaluated,
            (unsigned long long)m.st.calls, (unsigned long long)m.st.hits, time_str(dt));
    return 0;
}

static int cmd_check(const char *path) {
    Program p;
    if (!load_file(path, &p)) return 1;
    printf("static checks passed (types, effects, call graph, no ambiguous forms)\n");
    for (int i = 0; i < p.warnings.n; i++) printf("  warn  %s\n", p.warnings.v[i]);
    Cache *c = cache_new();
    bool failed = false;
    for (int i = 0; i < p.defs.n; i++) {
        const char *name = p.defs.v[i].name;
        failed |= report_verdict(&p, name, bounded_check(&p, c, prog_fn(&p, name), 12));
    }
    return failed;
}

static int cmd_build(const char *path, const char *name) {
    Program p;
    if (!load_file(path, &p)) return 1;
    if (!prog_fn(&p, name)) { fprintf(stderr, "no function named `%s`\n", name); return 1; }
    bool memo = !has_flag("--no-memo");
    if (has_flag("--emit-ll")) { fputs(emit_llvm(&p, name, memo), stdout); return 0; }
    const char *out = name;
    for (int i = 1; i + 1 < g_argc; i++)
        if (!strcmp(g_argv[i], "-o")) out = g_argv[i + 1];
    int rc = build_native(&p, name, out, memo, false);
    if (!rc) fprintf(stderr, "built %s (run: %s <args>)\n", out, out);
    return rc;
}

/* ---------- demo ---------- */

static char *example(const char *file) {
    char *dir = xstrdup(g_argv0);
    char *slash = strrchr(dir, '/');
    if (slash) *slash = 0; else dir = ".";
    const char *tries[] = {"examples/%s", "%s/examples/%s", "%s/../examples/%s"};
    for (int i = 0; i < 3; i++) {
        char *path = i == 0 ? fmt(tries[0], file) : fmt(tries[i], dir, file);
        char *src = read_file(path);
        if (src) return src;
    }
    fprintf(stderr, "can't find examples/%s; run the demo from the intent folder\n", file);
    exit(1);
}

static Program must(const char *src) {
    Program p;
    StrVec errs = {0};
    if (!program_load(src, &p, &errs)) { print_errors(&errs); fprintf(stderr, "in demo source:\n%s\n", src); exit(1); }
    return p;
}

static void section(int n, const char *title) { printf("\n=== %d. %s ===\n\n", n, title); }

static void summarize(const Program *p, const Events *t, char **computed, char **reused) {
    StrVec names = {0};
    VEC(int) ev = {0}, ca = {0};
    for (int i = 0; i < t->n; i++) {
        const char *nm = prog_name_of(p, t->v[i].f);
        int k = 0;
        while (k < names.n && strcmp(names.v[k], nm)) k++;
        if (k == names.n) { PUSH(names, (char *)nm); PUSH(ev, 0); PUSH(ca, 0); }
        if (t->v[i].cached) ca.v[k]++; else ev.v[k]++;
    }
    Buf a = {0}, b = {0};
    for (int k = 0; k < names.n; k++) {
        if (ev.v[k]) bprintf(&a, "%s%s x%d", a.n ? ", " : "", names.v[k], ev.v[k]);
        if (ca.v[k]) bprintf(&b, "%s%s x%d", b.n ? ", " : "", names.v[k], ca.v[k]);
    }
    *computed = a.n ? bdone(&a) : "nothing";
    *reused = b.n ? bdone(&b) : "nothing";
}

static void run_totals(const Program *p, Cache *c, Events *trace) {
    static const int64_t qty[] = {3, 12, 150};
    Machine m;
    machine_init(&m, p, c);
    m.tracing = true;
    printf("  ");
    for (int i = 0; i < 3; i++) {
        int64_t r;
        m_call(&m, prog_fn(p, "total"), &qty[i], 1, &r);
        printf("%stotal(%lld) = %lld", i ? ",  " : "", (long long)qty[i], (long long)r);
    }
    printf("\n");
    *trace = m.trace;
}

static char *capture(const char *cmd) {
    FILE *f = popen(cmd, "r");
    if (!f) return xstrdup("(could not run)");
    Buf b = {0};
    char line[512];
    while (fgets(line, sizeof line, f)) bput(&b, line);
    pclose(f);
    if (b.n && b.s[b.n - 1] == '\n') b.s[--b.n] = 0;
    return bdone(&b);
}

static void demo(void) {
    printf("Intent prototype: a guided tour of the core ideas.\n");

    /* 1 ------------------------------------------------------------- */
    section(1, "The program is a graph, not text");
    char *fib_src = example("fib.intent");
    Program fib = must(fib_src);
    Hash fh = prog_fn(&fib, "fib");
    printf("examples/fib.intent:\n\n%s\n", fib_src);
    printf("Lowering asked for %zu nodes. The store holds %zu unique nodes, because equal\n"
           "subexpressions are the same node (hash-consing). The full graph of `fib`:\n\n",
           fib.store->requested, fib.store->count);
    printf("%s", describe_graph(&fib, "fib"));
    printf("\n(`intent graph examples/fib.intent fib --dot | dot -Tsvg` draws it.)\n");
    Program renamed = must("fn fibonacci(k: Int) -> Int\n    requires k >= 0        -- other names, other layout\n"
                           "    ensures result >= 0\n  = if (k < 2) then k else (fibonacci(k - 1) + fibonacci(k - 2))");
    printf("\nNames and layout are labels, not part of the hash:\n");
    printf("  fib(n)        %s\n", short_hash(fh));
    printf("  fibonacci(k)  %s   same node\n", short_hash(prog_fn(&renamed, "fibonacci")));

    /* 2 ------------------------------------------------------------- */
    section(2, "Ambiguity: one meaning, one form");
    printf("Equivalent spellings become the same node, so two models writing the same\n"
           "logic get the same hash. `fmt` still gives back the operand order you wrote:\n"
           "the hash ignores it, so it never has to move your code around.\n\n");
    static const char *pairs[][3] = {
        {"Bool", "x > 0", "0 < x"},
        {"Bool", "x > 0", "not (x <= 0)"},
        {"Bool", "x < y", "y > x"},
        {"Int", "x + 1", "1 + x"},
        {"Int", "x * y", "y * x"},
        {"Int", "x + 3", "x - -3"},
        {"Int", "x", "-(-x)"},
        {"Int", "x", "x * 1"},
        {"Bool", "y != 0 and floor_div(x, y) > 1", "floor_div(x, y) > 1 and y != 0"},
    };
    for (size_t i = 0; i < sizeof pairs / sizeof pairs[0]; i++) {
        Program a = must(fmt("fn f(x: Int, y: Int) -> %s = %s", pairs[i][0], pairs[i][1]));
        Program b = must(fmt("fn f(x: Int, y: Int) -> %s = %s", pairs[i][0], pairs[i][2]));
        Hash ha = prog_fn(&a, "f"), hb = prog_fn(&b, "f");
        printf("  %-32s %-32s %s\n", pairs[i][1], pairs[i][2],
               ha == hb ? "same node" : "different: the left side of `and` guards the right, so order is kept");
    }
    Program swapped = must("fn fib(n: Int) -> Int requires n >= 0 ensures result >= 0 = if n < 2 then n else fib(n - 2) + fib(n - 1)");
    printf("  %-65s %s\n", "fib written as fib(n - 2) + fib(n - 1)",
           prog_fn(&swapped, "fib") == fh ? "same node as section 1" : "different");

    printf("\nForms that can be read two ways are rejected, with the fix:\n\n");
    static const char *bad[] = {
        "fn f(a: Bool, b: Bool, c: Bool) -> Bool = a and b or c",
        "fn half(x: Int) -> Int = x / 2",
        "fn in_range(x: Int) -> Bool = 0 < x < 10",
        "fn is_set(flags: Int) -> Bool = if flags then true else false",
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        Program p;
        StrVec errs = {0};
        program_load(bad[i], &p, &errs);
        printf("  %s\n    rejected: %s\n\n", bad[i], errs.n ? errs.v[0] : "(accepted?)");
    }
    printf("Floor and truncating division are both available, by name:\n");
    Program divs = must("fn f(x: Int) -> Int = floor_div(x, 2)\nfn g(x: Int) -> Int = trunc_div(x, 2)");
    Cache *dc = cache_new();
    Machine dm;
    machine_init(&dm, &divs, dc);
    int64_t a = -7, r1, r2;
    m_call(&dm, prog_fn(&divs, "f"), &a, 1, &r1);
    m_call(&dm, prog_fn(&divs, "g"), &a, 1, &r2);
    printf("  floor_div(-7, 2) = %lld,  trunc_div(-7, 2) = %lld\n", (long long)r1, (long long)r2);

    printf("\nIntent that isn't written down is flagged:\n\n");
    Program bugs = must(example("bugs.intent"));
    for (int i = 0; i < bugs.warnings.n; i++) printf("  warn: %s\n", bugs.warnings.v[i]);

    const char *messy = "fn   clamp(x:Int,lo:Int,hi:Int)->Int requires hi>=lo ensures lo<=result and result<=hi\n"
                        "= if x<lo then lo else (if (hi<x) then hi else (x*1))";
    printf("\n`fmt` fixes layout, spacing, parentheses and spelling, and keeps your order.\n"
           "Input, as someone might type it:\n\n%s\n\n", messy);
    Program clamp = must(messy);
    printf("Printed back from the graph:\n\n%s\n", print_program(&clamp));

    /* 3 ------------------------------------------------------------- */
    section(3, "Shared work: naive fib runs in linear time");
    Cache *cache = cache_new();
    Machine m;
    machine_init(&m, &fib, cache);
    int64_t n30 = 30, v;
    double t0 = now_us();
    m_call(&m, fh, &n30, 1, &v);
    double dt = now_us() - t0;
    printf("fib(30) = %lld   %llu body evaluations (%llu calls, %llu answered from cache)   %s\n", (long long)v,
           (unsigned long long)m.st.evaluated, (unsigned long long)m.st.calls, (unsigned long long)m.st.hits, time_str(dt));
    Machine naive;
    machine_init(&naive, &fib, cache_new());
    naive.memo = false;
    t0 = now_us();
    m_call(&naive, fh, &n30, 1, &v);
    dt = now_us() - t0;
    printf("fib(30) = %lld   %llu body evaluations with sharing turned off   %s\n", (long long)v,
           (unsigned long long)naive.st.evaluated, time_str(dt));
    printf("Sharing is safe because `fib` declares no effects: same hash + same input = same answer.\n");
    machine_init(&m, &fib, cache);
    int64_t n92 = 92, n93 = 93, neg = -1;
    m_call(&m, fh, &n92, 1, &v);
    printf("\nfib(92) = %lld   only %llu new evaluations: fib(0..30) were already in the cache\n", (long long)v,
           (unsigned long long)m.st.evaluated);
    machine_init(&m, &fib, cache);
    m_call(&m, fh, &n93, 1, &v);
    printf("fib(93) does not fit in a 64-bit Int, and nothing wraps silently:\n\n%s\n", indent(explain(&fib, &m.fail), "  "));

    /* 4 ------------------------------------------------------------- */
    section(4, "Contracts, with concrete counterexamples");
    printf("examples/bugs.intent has three bugs. `intent check` finds an input for each:\n\n");
    Cache *bc = cache_new();
    for (int i = 0; i < bugs.defs.n; i++) {
        const char *nm = bugs.defs.v[i].name;
        report_verdict(&bugs, nm, bounded_check(&bugs, bc, prog_fn(&bugs, nm), 12));
    }
    printf("\n");
    report_verdict(&fib, "fib", bounded_check(&fib, cache_new(), fh, 12));
    machine_init(&m, &fib, cache);
    m_call(&m, fh, &neg, 1, &v);
    printf("\nAt runtime, calling fib(-1):\n\n%s\n", indent(explain(&fib, &m.fail), "  "));
    printf("\n(The SMT prover replaces the bounded checker at the same spot, turning evidence into proof.)\n");

    /* 5 ------------------------------------------------------------- */
    section(5, "Effects are part of the signature");
    const char *sneaky = "fn double(x: Int) -> Int\n= print(x + x)";
    Program tmp;
    StrVec errs = {0};
    program_load(sneaky, &tmp, &errs);
    printf("A function that prints without saying so:\n\n%s\n\n  rejected: %s\n\n", indent(sneaky, "  "), errs.v[0]);
    Program fx = must(example("effects.intent"));
    printf("examples/effects.intent declares the effect:\n\n%s\n\n", indent(print_program(&fx), "  "));
    Machine em;
    machine_init(&em, &fx, cache_new());
    em.echo = true;
    int64_t x21 = 21;
    printf("Calling report(21) twice:\n");
    m_call(&em, prog_fn(&fx, "report"), &x21, 1, &v);
    m_call(&em, prog_fn(&fx, "report"), &x21, 1, &v);
    printf("It prints both times (effectful calls are never cached); the pure `double` under it\n"
           "ran once. %llu of %llu calls came from cache.\n", (unsigned long long)em.st.hits, (unsigned long long)em.st.calls);

    /* 6 ------------------------------------------------------------- */
    section(6, "Edit and replay");
    Program shop = must(example("shop.intent"));
    printf("examples/shop.intent:\n\n%s\n\n", indent(print_program(&shop), "  "));
    Cache *sc = cache_new();
    Events trace;
    char *computed, *reused;
    printf("First run:\n");
    run_totals(&shop, sc, &trace);
    summarize(&shop, &trace, &computed, &reused);
    printf("  computed: %s\n", computed);

    const char *edit = "fn shipping(qty: Int) -> Int\n  requires qty >= 0\n  ensures result >= 0\n= if qty > 20 then 0 else 7";
    printf("\nEdit `shipping` (free over 20 items, otherwise 7):\n\n%s\n\n", indent(edit, "  "));
    EditReport rep;
    StrVec eerr = {0};
    Program before = prog_clone(&shop);
    if (!prog_edit(&shop, edit, &rep, &eerr)) { print_errors(&eerr); exit(1); }
    for (int i = 0; i < rep.changed.n; i++)
        printf("  %-11s %s -> %s   changed\n", rep.changed.v[i].name, short_hash(rep.changed.v[i].old), short_hash(rep.changed.v[i].now));
    for (int i = 0; i < rep.unchanged.n; i++)
        printf("  %-11s %s                unchanged\n", rep.unchanged.v[i], short_hash(prog_fn(&shop, rep.unchanged.v[i])));
    printf("  (%zu new nodes; `total` changed only because it points at `shipping`)\n", rep.new_nodes);
    (void)before;

    printf("\nReplay with the same cache:\n");
    run_totals(&shop, sc, &trace);
    summarize(&shop, &trace, &computed, &reused);
    printf("  recomputed: %s\n  from cache: %s\n", computed, reused);
    printf("  `unit_price` never ran: the cached `subtotal` answers stood in for it.\n");
    printf("\nThe replay trace, in the order calls finished. Every input and output is kept:\n\n");
    print_trace(&shop, &trace);

    const char *badedit = "fn shipping(qty: Int) -> Int\n  requires qty >= 0\n  ensures result >= 0\n= 5 - qty";
    printf("\nA bad edit is checked before it replaces anything:\n\n%s\n\n", indent(badedit, "  "));
    Program trial = prog_clone(&shop);
    if (!prog_edit(&trial, badedit, &rep, &eerr)) { print_errors(&eerr); exit(1); }
    for (int i = 0; i < rep.changed.n; i++) {
        Verdict vd = bounded_check(&trial, sc, rep.changed.v[i].now, 12);
        if (vd.k == V_CEX) {
            report_verdict(&trial, rep.changed.v[i].name, vd);
            printf("\n  Edit rejected. The running program keeps `shipping` at %s.\n", short_hash(prog_fn(&shop, "shipping")));
            break;
        }
    }

    /* 7 ------------------------------------------------------------- */
    section(7, "Native code through LLVM");
    char tmpl[] = "/tmp/intent-demo-XXXXXX";
    char *dir = mkdtemp(tmpl);
    if (!dir || system("clang --version > /dev/null 2>&1") != 0) {
        printf("clang isn't available here, so this part is skipped.\n");
    } else {
        char *memo_bin = fmt("%s/fib", dir), *naive_bin = fmt("%s/fib_naive", dir);
        int rc = build_native(&fib, "fib", memo_bin, true, true) | build_native(&fib, "fib", naive_bin, false, false);
        if (rc) {
            printf("the native build failed\n");
        } else {
            char *ir = read_file(fmt("%s.ll", memo_bin));
            int lines = 0;
            for (char *c = ir; *c; c++) lines += *c == '\n';
            printf("`intent build examples/fib.intent fib` writes LLVM IR as text (%d lines for fib) and\n"
                   "hands it to clang. No LLVM library is linked. The contract becomes a branch:\n\n", lines);
            char *req = strstr(ir, "requires_failed");
            char *start = req;
            while (start > ir && strncmp(start, "\n  %", 4)) start--;
            for (int k = 0; k < 3 && start > ir; k++) { start--; while (start > ir && *start != '\n') start--; }
            char *end = strstr(req, "requires_ok");
            end = end ? strchr(end + 1, '\n') : NULL;
            if (start && end) printf("%.*s\n\n", (int)(end - start - 1), start + 1);
            printf("Running the native binary:\n\n");
            const char *runs[][2] = {{memo_bin, "30"}, {naive_bin, "30"}, {memo_bin, "92"}, {memo_bin, "93"}, {memo_bin, "-1"}};
            const char *what[] = {"shared work kept", "sharing off", "", "", ""};
            for (int k = 0; k < 5; k++) {
                printf("  $ fib%s %s%s%s\n", runs[k][0] == naive_bin ? "_naive" : "", runs[k][1],
                       *what[k] ? "        # " : "", what[k]);
                printf("%s\n", indent(capture(fmt("'%s' %s 2>&1", runs[k][0], runs[k][1])), "    "));
            }
            printf("\nThe same checks hold in native code: overflow is caught, contracts are enforced,\n"
                   "and the cache uses the same content hash as the interpreter.\n");
        }
        if (system(fmt("rm -rf '%s'", dir)) != 0) fprintf(stderr, "could not remove %s\n", dir);
    }
    printf("\nDone. See README.md for what each part shows and what comes next.\n");
}

/* ---------- entry ---------- */

static int dispatch(void) {
    StrVec pos = {0};
    for (int i = 1; i < g_argc; i++) {
        if (!strcmp(g_argv[i], "-o")) { i++; continue; }
        if (strncmp(g_argv[i], "--", 2)) PUSH(pos, g_argv[i]);
    }
    const char *cmd = pos.n ? pos.v[0] : "";
    if (!strcmp(cmd, "demo")) { demo(); return 0; }
    if (!strcmp(cmd, "run") && pos.n >= 3) return cmd_run(pos.v[1], pos.v[2], pos.v + 3, pos.n - 3);
    if (!strcmp(cmd, "check") && pos.n == 2) return cmd_check(pos.v[1]);
    if (!strcmp(cmd, "build") && pos.n == 3) return cmd_build(pos.v[1], pos.v[2]);
    if (!strcmp(cmd, "fmt") && pos.n == 2) {
        Program p;
        if (!load_file(pos.v[1], &p)) return 1;
        for (int i = 0; i < p.warnings.n; i++) fprintf(stderr, "warn: %s\n", p.warnings.v[i]);
        printf("%s\n", print_program(&p));
        return 0;
    }
    if (!strcmp(cmd, "graph") && pos.n == 3) {
        Program p;
        if (!load_file(pos.v[1], &p)) return 1;
        if (!prog_fn(&p, pos.v[2])) { fprintf(stderr, "no function named `%s`\n", pos.v[2]); return 1; }
        fputs(has_flag("--dot") ? to_dot(&p, pos.v[2]) : describe_graph(&p, pos.v[2]), stdout);
        return 0;
    }
    fprintf(stderr, "usage:\n  intent demo\n  intent run <file> <fn> [args...] [--no-memo] [--trace]\n  intent check <file>\n"
                    "  intent fmt <file>\n  intent graph <file> <fn> [--dot]\n  intent build <file> <fn> [-o out] [--no-memo] [--emit-ll]\n");
    return 2;
}

static void *thread_main(void *rc) {
    *(int *)rc = dispatch();
    return NULL;
}

int main(int argc, char **argv) {
    g_argv0 = argv[0];
    g_argc = argc;
    g_argv = argv;
    /* The tree-walking evaluator recurses deeply, so run on a large stack. */
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, (size_t)1 << 30);
    pthread_t t;
    int rc = 0;
    if (pthread_create(&t, &attr, thread_main, &rc) != 0) return dispatch();
    pthread_join(t, NULL);
    fflush(stdout);
    return rc;
}
