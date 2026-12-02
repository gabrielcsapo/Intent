/* intent-ref: check, run, call, test and hash programs written in the round-1 grammar. */
#include "ref.h"
#include <stdlib.h>
#include <errno.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>

static char *read_file(const char *path) {
  FILE *f = fopen(path, "rb");
  if (!f) die("can't open %s", path);
  fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
  char *s = malloc(n + 1);
  if (fread(s, 1, n, f) != (size_t)n) die("can't read %s", path);
  s[n] = 0; fclose(f);
  return s;
}

/* Modules are found next to the file being run first, then in the library directory:
   $INTENT_LIB, or lib/ beside the intent-ref binary. "net.http" is net/http.intent. */
static char lib_dir[4096], root_dir[4096];
static void set_dirs(const char *path) {
  const char *e = getenv("INTENT_LIB");
  if (e && *e) snprintf(lib_dir, sizeof lib_dir, "%s", e);
  else {
    char exe[4096]; ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n < 0) n = 0;
    exe[n] = 0;
    char *sl = strrchr(exe, '/'); if (sl) *sl = 0;
    snprintf(lib_dir, sizeof lib_dir, "%s/lib", exe);
  }
  snprintf(root_dir, sizeof root_dir, "%s", path);
  char *sl = strrchr(root_dir, '/');
  if (sl) *sl = 0; else snprintf(root_dir, sizeof root_dir, ".");
}
static char *find_module_file(const char *mpath) {
  char rel[512]; snprintf(rel, sizeof rel, "%s", mpath);
  for (char *c = rel; *c; c++) if (*c == '.') *c = '/';
  const char *dirs[2] = {root_dir, lib_dir};
  for (int d = 0; d < 2; d++) {
    char *full = malloc(8192); snprintf(full, 8192, "%s/%s.intent", dirs[d], rel);
    char a[4096], b[4096];   /* the file being run is never a module of its own program */
    if (prog.file && realpath(full, a) && realpath(prog.file, b) && !strcmp(a, b)) { free(full); continue; }
    FILE *f = fopen(full, "rb");
    if (f) { fclose(f); return full; }
    free(full);
  }
  return NULL;
}
static void load_module(const char *mpath0, const char *from_file, int line) {
  const char *mpath = in(mpath0);
  Module *m = find_module(mpath);
  if (m && m->loaded) return;
  char *file = find_module_file(mpath);
  if (!file) {
    fprintf(stderr, "%s:%d:1: error: can't find module '%s' (looked for %s.intent next to the file and in %s)\n", from_file, line, mpath, mpath, lib_dir);
    exit(1);
  }
  m = add_module(mpath);
  m->loaded = 1; m->file = file;
  const char *save = cur_module;
  cur_module = mpath;
  parse_file(read_file(file), file, 2);
  cur_module = save;
}
static void load(const char *path, int strict) {
  set_dirs(path);
  builtins_init();
  parse_file(read_file(path), path, 0);
  prog.mods[0]->loaded = 1;
  /* every module a file uses, and every module named as an effect */
  for (int changed = 1; changed;) {
    changed = 0;
    for (int i = 0; i < prog.nmods; i++) {
      Module *m = prog.mods[i];
      for (int k = 0; k < m->nuses; k++) {
        Module *t = find_module(m->uses[k]);
        if (!t || !t->loaded) { load_module(m->uses[k], m->file, m->use_line[k]); changed = 1; }
      }
    }
    for (int b = 0; b < effect_count(); b++) {
      const char *e = effect_name(b);
      int used = 0;
      for (int i = 0; i < prog.nfns && !used; i++) if (prog.fns[i]->effects & (1u << b)) used = 1;
      for (int i = 0; i < prog.nlambdas && !used; i++) if (prog.lambdas[i]->effects & (1u << b)) used = 1;
      Module *t = find_module(in(e));
      if (used && (!t || !t->loaded) && find_module_file(e)) { load_module(e, prog.file, 1); changed = 1; }
    }
  }
  /* The modules whose laws name matches over the core types Option and Result are loaded
     whether or not the program uses them, so a hand-written match hashes as the helper's call
     in every program. A program still needs a 'use' line to call them. */
  static const char *law_modules[] = {"option", "outcome"};
  for (int i = 0; i < 2; i++) {
    Module *t = find_module(in(law_modules[i]));
    if ((!t || !t->loaded) && find_module_file(law_modules[i])) load_module(law_modules[i], prog.file, 1);
  }
  set_cur_file(prog.file); cur_module = NULL;
  check_program(strict);
  if (!prog.errors) { contract_groups(); termination_check(); }
  if (prog.errors) { fprintf(stderr, "%d error(s)\n", prog.errors); exit(1); }
}

