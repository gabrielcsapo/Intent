"""Intent determinism harness: is one program one behaviour everywhere?

Usage:
  sh semantics/harness/build.sh grammar/ref BUILDS     # build every configuration once
  python3 -I semantics/harness/determinism.py ROOT BUILDS [--quick] [--repeat N] [--jobs N] [--out FILE]

ROOT is the intent/ folder. It needs no model sessions and no network, and its score only
moves when the language or the tool changes. Seven parts:

  1. Rule tests: every file in semantics/rules states what it must do ("-- expect ..."),
     and each build must do exactly that.
  2. Differential run: every program (library tests, real examples, rule tests, the
     model-written programs from the grammar experiments) runs under every build
     (gcc -O0, gcc -O2, clang -O2, gcc with ASan and UBSan, and the native build, which
     compiles every body to LLVM IR first, rule S18), with address randomisation on
     and off, on one core and on all, more than once. Every run must match the first one
     exactly: stdout, stderr and exit code. Output from programs that read the clock is
     compared with digits masked, since the clock is an input; a rule test marked
     "known-open" is compared line-sorted and counted apart.
  3. Hash soundness: functions in different files with the same logic hash must give the
     same result for the same inputs, unless one stops at a broken contract (rule S12). An
     input on which a call runs over 20 s is dropped and counted.
  4. Replay: every program that runs is recorded once (--record), then replayed
     (--replay) under every build and environment in an empty folder. The replay must
     give the recorded stdout, stderr and exit code byte for byte (clock digits
     included, since the clock is replayed too) and leave the folder empty. The HTTP
     server is recorded serving three requests from this harness.
  5. Contracts only add failures (rule S12): every program also runs under a build made
     with -DINTENT_UNCHECKED, which skips every contract. Its output must be the checked
     build's, unless the checked run stopped at a broken contract, and then the checked
     stdout must be the start of the unchecked one: checking a contract may stop a
     program, but never change a value, an effect or how deep the program can go.
  6. Types and matches hold at run time (rules S13 and S14): no run or test in parts 2 and 5
     of a program that passes 'check' may stop at a type error the evaluator still guards
     against (a value of the wrong type for a parameter, a result, a field, an operator, a
     hole or a loop), or at a match that no case catches. The checker is meant to have ruled
     each of them out before the program ran.
  7. One written form: fmt prints every program in one layout, comments kept, and leaves out
     every 'decreases' that check works out by itself (rule S19). The real programs, the lib
     and the rule tests must already be in that form, unless a rule test says how many lines
     fmt removes; fmt must give every build the same text, that text must be a fixed point of
     fmt with the same hashes, and the file printed at other widths or respaced must come back
     to it.

The score is the number of unexpected differences, which should be 0.
"""
import argparse, concurrent.futures as cf, hashlib, os, random, re, shutil, socket, subprocess, sys, tempfile, threading, time

p = argparse.ArgumentParser()
p.add_argument("root"); p.add_argument("builds")
p.add_argument("--quick", action="store_true", help="two builds, one environment, one repeat")
p.add_argument("--repeat", type=int, default=2)
p.add_argument("--jobs", type=int, default=os.cpu_count() or 2)
p.add_argument("--out", default=None, help="also write the report here")
p.add_argument("--timeout", type=int, default=300)
A = p.parse_args()
ROOT = os.path.abspath(A.root)
LIB = os.path.join(ROOT, "grammar", "ref", "lib")
WORK = tempfile.mkdtemp(prefix="intent-det-")

ALL_BUILDS = ["gcc-O2", "native", "gcc-O0", "clang-O2", "gcc-asan"]   # --quick compares the first two
BUILDS = [b for b in ALL_BUILDS if os.path.exists(os.path.join(A.builds, b, "intent-ref"))]
if A.quick: BUILDS = BUILDS[:2]
if not BUILDS: sys.exit("no builds found in %s; run build.sh first" % A.builds)
ENVS = {"plain": [], "no-aslr": ["setarch", "-R"], "one-core": ["taskset", "-c", "0"]}
for e, pre in list(ENVS.items()):
    if pre and not shutil.which(pre[0]): del ENVS[e]
if A.quick: ENVS = {"plain": []}
REPEAT = 1 if A.quick else A.repeat

ASAN_NOISE = re.compile(r"^(==\d+==WARNING: ASan is ignoring requested __asan_handle_no_return.*|"
                        r"False positive error reports may follow|For details see https://github.com/google/sanitizers/issues/189)$")
SANITIZER = re.compile(r"(AddressSanitizer|UndefinedBehaviorSanitizer|LeakSanitizer|\.[ch]:\d+:\d+: runtime error: .*)")

