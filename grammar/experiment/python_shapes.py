import ast, sys, hashlib, collections
class Norm(ast.NodeTransformer):
    def __init__(s): s.m = {}
    def n(s, x):
        if x not in s.m: s.m[x] = f"v{len(s.m)}"
        return s.m[x]
    def visit_Name(s, node):
        if node.id in ("len","sum","min","max","None","str","int","Pair","Item","Optional","list","any","all","sorted"): return node
        node.id = s.n(node.id); return node
    def visit_arg(s, node): node.arg = s.n(node.arg); node.annotation = None; return node
    def visit_Expr(s, node):
        if isinstance(node.value, ast.Constant) and isinstance(node.value.value, str): return None
        return s.generic_visit(node)
res = collections.defaultdict(list)
for f in sys.argv[1:]:
    t = ast.parse(open(f).read())
    for fn in ast.parse(open(f).read()).body:
        if isinstance(fn, ast.FunctionDef):
            name = fn.name; fn.returns = None; fn.decorator_list = []; fn.name = "f"
            Norm().visit(fn)
            res[name].append(hashlib.sha1(ast.dump(fn).encode()).hexdigest()[:8])
for k, v in res.items():
    print(k, v, "distinct:", len(set(v)))