/* a test's frame is counted, so closures made in it can keep it (rule S17); tests keep their frames */
static Frame *empty_frame(Fn *f) { return frame_new(f, f->nslots + 2, NULL); }

/* ---------- property-test inputs ---------- */
static uint64_t rng = 0x2545F4914F6CDD1Dull;
static uint64_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return rng; }
static const int64_t interesting[] = {0, 1, -1, 2, -2, 3, 10, -10, 100, -100, 7, 64, 255, 1000, -1000};

/* Bounds read from a property's requires, so inputs land where the property is about. */
static int64_t g_lo, g_hi; static int g_bounded;

static int const_int(Node *n, int64_t *v) {
  if (n->kind == N_INT) { *v = n->ival; return 1; }
  if (n->kind == N_NEG && n->kids[0]->kind == N_INT) { *v = -n->kids[0]->ival; return 1; }
  return 0;
}
static void find_bounds(Node *e, int param, int64_t *lo, int64_t *hi) {
  if (e->kind != N_BIN) return;
  int op = (int)e->ival;
  if (op == OP_AND) { find_bounds(e->kids[0], param, lo, hi); find_bounds(e->kids[1], param, lo, hi); return; }
  Node *a = e->kids[0], *b = e->kids[1]; int64_t k;
  int av = a->kind == N_VAR && a->depth == 0 && a->slot == param, bv = b->kind == N_VAR && b->depth == 0 && b->slot == param;
  if (av && const_int(b, &k)) {
    if (op == OP_GE && k > *lo) *lo = k;
    if (op == OP_GT && k + 1 > *lo) *lo = k + 1;
    if (op == OP_LE && k < *hi) *hi = k;
    if (op == OP_LT && k - 1 < *hi) *hi = k - 1;
  } else if (bv && const_int(a, &k)) {
    if (op == OP_LE && k > *lo) *lo = k;
    if (op == OP_LT && k + 1 > *lo) *lo = k + 1;
    if (op == OP_GE && k < *hi) *hi = k;
    if (op == OP_GT && k - 1 < *hi) *hi = k - 1;
  }
}

/* a function for a law's fn parameter, picked by its result type */
static Value gen_fn(Type *t, int trial) {
  static const char *ints[] = {"half", "negate", "succ", "seven"}, *bools[] = {"positive", "even", "zero"},
    *options[] = {"some_succ", "some_if_even", "nothing"};
  const char *r = t->ret && t->ret->kind == TY_NAMED ? t->ret->name : NULL;
  const char *pick = r == in("Bool") ? bools[(unsigned)trial % 3] : r == in("Text") ? "show"
                   : r == in("Option") ? options[(unsigned)trial % 3] : ints[(unsigned)trial % 4];
  return fn_builtin_value(find_builtin("law", pick));
}

static Value gen(Type *t, int depth, int trial) {
  if (t->kind == TY_FN) return gen_fn(t, trial + (int)(rnd() % 4));
  const char *n = t->name;
  if (n == in("Int") && depth == 0 && g_bounded) {
    if (trial == 0) return v_int(g_lo);
    if (trial == 1) return v_int(g_hi);
    uint64_t span = (uint64_t)(g_hi - g_lo) + 1;
    return v_int(g_lo + (int64_t)(span ? rnd() % span : rnd() >> 1));
  }
  if (n == in("Int")) {
    if (trial < 15) return v_int(interesting[trial]);
    uint64_t r = rnd() % 10;
    if (r < 6) return v_int((int64_t)(rnd() % 201) - 100);
    if (r < 9) return v_int((int64_t)(rnd() % 20001) - 10000);
    return v_int((int64_t)(rnd() >> 2) * ((rnd() & 1) ? 1 : -1));
  }
  if (n == in("Bool")) return v_bool(rnd() & 1);
  if (n == in("Text")) {
    static const char alpha[] = "ab c,-x\nZ9";
    int len = (int)(rnd() % (trial < 5 ? 2 : 9));
    char buf[16]; for (int i = 0; i < len; i++) buf[i] = alpha[rnd() % (sizeof alpha - 1)];
    return v_text(buf, len);
  }
  if (n == in("List")) {
    int len = depth > 2 ? 0 : (int)(rnd() % (trial < 3 ? 2 : 11));
    Value items[16];
    for (int i = 0; i < len; i++) items[i] = gen(t->nargs ? t->args[0] : mk_type("Int"), depth + 1, trial + 20);
    return v_list(items, len);
  }
  TypeDecl *td = find_type(n);
  if (!td) return v_int((int64_t)(rnd() % 21) - 10);      /* type parameter: use Int */
  if (td->opaque) die("a test can't make up values of '%s'; only its module's functions make them, so test it with examples", td->qname);
  Ctor *c = td->ctors[depth > 3 ? 0 : rnd() % td->nctors];
  if (depth > 3) for (int i = 0; i < td->nctors; i++) if (td->ctors[i]->nfields == 0) { c = td->ctors[i]; break; }
  Value f[16];
  for (int i = 0; i < c->nfields; i++) {
    Type *ft = c->ftypes[i];
    for (int k = 0; k < td->ntparams; k++) if (ft->kind == TY_NAMED && ft->name == td->tparams[k]) ft = k < t->nargs ? t->args[k] : mk_type("Int");
    f[i] = gen(ft, depth + 1, trial + 20);
  }
  return v_obj(c, f, c->nfields);
}