FILES = {   # the fixed inputs that programs reading files get, in a fresh folder per run
    "a.txt": b"hello world\nsecond line here\n",
    "b.txt": b"no newline at end",
    "c.txt": b"",
    "d.txt": b"  tabs\tand\vvertical\fform\r\nfeeds  \n\n\n" * 40,
}
WC_CASES = [["a.txt"], ["-l", "a.txt", "d.txt"], ["b.txt", "missing.txt"], ["-x", "a.txt"], ["-c", "-w", "c.txt", "b.txt"]]

def tool_env(): return dict(os.environ, INTENT_LIB=LIB, ASAN_OPTIONS="detect_leaks=0", UBSAN_OPTIONS="print_stacktrace=1",
                            INTENT_NATIVE_CACHE=os.path.join(WORK, "native-cache"))   # the native build's compiled bodies, outside every run's folder

# ASan triples a deep recursion's memory (about 3.5 GB for the depth tests), so at most two
# ASan runs go at once: four together passed the machine's memory and were killed (-9).
ASAN_SLOTS = threading.Semaphore(2)

def run(build, env, cmd, prog, args, cwd=None, opts=(), files=True, listing=None, timeout=None):
    """opts go before the program; files=False runs in an empty folder; listing, a list,
    gets the names the folder holds afterwards."""
    exe = os.path.join(A.builds, build, "intent-ref")
    d = tempfile.mkdtemp(dir=WORK)
    if files:
        for n, data in FILES.items(): open(os.path.join(d, n), "wb").write(data)
    try:
        if build == "gcc-asan": ASAN_SLOTS.acquire()
        try:
            r = subprocess.run(ENVS[env] + [exe, cmd] + list(opts) + [prog] + list(args), cwd=d, env=tool_env(),
                               stdin=subprocess.DEVNULL, capture_output=True, timeout=timeout or A.timeout)
        finally:
            if build == "gcc-asan": ASAN_SLOTS.release()
        out, err, code = r.stdout, r.stderr, r.returncode
    except subprocess.TimeoutExpired as t:
        out, err, code = t.stdout or b"", (t.stderr or b"") + b"\n[timed out]", "timeout"
    if listing is not None: listing.extend(sorted(os.listdir(d)))
    shutil.rmtree(d, ignore_errors=True)
    return out.decode("utf-8", "replace"), err.decode("utf-8", "replace"), code

def normal(out, err, code, prog, mask_digits, sort_lines):
    err = "\n".join(l for l in err.splitlines() if not ASAN_NOISE.match(l))
    err = err.replace(os.path.dirname(prog) + "/", "").replace(LIB + "/", "lib/")
    if mask_digits: out, err = re.sub(r"\d+", "#", out), re.sub(r"\d+", "#", err)
    if sort_lines: out = "\n".join(sorted(out.splitlines()))
    return out, err, code

# ---------- programs ----------
def rel(path): return os.path.relpath(path, ROOT)
def src(path): return open(path, encoding="utf-8", errors="replace").read()
def uses_clock(text): return bool(re.search(r"\bclock\.", text))

def expectations(text):
    ex = {"stdout": [], "sorted": [], "stderr_has": [], "check_error": None, "exit": None, "same": [], "other": [], "open": None,
          "edit": None, "replay_stdout": [], "replay_stderr_has": [], "test_exit": None, "test_has": [], "fmt_removes": 0, "options": []}
    for line in text.splitlines():
        m = re.match(r"--\s*(expect\s+([\w-]+)|known-open):\s?(.*)$", line)
        if not m: continue
        key, val = (m.group(2) or "known-open"), m.group(3).rstrip()
        if key == "stdout": ex["stdout"].append(val)
        elif key == "sorted-stdout": ex["sorted"].append(val)
        elif key == "stderr-has": ex["stderr_has"].append(val)
        elif key == "check-error": ex["check_error"] = val
        elif key == "exit": ex["exit"] = int(val)
        elif key == "same-hash": ex["same"].append(val.split())
        elif key == "other-hash": ex["other"].append(val.split())
        elif key == "known-open": ex["open"] = val
        elif key == "replay-edit": ex["edit"] = [x.strip() for x in val.split("=>")]
        elif key == "replay-stdout": ex["replay_stdout"].append(val)
        elif key == "replay-stderr-has": ex["replay_stderr_has"].append(val)
        elif key == "test-exit": ex["test_exit"] = int(val)
        elif key == "test-output-has": ex["test_has"].append(val)
        elif key == "fmt-removes": ex["fmt_removes"] = int(val)
        elif key == "run-options": ex["options"] = val.split()   # rule S20: --steps=N, recorded with the run
    return ex

