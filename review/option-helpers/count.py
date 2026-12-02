"""Count hand-written matches that one of the new helpers stands for.
A match is taken as its 'case' lines up to the next 'end' at the match's indent; only
two-case matches whose cases are one line each are counted (that is what the laws name)."""
import re, sys, collections
CASE = re.compile(r"^\s*case (.+?) then (.*)$")
def matches(lines):
    i = 0
    while i < len(lines):
        m1 = CASE.match(lines[i])
        if m1 and i + 1 < len(lines):
            m2 = CASE.match(lines[i + 1])
            prev = CASE.match(lines[i - 1]) if i else None
            nxt = CASE.match(lines[i + 2]) if i + 2 < len(lines) else None
            if m2 and not prev and not nxt:
                yield i, (m1.group(1).strip(), m1.group(2).strip()), (m2.group(1).strip(), m2.group(2).strip())
                i += 2; continue
        i += 1
def kind(a, b):
    for (p, e), (q, f) in ((a, b), (b, a)):
        ms = re.fullmatch(r"Some\((\w+)\)", p)
        if ms and q == "None":
            x = ms.group(1)
            if f == "None":
                if e.startswith("Some(") : return "option.map"
                if e.startswith("Ok(") or e.startswith("Err("): return None
                return "option.and_then?"
            if e == f"Ok({x})" and f.startswith("Err("): return "option.ok_or"
            if e == x: return "option.unwrap_or"
        mo = re.fullmatch(r"Ok\((\w+)\)", p); me = re.fullmatch(r"Err\((\w+)\)", q)
        if mo and me:
            x, y = mo.group(1), me.group(1)
            if f == f"Err({y})" and e.startswith("Ok(") and e != f"Ok({x})": return "outcome.map"
            if e == f"Ok({x})" and f.startswith("Err(") and f != f"Err({y})": return "outcome.map_err"
    return None
tot = collections.Counter(); files = collections.Counter()
for path in sys.argv[1:]:
    lines = open(path).read().split("\n"); seen = set()
    for i, a, b in matches(lines):
        k = kind(a, b)
        if k: tot[k] += 1; seen.add(k)
        if k and "-v" in sys.argv[0:0]: pass
    for k in seen: files[k] += 1
for k in sorted(tot): print(f"{k:20} {tot[k]:3} in {files[k]:2} files")