/* returns 1 pass, 0 fail, -1 skipped (requires false) */
/* one side of a law: 1 and its value, or 0 and the error */
static int law_side(Node *e, Frame *fr, Value *out, char *err, size_t n) {
  jmp_buf jb; test_jmp = &jb;
  if (setjmp(jb)) { call_depth = 0; test_jmp = NULL; snprintf(err, n, "%s", test_msg); return 0; }
  cur_effects = 0; g_steps = 0;   /* rule S20: each case starts afresh */
  *out = eval(e, fr, 0);
  test_jmp = NULL;
  return 1;
}
/* A law holds where both sides give the same value; where both fail (an overflow, say), the
   input says nothing about it and is skipped. */
static int run_law_case(Fn *t, Value *args, char *why, size_t whyn) {
  Frame *fr = empty_frame(t);
  memcpy(fr->slots, args, sizeof(Value) * t->nparams);
  Value a, b; char ea[1024], eb[1024];
  int oka = law_side(t->body->kids[0], fr, &a, ea, sizeof ea), okb = law_side(t->body->kids[1], fr, &b, eb, sizeof eb);
  if (!oka && !okb) return -1;
  if (oka && okb && val_eq(a, b)) return 1;
  char *sa = oka ? val_str(a) : NULL, *sb = okb ? val_str(b) : NULL;
  snprintf(why, whyn, "the left side %s%s, the right side %s%s", oka ? "is " : "fails: ", oka ? sa : ea, okb ? "is " : "fails: ", okb ? sb : eb);
  free(sa); free(sb);
  return 0;
}

static int run_case(Fn *t, Value *args, char *why, size_t whyn) {
  if (t->is_law) return run_law_case(t, args, why, whyn);
  jmp_buf jb; test_jmp = &jb;
  Frame *fr = empty_frame(t);
  memcpy(fr->slots, args, sizeof(Value) * t->nparams);
  if (setjmp(jb)) { call_depth = 0; test_jmp = NULL; snprintf(why, whyn, "%s", test_msg); return 0; }
  cur_effects = 0; g_steps = 0;   /* rule S20: each case starts afresh */
  for (int i = 0; i < t->nreq; i++) { Value ok = eval(t->requires[i], fr, 0); if (ok.tag == V_BOOL && !ok.i) { test_jmp = NULL; return -1; } }
  Value r = eval(t->body, fr, 0);
  test_jmp = NULL;
  if (r.tag != V_BOOL) { snprintf(why, whyn, "the test returned something other than Bool"); return 0; }
  if (!r.i) { snprintf(why, whyn, "it was false"); return 0; }
  return 1;
}

static int shrink_value(Value v, Value *out, int k) {
  /* candidate k for a smaller value; returns 0 when out of candidates */
  if (v.tag == V_INT) {
    int64_t c[] = {0, v.i / 2, v.i - (v.i > 0 ? 1 : -1)};
    if (k >= 3 || v.i == 0) return 0;
    *out = v_int(c[k]); return c[k] != v.i;
  }
  if (v.tag == V_LIST) {
    int64_t n = v.l->len;
    if (k < n) {   /* drop element k */
      Value items[64]; int m = 0;
      for (int64_t i = 0; i < n && m < 64; i++) if (i != k) items[m++] = vdup(list_at(v, i));
      *out = v_list(items, m); return 1;
    }
    return 0;
  }
  if (v.tag == V_TEXT) {
    if (k < v.t->len) { char buf[64]; int m = 0; for (int64_t i = 0; i < v.t->len && m < 63; i++) if (i != k) buf[m++] = v.t->s[i]; *out = v_text(buf, m); return 1; }
    return 0;
  }
  return 0;
}