class Cells(list):
    def append(self, c): super().append(c[:3] + (tuple(c[3]),) + c[4:])

RULES = sorted(os.path.join(ROOT, "semantics", "rules", f) for f in os.listdir(os.path.join(ROOT, "semantics", "rules")) if f.endswith(".intent"))

def cells():
    """(label, cmd, program, args, mask_digits, sort_lines, known_open)"""
    c = Cells()
    for f in sorted(os.listdir(LIB)):
        if f.endswith(".intent"): c.append((f"lib/{f} test", "test", os.path.join(LIB, f), [], False, False, None))
    real = os.path.join(ROOT, "examples", "real")
    for f in sorted(os.listdir(real)):
        if not f.endswith(".intent"): continue
        path = os.path.join(real, f); clock = uses_clock(src(path))
        c.append((f"examples/real/{f} test", "test", path, [], clock, False, None))
        c.append((f"examples/real/{f} hash", "hash", path, [], False, False, None))
        if f == "wc.intent":
            for args in WC_CASES: c.append((f"examples/real/{f} run {' '.join(args)}", "run", path, args, False, False, None))
        else:
            c.append((f"examples/real/{f} run", "run", path, [], clock, False, None))
    for path in RULES:
        ex = expectations(src(path))
        cmd = "check" if ex["check_error"] else "run"
        c.append((f"{rel(path)} {cmd}", cmd, path, ex["options"] if cmd == "run" else [], uses_clock(src(path)), bool(ex["open"]), ex["open"]))
        c.append((f"{rel(path)} hash", "hash", path, [], False, False, None))
    g = os.path.join(ROOT, "grammar")
    for d in sorted(os.listdir(g)):
        out = os.path.join(g, d, "out")
        if not (d.startswith("experiment") and os.path.isdir(out)): continue
        for f in sorted(os.listdir(out)):
            if not f.endswith(".intent"): continue
            path = os.path.join(out, f); clock = uses_clock(src(path))
            for cmd in ("check", "hash", "test"):
                c.append((f"grammar/{d}/out/{f} {cmd}", cmd, path, [], clock, False, None))
            if f.endswith("_wc.intent"):
                for args in WC_CASES: c.append((f"grammar/{d}/out/{f} run {' '.join(args)}", "run", path, args, False, False, None))
    return c

# ---------- 1. rule tests ----------
def hash_of(build, path, fn):
    out, err, code = run(build, "plain", "hash", path, [fn])
    m = re.search(r"^%s\s+logic ([0-9a-f]+)" % re.escape(fn), out, re.M)
    return m.group(1) if m else None

def rule_test(path, build):
    ex = expectations(src(path)); why = []
    if ex["check_error"]:
        out, err, code = run(build, "plain", "check", path, [])
        if code == 0: why.append("the checker accepted it")
        elif ex["check_error"] not in out + err: why.append("the checker said: " + (out + err).strip().splitlines()[0][:160])
    else:
        out, err, code = run(build, "plain", "run", path, [], opts=ex["options"])
        want_exit = ex["exit"] if ex["exit"] is not None else (1 if ex["stderr_has"] else 0)
        if code != want_exit: why.append(f"exit {code}, wanted {want_exit}")
        if ex["stdout"] and out.splitlines() != ex["stdout"]: why.append("stdout was %r" % out[:200])
        if ex["sorted"] and sorted(out.splitlines()) != sorted(ex["sorted"]): why.append("stdout lines were %r" % sorted(out.splitlines())[:10])
        for s in ex["stderr_has"]:
            if s not in err: why.append("stderr lacks %r (it was %r)" % (s, err.strip()[:200]))
        if SANITIZER.search(err): why.append("sanitizer report: " + SANITIZER.search(err).group(0))
    if ex["edit"]:   # rule S11: an edited program's replay stops at its first different event
        rec = tempfile.mktemp(dir=WORK, suffix=".rec")
        run(build, "plain", "run", path, [], opts=[f"--record={rec}"])
        ed = tempfile.mkdtemp(dir=WORK); copy = os.path.join(ed, os.path.basename(path))
        old, new = ex["edit"]; text = src(path)
        if old not in text: why.append(f"the edit {old} => {new} doesn't apply")
        open(copy, "w").write(text.replace(old, new))
        out, err, code = run(build, "plain", "run", copy, [], opts=[f"--replay={rec}"], files=False)
        if code != 3: why.append(f"the edited replay exited {code}, wanted 3")
        if ex["replay_stdout"] and out.splitlines() != ex["replay_stdout"]: why.append("the edited replay's stdout was %r" % out[:200])
        for s_ in ex["replay_stderr_has"]:
            if s_ not in err: why.append("the edited replay's stderr lacks %r (it was %r)" % (s_, err.strip()[:300]))
    if ex["test_exit"] is not None or ex["test_has"]:   # rule S12: test checks the same contracts as run
        out, err, code = run(build, "plain", "test", path, [])
        if ex["test_exit"] is not None and code != ex["test_exit"]: why.append(f"test exited {code}, wanted {ex['test_exit']}: {(out + err).strip()[:200]!r}")
        for s_ in ex["test_has"]:
            if s_ not in out + err: why.append("test output lacks %r (it was %r)" % (s_, (out + err).strip()[:200]))
    d = os.path.dirname(path)
    for kind, pairs in (("same", ex["same"]), ("other", ex["other"])):
        for a, f2, b in pairs:
            ha, hb = hash_of(build, path, a), hash_of(build, os.path.join(d, f2), b)
            if ha is None or hb is None: why.append(f"no hash for {a} or {f2} {b}")
            elif (ha == hb) != (kind == "same"): why.append(f"{a} and {f2} {b} hash {'differently' if kind == 'same' else 'the same'} ({ha} {hb})")
    return why

