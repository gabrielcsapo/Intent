"""Compare attempts by name-free function hashes.
Intent: logic hashes from intent-ref hash (calls hash the callee's body, not its name).
Python: ast dump with every local and function name erased.
Usage: python3 -I compare.py OUT_DIR"""
import ast, glob, hashlib, os, re, subprocess, sys, collections, itertools
REF = "/home/user/work/intent/exp5/kit/intent-ref"
KEEP = set(dir(__builtins__)) | {"sys", "socket", "os"}

def intent_hashes(path):
    out = subprocess.run([REF, "hash", path], capture_output=True, text=True).stdout
    return {m.group(1): m.group(2) for m in re.finditer(r"^(\S+)\s+logic (\w+)", out, re.M)}

class Norm(ast.NodeTransformer):
    def __init__(s, fnames): s.m, s.f = {}, fnames
    def n(s, x):
        if x in KEEP: return x
        if x in s.f: return "FN"
        if x not in s.m: s.m[x] = f"v{len(s.m)}"
        return s.m[x]
    def visit_Name(s, node): node.id = s.n(node.id); return node
    def visit_arg(s, node): node.arg = s.n(node.arg); node.annotation = None; return node
    def visit_Expr(s, node):
        if isinstance(node.value, ast.Constant) and isinstance(node.value.value, str): return None
        return s.generic_visit(node)

def py_hashes(path):
    t = ast.parse(open(path).read())
    fns = [n for n in ast.walk(t) if isinstance(n, ast.FunctionDef)]
    names = {f.name for f in fns}
    res = {}
    for fn in t.body:
        if isinstance(fn, ast.FunctionDef):
            name = fn.name; fn.returns = None; fn.decorator_list = []; fn.name = "f"
            Norm(names).visit(fn)
            res[name] = hashlib.sha1(ast.dump(fn).encode()).hexdigest()[:16]
    return res

def lines(path):
    return sum(1 for l in open(path) if l.strip() and not l.strip().startswith(("--", "#")))

out = sys.argv[1]
for prog in ("wc", "server"):
    for lang, ext, fn in (("intent", "intent", intent_hashes), ("py", "py", py_hashes)):
        files = sorted(glob.glob(os.path.join(out, f"{lang}_*_{prog}.{ext}")))
        if not files: continue
        H = {os.path.basename(f): fn(f) for f in files}
        allh = collections.Counter(h for d in H.values() for h in set(d.values()))
        print(f"== {prog} / {lang}")
        for f in files:
            b = os.path.basename(f); d = H[b]
            shared = sum(1 for h in set(d.values()) if allh[h] >= 2)
            print(f"  {b}: {len(d)} functions, {lines(f)} code lines, {shared} shared with another attempt")
        common = [h for h, c in allh.items() if c == len(files)]
        print(f"  hashes in all {len(files)}: {len(common)}; in 2+: {sum(1 for c in allh.values() if c >= 2)}; distinct overall: {len(allh)}")
        for h, c in allh.items():
            if c >= 2:
                who = [f"{b.split('_')[1]}:{n}" for b, d in H.items() for n, x in d.items() if x == h]
                print(f"    {c}x {' '.join(who)}")