static int run_property(Fn *t, const char *label) {
    char why[1100];
    int trials = 200, ran = 0, skipped = 0, failed = 0;
    Value args[32];
    for (int trial = 0; trial < trials * 3 && ran < trials; trial++) {
      for (int p = 0; p < t->nparams; p++) {
        int64_t lo = INT64_MIN, hi = INT64_MAX;
        for (int i = 0; i < t->nreq; i++) find_bounds(t->requires[i], p, &lo, &hi);
        g_bounded = (lo != INT64_MIN || hi != INT64_MAX) && lo <= hi;
        if (g_bounded) {
          if (lo == INT64_MIN) lo = hi - 200;
          if (hi == INT64_MAX) hi = lo + 200;
          g_lo = lo; g_hi = hi;
        }
        args[p] = gen(t->ptypes[p], 0, trial);
        g_bounded = 0;
      }
      int r = run_case(t, args, why, sizeof why);
      if (r < 0) { skipped++; continue; }
      ran++;
      if (r == 0) {
        /* shrink */
        for (int round = 0; round < 200; round++) {
          int improved = 0;
          for (int p = 0; p < t->nparams && !improved; p++)
            for (int k = 0; k < 64 && !improved; k++) {
              Value cand;
              if (!shrink_value(args[p], &cand, k)) { if (args[p].tag == V_INT && k >= 3) break; if (args[p].tag != V_INT && k > 63) break; continue; }
              Value save = args[p]; args[p] = cand;
              char w2[1100];
              if (run_case(t, args, w2, sizeof w2) == 0) { improved = 1; memcpy(why, w2, sizeof w2); }
              else args[p] = save;
            }
          if (!improved) break;
        }
        printf("  FAIL  %s\n        counterexample:", label);
        for (int p = 0; p < t->nparams; p++) { char *s = val_str(args[p]); printf(" %s = %s", t->pnames[p], s); free(s); }
        printf("\n        %s\n", why);
        failed = 1;
        break;
      }
    }
    if (failed) return 0;
    if (ran == 0) { printf("  FAIL  %s: %s\n", label, t->is_law ? "both sides failed on every generated input" : "every generated input failed its requires"); return 0; }
    printf("  ok    %s (%d inputs%s)\n", label, ran, !skipped ? "" : t->is_law ? ", some skipped where both sides fail" : ", some skipped by requires");
    return 1;
}

static int run_tests(void) {
  volatile int pass = 0, fail = 0;
  /* examples */
  for (int i = 0; i < prog.nfns; i++) {
    Fn *f = prog.fns[i];
    if (f->module) continue;   /* a library's examples run when it is the file under test */
    for (volatile int k = 0; k < f->nex; k++) {
      jmp_buf jb; test_jmp = &jb;
      Frame *fr = empty_frame(f);
      if (setjmp(jb)) { call_depth = 0; test_jmp = NULL; printf("  FAIL  example of %s: %s\n        %s\n", f->name, node_src(f->examples[k]), test_msg); fail++; continue; }
      cur_effects = 0; g_steps = 0;   /* rule S20: each case starts afresh */
      Value r = eval(f->examples[k], fr, 0);
      test_jmp = NULL;
      if (r.tag == V_BOOL && r.i) pass++;
      else { printf("  FAIL  example of %s: %s\n", f->name, node_src(f->examples[k])); fail++; }
    }
  }
  int nex = pass + fail;
  if (nex) printf("  %d example(s), %d passed\n", nex, pass);
  for (int i = 0; i < prog.ntests; i++) {
    Fn *t = prog.tests[i];
    char why[1100];
    if (!t->nforall) {
      Value none[1];
      int r = run_case(t, none, why, sizeof why);
      if (r == 1) { printf("  ok    %s\n", t->name); pass++; }
      else { printf("  FAIL  %s: %s\n", t->name, r < 0 ? "its requires is false" : why); fail++; }
      continue;
    }
    if (run_property(t, t->name)) pass++; else fail++;
  }
  for (int i = 0; i < prog.nlaws; i++) {   /* the file's own laws, as properties */
    Fn *t = prog.laws[i];
    if (t->module) continue;
    char label[300]; snprintf(label, sizeof label, "law %s", t->name);
    if (run_property(t, label)) pass++; else fail++;
  }
  printf("%d passed, %d failed\n", pass, fail);
  return fail ? 1 : 0;
}