# ---------- 2. differential run ----------
def differential(cs):
    plan = [(c, b, e, k) for c in cs for b in BUILDS for e in (ENVS if b != "gcc-asan" else ["plain"]) for k in range(REPEAT)]
    results = {}
    with cf.ThreadPoolExecutor(A.jobs) as pool:
        futs = {pool.submit(run, b, e, c[1], c[2], c[3]): (c, b, e, k) for (c, b, e, k) in plan}
        for f in cf.as_completed(futs): results[futs[f]] = f.result()
    report = {"cells": len(cs), "runs": len(plan), "differ": [], "open": [], "sanitizer": [], "timeouts": [], "results": results}
    for c in cs:
        label, cmd, prog, args, mask, sort, known = c
        first = None
        for b in BUILDS:
            for e in (ENVS if b != "gcc-asan" else ["plain"]):
                for k in range(REPEAT):
                    out, err, code = results[(c, b, e, k)]
                    if code == "timeout": report["timeouts"].append(f"{label} [{b} {e}]")
                    if SANITIZER.search(err): report["sanitizer"].append(f"{label} [{b} {e}]: {SANITIZER.search(err).group(0)}")
                    if known:   # compare raw order too, to show the open nondeterminism, but count it apart
                        raw = normal(out, err, code, prog, mask, False)
                        if first is None: first_raw = raw
                        elif raw != first_raw and label not in [o[0] for o in report["open"]]: report["open"].append((label, known, b, e))
                    n = normal(out, err, code, prog, mask, sort)
                    if first is None: first = (n, b, e, k)
                    elif n != first[0]:
                        report["differ"].append((label, f"{first[1]} {first[2]} #{first[3] + 1}", f"{b} {e} #{k + 1}", diff_line(first[0], n)))
    return report

def diff_line(a, b):
    for name, x, y in (("exit", str(a[2]), str(b[2])), ("stdout", a[0], b[0]), ("stderr", a[1], b[1])):
        if x != y:
            xl, yl = x.splitlines(), y.splitlines()
            for i in range(max(len(xl), len(yl))):
                l1 = xl[i] if i < len(xl) else "<end>"; l2 = yl[i] if i < len(yl) else "<end>"
                if l1 != l2: return f"{name} line {i + 1}: {l1[:100]!r} vs {l2[:100]!r}"
            return f"{name} differs"
    return "?"

# ---------- 3. hash soundness ----------
SIG = re.compile(r"^fn (\w+)\((.*)\) -> (.+?)\s*$")
def signatures(path):
    lines = src(path).splitlines(); out = {}
    for i, l in enumerate(lines):
        m = SIG.match(l)
        if not m: continue
        nxt = lines[i + 1] if i + 1 < len(lines) else ""
        params = [x.strip() for x in m.group(2).split(",") if x.strip()]
        types = [x.split(":", 1)[1].strip() if ":" in x else "?" for x in params]
        out[m.group(1)] = (types, nxt.strip().startswith("uses"))
    return out

HASH_CALL_TIMEOUT = 20   # seconds; spin(2**62) would run for years
INPUTS = {"Int": [0, 1, -1, 2, 3, 7, -13, 42, 100, 1000, 65536, 2**31, -(2**40), 2**62],
          "Bool": ["true", "false"],
          "Text": ["", "a", "hello world", "  two  words ", "x\ty", "héllo", "-c", "a.txt", "123", "line\nline"]}

def hash_soundness(files):
    build = BUILDS[0]; groups = {}
    for path in files:
        out, err, code = run(build, "plain", "hash", path, [])
        sigs = signatures(path)
        for m in re.finditer(r"^(\w+)\s+logic ([0-9a-f]+)\s+spec ([0-9a-f]+)", out, re.M):
            fn, h, spec = m.group(1), m.group(2), m.group(3)
            if fn in sigs: groups.setdefault(h, []).append((path, fn, sigs[fn], spec))
    rng = random.Random(20261128)
    checked, unsound, skipped, slow = 0, [], 0, 0
    for h, members in sorted(groups.items()):
        if len({m[0] for m in members}) < 2: continue
        types, eff = members[0][2]
        one_spec = len({m[3] for m in members}) == 1
        if eff or any(t not in INPUTS for t in types) or any(m[2] != members[0][2] for m in members):
            skipped += 1; continue
        checked += 1
        cases = [[str(rng.choice(INPUTS[t])) for t in types] for _ in range(12)] if types else [[]]
        for args in cases:
            # rule S12: the logic hash fixes the value; contracts are in the spec hash, so
            # members whose contracts differ may differ only by stopping at a broken one
            # A broken contract of a function it calls isn't in a member's own spec hash, so
            # that stop is allowed too (rule S16's chains reach callees the same way).
            seen, broke, timed_out = {}, [], False
            for path, fn, _, _ in members:
                # rule S20: a small step budget, so a big input fails soon and is compared, not dropped
                out, err, code = run(build, "plain", "call", path, [fn] + args, opts=["--steps=10000000"], timeout=HASH_CALL_TIMEOUT)
                if code == "timeout": timed_out = True; break
                who = re.search(r"(?:requires|ensures|decreases) '([^']+)' broken: ", err)   # rule S19's too
                if code != 0 and who and (not one_spec or who.group(1) != fn): broke.append(f"{rel(path)} {fn}"); continue
                seen.setdefault((out, code if code == 0 else "failed"), []).append(f"{rel(path)} {fn}")
            if timed_out: slow += 1; continue   # an input too big to run here says nothing either way
            if len(seen) > 1:
                unsound.append((h, args, [(k[0].strip()[:60], v) for k, v in seen.items()])); break
    return checked, skipped, unsound, slow

# ---------- 4. replay ----------
HTTP_REQUESTS = [b"GET / HTTP/1.1\r\nHost: x\r\n\r\n",
                 b"POST /echo HTTP/1.1\r\nHost: x\r\ncontent-length: 9\r\n\r\nname=gabe",
                 b"GET /nope HTTP/1.1\r\nHost: x\r\n\r\n"]