/* ---------- commands ---------- */
static int cmd_argc; static char **cmd_argv; static const char *cmd; static int exit_code;
static int opt_stats, opt_steps;

static Value parse_arg(const char *s) {
  char *end; errno = 0; long long v = strtoll(s, &end, 10);
  if (*s && !*end) { if (errno == ERANGE) die("argument '%s' does not fit in 64 bits", s); return v_int(v); }
  if (!strcmp(s, "true")) return v_bool(1);
  if (!strcmp(s, "false")) return v_bool(0);
  return v_cstr(s);
}

static void *runner(void *unused) {
  (void)unused;
  stack_note_base();
  if (!strcmp(cmd, "run")) {
    Fn *m = find_fn(in("main"));
    if (!m) die("no 'fn main() -> Unit' (or -> Int) in %s", prog.file);
    if (m->nparams) die("main takes no parameters; read arguments with env.args()");
    cur_effects = m->effects;
    Value r = call_fn(m, NULL, NULL, 0);
    join_all_tasks();
    fflush(stdout);
    if (r.tag == V_INT && (r.i < 0 || r.i > 255)) runtime_error(m->body, "main returned %lld; an exit code is 0 to 255 on every system", (long long)r.i);
    if (r.tag == V_INT) exit_code = (int)r.i;
    fx_exit(exit_code);
  } else if (!strcmp(cmd, "call")) {
    if (cmd_argc < 1) die("usage: intent-ref call file.intent fn [args...]");
    Fn *f = find_fn(in(cmd_argv[0]));
    if (!f) die("no function '%s'", cmd_argv[0]);
    Value args[32]; int n = cmd_argc - 1;
    for (int i = 0; i < n; i++) args[i] = parse_arg(cmd_argv[i + 1]);
    if (n != f->nparams) die("'%s' takes %d argument(s)", f->name, f->nparams);
    cur_effects = f->effects;
    struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a);
    Value r = call_fn(f, NULL, args, n);
    join_all_tasks();
    clock_gettime(CLOCK_MONOTONIC, &b);
    val_print(stdout, r, 1); printf("\n");
    if (opt_stats) fprintf(stderr, "%.1f ms, %lld calls\n", (b.tv_sec - a.tv_sec) * 1e3 + (b.tv_nsec - a.tv_nsec) / 1e6, stat_calls);
    fx_exit(0);
  } else if (!strcmp(cmd, "test")) {
    exit_code = run_tests();
  }
  return NULL;
}

static int fx_mode_opt; static const char *fx_path;

/* fmt: the file in its one written form. For now that means one thing: a 'decreases' that
   check works out by itself is left out (rule S19), so two copies of a function never differ
   by it, and so is a 'use' line that only those measures needed. The function's hashes are
   the same either way. Layout is not touched yet.
   --write puts the result back in the file; without it the result goes to stdout. */
/* fmt [--write]: the file in its one written form (fmt.c). --width=N only for the harness's check
   that the form doesn't depend on how the file was laid out. */
static int fmt_run(const char *file) {
  int write = 0, width = 0;
  for (int k = 0; k < cmd_argc; k++) {
    if (!strcmp(cmd_argv[k], "--write")) write = 1;
    else if (!strncmp(cmd_argv[k], "--width=", 8)) width = atoi(cmd_argv[k] + 8);
    else die("fmt takes one file and --write");
  }
  return fmt_file(file, write, width);
}

int main(int argc, char **argv) {
  if (argc < 3) {
    fprintf(stderr,
      "usage: intent-ref check file.intent [--strict]   static checks\n"
      "       intent-ref run   file.intent [args...]    run main\n"
      "       intent-ref call  file.intent fn [args...] call one function (--stats for timing)\n"
      "       intent-ref test  file.intent              examples, tests and properties\n"
      "       intent-ref hash  file.intent [fn...]      logic and spec hashes\n"
      "       intent-ref fmt   file.intent [--write]    the file in its one written form\n"
      "  --record=FILE   run or call: write every effect and its result to FILE\n"
      "  --replay=FILE   run or call: run again with every input from FILE, touching nothing outside;\n"
      "                  the program's arguments come from FILE, and it stops at the first difference\n"
      "  --steps=N       run, call or test: the most steps a task takes between two effects\n"
      "                  (default 1000000000; a call and a turn of a 'for' are a step each)\n");
    return 2;
  }
  cmd = argv[1];
  const char *file = NULL;
  int strict = 0;
  cmd_argc = 0; cmd_argv = malloc(sizeof(char *) * argc);
  /* tool options may come anywhere before the program's own arguments start */
  for (int i = 2; i < argc; i++) {
    if (!strcmp(argv[i], "--strict")) strict = 1;
    else if (!strcmp(argv[i], "--stats")) opt_stats = 1;
    else if (!strncmp(argv[i], "--contracts", 11))
      die("there is no --contracts any more: contracts are part of the meaning, checked the same way by every command (rule S12)");
    else if (!strncmp(argv[i], "--steps=", 8)) {   /* rule S20 */
      char *e; long long n = strtoll(argv[i] + 8, &e, 10);
      if (*e || argv[i][8] == 0 || n < 1 || n > 1000000000000000LL) die("--steps takes a whole number from 1 to 10^15");
      step_budget = n; opt_steps = 1;
    }
    else if (!strncmp(argv[i], "--record=", 9)) { fx_mode_opt = FX_RECORD; fx_path = argv[i] + 9; }
    else if (!strncmp(argv[i], "--replay=", 9)) { fx_mode_opt = FX_REPLAY; fx_path = argv[i] + 9; }
    else if (!file) file = argv[i];
    else cmd_argv[cmd_argc++] = argv[i];
  }
  if (!file) { fprintf(stderr, "intent: no file given\n"); return 2; }
  /* output is written line by line, so a program that is stopped loses nothing it printed */
  setvbuf(stdout, NULL, _IOLBF, 0);
  load(file, strict);
  if (!strcmp(cmd, "check")) {
    int nf = 0, nt = 0;
    for (int i = 0; i < prog.nfns; i++) if (!prog.fns[i]->module) nf++;
    for (int i = 0; i < prog.ntypes; i++) if (!prog.types[i]->module && !prog.types[i]->prelude) nt++;
    printf("%s: ok (%d function(s), %d type(s), %d test(s), %d warning(s))\n", file, nf, nt, prog.ntests, prog.warnings);
    return 0;
  }
  if (!strcmp(cmd, "hash")) {
    for (int i = 0; i < prog.nfns; i++) {
      Fn *f = prog.fns[i];
      if (f->module) continue;
      int want = cmd_argc == 0;
      for (int k = 0; k < cmd_argc; k++) if (!strcmp(cmd_argv[k], f->name)) want = 1;
      if (!want) continue;
      char a[33], b[33];
      printf("%-24s logic %s  spec %s\n", f->name, hv_hex(fn_logic_hash(f), a), hv_hex(fn_spec_hash(f), b));
    }
    return 0;
  }
  if (!strcmp(cmd, "fmt")) return fmt_run(file);
  if (strcmp(cmd, "run") && strcmp(cmd, "call") && strcmp(cmd, "test")) die("unknown command '%s'", cmd);
  own_program();   /* rule S17: after the hashes, which it doesn't change */
  if (fx_mode_opt && !strcmp(cmd, "test")) die("--record and --replay are for run and call");
  if (fx_mode_opt == FX_REPLAY && opt_steps) die("a replay takes its step budget from the recording; leave out --steps");
  if (fx_mode_opt == FX_REPLAY && cmd_argc) die("a replay takes the program's arguments from the recording; give only the file");
  {
    const char *base = strrchr(file, '/'); base = base ? base + 1 : file;
    char what[600]; snprintf(what, sizeof what, "%s %s", cmd, base);
    fx_open(fx_mode_opt, fx_path, what, &cmd_argc, &cmd_argv);
    Fn *target = !strcmp(cmd, "run") ? find_fn(in("main")) : !strcmp(cmd, "call") && cmd_argc ? find_fn(in(cmd_argv[0])) : NULL;
    fx_header(fx_mode_opt && target ? fn_logic_hash(target) : 0, fx_mode_opt && target ? fn_contract_hash(target) : 0);
  }
  native_load();   /* the native build compiles the bodies here; every other build does nothing */
  g_argc = cmd_argc; g_argv = cmd_argv;
  pthread_t th; void *stack;
  if (eval_thread_start(&th, runner, NULL, &stack)) die("can't start the evaluator thread");
  eval_thread_join(th, stack);
  fflush(stdout);
  return exit_code;
}