def record_http(build, prog, rec):
    """Run the HTTP server with --record and send it three requests; its port is one
    the system gives out free, so the recording has it as an input like any other."""
    s = socket.socket(); s.bind(("127.0.0.1", 0)); port = s.getsockname()[1]; s.close()
    d = tempfile.mkdtemp(dir=WORK); exe = os.path.join(A.builds, build, "intent-ref")
    pr = subprocess.Popen([exe, "run", f"--record={rec}", prog, str(port), str(len(HTTP_REQUESTS))], cwd=d, env=tool_env(),
                          stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    first = pr.stdout.readline()
    for req in HTTP_REQUESTS:
        c = socket.create_connection(("127.0.0.1", port), timeout=10); c.sendall(req)
        while c.recv(65536): pass
        c.close()
    rest, err = pr.communicate(timeout=A.timeout)
    shutil.rmtree(d, ignore_errors=True)
    return (first + rest).decode("utf-8", "replace"), err.decode("utf-8", "replace"), pr.returncode

def replay(cs):
    runs = [c for c in cs if c[1] == "run"]
    http = os.path.join(ROOT, "examples", "real", "http_server.intent")
    recs = {}
    with cf.ThreadPoolExecutor(A.jobs) as pool:
        futs = {}
        for i, c in enumerate(runs):
            rec = os.path.join(WORK, f"rec-{i}.txt")
            futs[pool.submit(run, BUILDS[0], "plain", "run", c[2], c[3], opts=[f"--record={rec}"])] = (c, rec)
        for f in cf.as_completed(futs): recs[futs[f][0]] = (futs[f][1], f.result())
    if os.path.exists(http):
        c = ("examples/real/http_server.intent run serving 3 requests", "run", http, (), False, False, None)
        rec = os.path.join(WORK, "rec-http.txt")
        recs[c] = (rec, record_http(BUILDS[0], http, rec)); runs.append(c)
    plan = [(c, b, e) for c in runs for b in BUILDS for e in (ENVS if b != "gcc-asan" else ["plain"])]
    results = {}
    with cf.ThreadPoolExecutor(A.jobs) as pool:
        futs = {}
        for (c, b, e) in plan:
            listing = []
            futs[pool.submit(run, b, e, "run", c[2], [], opts=[f"--replay={recs[c][0]}"], files=False, listing=listing)] = (c, b, e, listing)
        for f in cf.as_completed(futs): results[futs[f][:3]] = (f.result(), futs[f][3])
    report = {"programs": len(runs), "runs": len(plan), "differ": [], "wrote": [], "events": 0}
    for c in runs:
        rec, got = recs[c]
        report["events"] += sum(1 for l in open(rec, errors="replace") if l[:1].isdigit()) if os.path.exists(rec) else 0
        want = normal(*got, c[2], False, False)
        for b in BUILDS:
            for e in (ENVS if b != "gcc-asan" else ["plain"]):
                (out, err, code), listing = results[(c, b, e)]
                n = normal(out, err, code, c[2], False, False)
                if n != want: report["differ"].append((c[0], f"{b} {e}", diff_line(want, n)))
                if listing: report["wrote"].append((c[0], f"{b} {e}", listing))
    return report

# ---------- 5. contracts only add failures ----------
UNCHECKED = "unchecked"
def contracts_only_fail(cs):
    todo = [c for c in cs if c[1] in ("run", "test")]
    with cf.ThreadPoolExecutor(A.jobs) as pool:
        futs = {(c, b): pool.submit(run, b, "plain", c[1], c[2], c[3]) for c in todo for b in (BUILDS[0], UNCHECKED)}
        res = {k: f.result() for k, f in futs.items()}
    report = {"programs": len(todo), "stopped": [], "changed": [], "results": res}
    for c in todo:
        ch, un = res[(c, BUILDS[0])], res[(c, UNCHECKED)]
        a, b = normal(*ch, c[2], c[4], c[5]), normal(*un, c[2], c[4], c[5])
        if a == b: continue
        out, err, code = a
        broke = code != 0 and " broken: " in (err + out)
        if broke and (c[1] == "test" or b[0].startswith(out)): report["stopped"].append(c[0])
        else: report["changed"].append((c[0], diff_line(b, a)))
    return report

# ---------- 6. types hold at run time ----------
# The evaluator's own type guards (eval.c, builtins.c, fx.c), and a match no case catches
# (rule S14). A program that passes check must never reach one of them.
TYPE_FAULT = re.compile(r"runtime error: (?:"
    r"constant '[^']*' is declared .* but is |'[^']*' expects .* for '[^']*' but got |'[^']*' promises .* but returned |"
    r"'try' needs a Result or an Option|this statement's value \(|an interpolation hole takes |\S+\.\S+ is \S+, not |"
    r"'with' updates a record, but|'\.\w+' reads a record field|'\+\+' joins two|'\+\+' needs two lists|"
    r"'.*' needs an? \S+, but got|'for' walks a List or a range|expected (?:Int|Bool|Text|List|Dict|a function|a Task|a Listener|a Conn)\b|"
    r"an? \w+ clause must be Bool|this function takes \d+ argument|'[^']*' is not a function|'<' and friends compare Int|"
    r"the body of a 'for' without 'fold' must be Unit|\S+ has no field '|no case matches )")

def types_hold(cs, results):
    # the rule tests that expect a check error are run too: with a checker that misses
    # their error they pass check, and then most of them stop at a type error here
    rejected = [r for r in RULES if expectations(src(r))["check_error"]]
    progs = sorted({c[2] for c in cs if c[1] in ("run", "test")} | set(rejected))
    with cf.ThreadPoolExecutor(A.jobs) as pool:
        checked = dict(zip(progs, pool.map(lambda pr: run(BUILDS[0], "plain", "check", pr, [])[2] == 0, progs)))
        extra = [r for r in rejected if checked[r]]
        results = list(results) + [{((f"{rel(r)} run", "run", r, (), False, False, None), BUILDS[0]): o
                                    for r, o in zip(extra, pool.map(lambda r: run(BUILDS[0], "plain", "run", r, []), extra))}]
    runs, faults = 0, {}
    for res in results:
        for key, (out, err, code) in res.items():
            c = key[0]
            if c[1] not in ("run", "test") or not checked.get(c[2]): continue
            runs += 1
            m = TYPE_FAULT.search(err) or TYPE_FAULT.search(out)
            if m and c[0] not in faults: faults[c[0]] = m.group(0)
    return sum(checked.values()), runs, sorted(faults.items())

# ---------- 7. one written form ----------
def respace(text, seed):
    """the same tokens on the same lines with other spacing: any indent, wider gaps between
    tokens, extra blank lines before items (not next to comments, whose blank lines fmt keeps)"""
    r = random.Random(seed); out = []
    for line in text.split("\n"):
        body = line.lstrip(" ")
        if not body: out.append(""); continue
        if line == body and not body.startswith("--") and out and not out[-1].lstrip().startswith("--") and r.random() < 0.5:
            out.append("")
        ind = " " * r.randint(0, 9) if line != body or body.startswith("=") else ""
        if '"' not in body:
            code, sep, com = body.partition("--")
            body = re.sub(r" +", lambda m: " " * r.randint(1, 3), code) + sep + com
        out.append(ind + body)
    return "\n".join(out)

def one_form():
    """Every program has one written form, and fmt prints it: layout, spacing, comments kept.
    The real programs, the lib and the rule tests are kept in that form, except a rule test that
    says how many lines fmt removes (-- expect fmt-removes: N): its other lines are the form, in
    order. fmt gives every build the same text; that text is a fixed point of fmt; the same file
    printed at widths 40 and 1000, or with its spacing scrambled, comes back to the same text;
    and every function hashes as before."""
    files = sorted([os.path.join(ROOT, "examples", "real", f) for f in os.listdir(os.path.join(ROOT, "examples", "real")) if f.endswith(".intent")]
                   + [os.path.join(LIB, f) for f in os.listdir(LIB) if f.endswith(".intent")] + [r for r in RULES if not expectations(src(r))["check_error"]])
    bad = []; nvar = [0]
    def fmt_copy(path, text):
        """fmt of text put where path is, beside copies of path's sibling modules"""
        d = tempfile.mkdtemp(dir=WORK)
        here = os.path.dirname(path)
        for n in os.listdir(here):
            if n.endswith(".intent"): shutil.copy(os.path.join(here, n), d)
        copy = os.path.join(d, os.path.basename(path)); open(copy, "w").write(text)
        return copy, run(BUILDS[0], "plain", "fmt", copy, [], files=False)
    def one(path):
        why = []; text = src(path); want = expectations(text)["fmt_removes"]
        outs = {b: run(b, "plain", "fmt", path, [], files=False) for b in BUILDS}
        o0 = outs[BUILDS[0]]
        for b, o in outs.items():
            if o[0] != o0[0] or o[2] != o0[2]: why.append(f"fmt in {b} differs from {BUILDS[0]}")
        if o0[2] != 0: return why + [f"fmt exited {o0[2]}: {o0[1].strip()[:160]!r}"]
        form = o0[0]
        if not want and form != text: why.append("not in its written form (fmt changes it)")
        if want:
            have, got = text.splitlines(), form.splitlines(); k = 0; left = []
            for line in have:
                if k < len(got) and line == got[k]: k += 1
                else: left.append(line.strip())
            if k != len(got) or len(left) != want or not all(l.startswith(("decreases ", "use ")) for l in left):
                why.append(f"fmt should only leave out {want} measure line(s), but its form differs: {left[:3]}")
        copy, again = fmt_copy(path, form)
        if again[0] != form: why.append("fmt of fmt's output changes it again")
        h1, h2 = run(BUILDS[0], "plain", "hash", path, [], files=False)[0], run(BUILDS[0], "plain", "hash", copy, [], files=False)[0]
        if h1 != h2: why.append("the hashes change in fmt's form")
        seed = int(hashlib.sha256(rel(path).encode()).hexdigest()[:8], 16)
        variants = []
        for w in ("40", "1000"):
            ow = run(BUILDS[0], "plain", "fmt", path, ["--width=" + w], files=False)
            if ow[2] != 0: why.append(f"fmt at width {w} exited {ow[2]}"); continue
            variants.append((f"printed at width {w}", ow[0]))
            if w == "40": variants.append(("printed at width 40 and respaced", respace(ow[0], seed)))
        variants.append(("respaced", respace(text, seed + 1)))
        for label, v in variants:
            nvar[0] += 1
            vc, back = fmt_copy(path, v)
            if back[2] != 0: why.append(f"{label}, it no longer reads: {back[1].strip()[:120]!r}")
            elif back[0] != form: why.append(f"{label}, it comes back to another form")
            elif run(BUILDS[0], "plain", "hash", vc, [], files=False)[0] != h1: why.append(f"{label}, its hashes change")
        return why
    with cf.ThreadPoolExecutor(A.jobs) as pool:
        for path, why in zip(files, pool.map(one, files)):
            if why: bad.append((rel(path).replace(rel(LIB), "lib"), "; ".join(why)))
    return len(files), nvar[0], bad

# ---------- main ----------
def main():
    t0 = time.time(); lines = []
    def say(s=""): print(s); lines.append(s); sys.stdout.flush()
    say(f"# Intent determinism run\n\nbuilds: {', '.join(BUILDS)}; environments: {', '.join(ENVS)}; repeats: {REPEAT}\n")
    say("## 1. Rule tests\n")
    fails = 0
    for path in RULES:
        bad = {b: rule_test(path, b) for b in BUILDS}
        if any(bad.values()):
            fails += 1
            for b, why in bad.items():
                if why: say(f"- FAIL {rel(path)} [{b}]: {'; '.join(why)}")
    say(f"{len(RULES) - fails} of {len(RULES)} rule tests pass in every build.\n")
    say("## 2. Differential run\n")
    cs = cells(); rep = differential(cs)
    say(f"{rep['cells']} program and command pairs, {rep['runs']} runs.")
    say(f"- unexpected differences: {len(rep['differ'])}")
    for d in rep["differ"][:40]: say(f"  - {d[0]}: {d[1]} vs {d[2]}: {d[3]}")
    say(f"- known open (counted apart): {len(rep['open'])}")
    for o in rep["open"]: say(f"  - {o[0]}: {o[1]} (order changed in {o[2]} {o[3]})")
    say(f"- sanitizer reports: {len(rep['sanitizer'])}")
    for s in rep["sanitizer"][:20]: say(f"  - {s}")
    say(f"- timeouts: {len(rep['timeouts'])}")
    for s in rep["timeouts"][:20]: say(f"  - {s}")
    say("\n## 3. Hash soundness\n")
    files = sorted({c[2] for c in cs if c[1] == "hash"})
    checked, skipped, unsound, slow = hash_soundness(files)
    say(f"{checked} groups of same-hash functions in different files called with the same inputs; {skipped} skipped (effects, or inputs this runner can't make); {slow} inputs dropped because a call ran over {HASH_CALL_TIMEOUT} s.")
    say(f"- groups where one hash gave two results: {len(unsound)}")
    for h, args, seen in unsound: say(f"  - {h} with {args}: {seen}")
    say("\n## 4. Replay\n")
    rp = replay(cs)
    say(f"{rp['programs']} programs recorded once ({rp['events']} events), then replayed {rp['runs']} times across the builds and environments in an empty folder.")
    say(f"- replays that differ from their recording: {len(rp['differ'])}")
    for d in rp["differ"][:40]: say(f"  - {d[0]} [{d[1]}]: {d[2]}")
    say(f"- replays that left files behind: {len(rp['wrote'])}")
    for w in rp["wrote"][:20]: say(f"  - {w[0]} [{w[1]}]: {', '.join(w[2])}")
    say("\n## 5. Contracts only add failures\n")
    if os.path.exists(os.path.join(A.builds, UNCHECKED, "intent-ref")):
        co = contracts_only_fail(cs)
        say(f"{co['programs']} programs run and tested with every contract checked and with none.")
        say(f"- stopped at a broken contract, with the same output up to there: {len(co['stopped'])}")
        for s_ in co["stopped"][:40]: say(f"  - {s_}")
        say(f"- changed by checking contracts: {len(co['changed'])}")
        for d in co["changed"][:40]: say(f"  - {d[0]}: {d[1]}")
        changed = len(co["changed"])
    else:
        say("skipped: no unchecked build (build.sh makes one)."); changed = 1; co = {"results": {}}
    say("\n## 6. Types and matches hold at run time\n")
    ntyped, nruns, faults = types_hold(cs, [rep["results"], co["results"]])
    say(f"{nruns} runs and tests of the {ntyped} programs that pass check, from parts 2 and 5.")
    say(f"- stopped at a type error or an unmatched value that check should have caught: {len(faults)}")
    for label, m in faults[:40]: say(f"  - {label}: {m}")
    say("\n## 7. One written form\n")
    nform, nvariants, notform = one_form()
    say(f"{nform} files (real programs, lib, rule tests) put through fmt in every build, and {nvariants} copies of them printed at other widths or respaced put back through fmt.")
    say(f"- not in their one written form, a copy that comes back to another form, or fmt itself differs: {len(notform)}")
    for f_, why in notform[:40]: say(f"  - {f_}: {why}")
    score = fails + len(rep["differ"]) + len(rep["sanitizer"]) + len(rep["timeouts"]) + len(unsound) + len(rp["differ"]) + len(rp["wrote"]) + changed + len(faults) + len(notform)
    say(f"\n## Score: {score} unexpected (rule failures + differences + sanitizer reports + timeouts + unsound hashes + replay differences + replay writes + changes from contracts + type and match errors at run time + files not in their written form); {len(rep['open'])} known open. {time.time() - t0:.0f} s.")
    if A.out: open(A.out, "w").write("\n".join(lines) + "\n")
    shutil.rmtree(WORK, ignore_errors=True)
    return 1 if score else 0

sys.exit(main())
