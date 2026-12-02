"""Behaviour test for the whole-program experiment.
Usage: python3 -I behave.py OUT_DIR
Runs every attempt in OUT_DIR (intent_N_*.intent, py_N_*.py) against the spec.
Error lines may go to stdout or stderr (the spec doesn't say); both are merged
into one stream, and where they went is recorded separately."""
import os, socket, subprocess, sys, time, glob, re

REF = os.environ.get('INTENT_REF', 'intent-ref')
WS = b" \t\n\r\v\f"
TMP = os.environ.get('INTENT_TMP', '/tmp/intent_behave')
os.makedirs(TMP, exist_ok=True)

def cmd(path, args):
    if path.endswith(".py"):
        return ["python3", "-I", "-u", path] + args
    return [REF, "run", path] + args

# ---------- wc ----------
FILES = {
    "a.txt": b"hello world\nsecond line here\n",
    "b.txt": b"no newline at end",
    "c.txt": b"",
    "d.txt": b"  tabs\tand\vvertical\fform\r\nfeeds  \n\n\n" * 40,
    "e.txt": (b"lorem ipsum dolor sit amet " * 37 + b"\n") * 300,
}
for n, d in FILES.items():
    open(os.path.join(TMP, n), "wb").write(d)

def words(d):
    n, inw = 0, False
    for ch in d:
        if ch in WS: inw = False
        elif not inw: inw, n = True, n + 1
    return n

def ref_wc(args):
    flags, files = [], []
    for a in args:
        if a in ("-l", "-w", "-c"): flags.append(a[1])
        elif a.startswith("-"): return f"wc: unknown option '{a}'\n", 2
        else: files.append(a)
    keys = [k for k in "lwc" if k in flags] or list("lwc")
    data = {}
    for f in files:
        p = os.path.join(TMP, f)
        if os.path.exists(p): data[f] = open(p, "rb").read()
    tot = sum(len(d) for d in data.values())
    w = 1 if len(keys) == 1 and len(files) == 1 else max(1, len(str(tot)))
    def cnt(d): return {"l": d.count(b"\n"), "w": words(d), "c": len(d)}
    out, T, bad = "", {"l": 0, "w": 0, "c": 0}, False
    for f in files:
        if f not in data:
            out += f"wc: {f}: No such file or directory\n"; bad = True; continue
        c = cnt(data[f])
        for k in T: T[k] += c[k]
        out += " ".join([str(c[k]).rjust(w) for k in keys] + [f]) + "\n"
    if len(files) > 1:
        out += " ".join([str(T[k]).rjust(w) for k in keys] + ["total"]) + "\n"
    return out, 1 if bad else 0

WC_CASES = [
    ["a.txt"], ["-l", "a.txt"], ["-w", "a.txt"], ["-c", "a.txt"],
    ["b.txt"], ["c.txt"], ["d.txt"], ["e.txt"],
    ["a.txt", "b.txt"], ["-l", "a.txt", "e.txt"], ["a.txt", "-w", "d.txt", "-l"],
    ["-c", "-c", "e.txt"], ["-c", "-l", "-w", "a.txt", "b.txt", "c.txt", "d.txt", "e.txt"],
    ["missing.txt"], ["a.txt", "missing.txt", "b.txt"], ["-l", "missing.txt"],
    ["-x", "a.txt"], ["a.txt", "--help"], ["-lw", "a.txt"], ["-"],
]

def run_wc(path):
    fails, stderr_used = [], False
    for args in WC_CASES:
        exp, code = ref_wc(args)
        p = subprocess.run(cmd(path, args), cwd=TMP, capture_output=True, timeout=60)
        if p.stderr: stderr_used = True
        got = (p.stdout + p.stderr).decode("latin-1")
        # order: compare as multiset of lines only when stderr was used
        same = got == exp or (p.stderr and sorted(got.splitlines()) == sorted(exp.splitlines()))
        if not same or p.returncode != code:
            fails.append((args, exp, code, got, p.returncode))
    return fails, stderr_used

# ---------- server ----------
def R(code, body):
    reason = {200: "OK", 400: "Bad Request", 404: "Not Found", 405: "Method Not Allowed"}[code]
    return (f"HTTP/1.1 {code} {reason}\r\ncontent-type: text/plain\r\n"
            f"content-length: {len(body)}\r\nconnection: close\r\n\r\n").encode() + body

# (name, list of chunks to send, expected response, expected log line)
SRV_CASES = [
    ("root", [b"GET / HTTP/1.1\r\nHost: x\r\n\r\n"], R(200, b"hello\n"), "200 GET /"),
    ("hello", [b"GET /hello/world HTTP/1.1\r\n\r\n"], R(200, b"hello, world\n"), "200 GET /hello/world"),
    ("hello-path", [b"GET /hello/a/b HTTP/1.0\r\n\r\n"], R(200, b"hello, a/b\n"), "200 GET /hello/a/b"),
    ("echo", [b"POST /echo HTTP/1.1\r\nContent-Length: 5\r\n\r\nabcde"], R(200, b"abcde"), "200 POST /echo"),
    ("echo-split", [b"POST /echo HTTP/1.1\r\ncontent-length:  11 \r\n\r\nhel", b"lo world"], R(200, b"hello world"), "200 POST /echo"),
    ("echo-empty", [b"POST /echo HTTP/1.1\r\n\r\n"], R(200, b""), "200 POST /echo"),
    ("echo-crlf-body", [b"POST /echo HTTP/1.1\r\nCONTENT-LENGTH: 6\r\n\r\na\r\n\r\nb"], R(200, b"a\r\n\r\nb"), "200 POST /echo"),
    ("404-get", [b"GET /nope HTTP/1.1\r\n\r\n"], R(404, b"not found: /nope\n"), "404 GET /nope"),
    ("404-post", [b"POST /other HTTP/1.1\r\n\r\n"], R(404, b"not found: /other\n"), "404 POST /other"),
    ("404-get-echo", [b"GET /echo HTTP/1.1\r\n\r\n"], R(404, b"not found: /echo\n"), "404 GET /echo"),
    ("405-put", [b"PUT / HTTP/1.1\r\n\r\n"], R(405, b"method not allowed\n"), "405 PUT /"),
    ("405-delete", [b"DELETE /echo HTTP/1.1\r\n\r\n"], R(405, b"method not allowed\n"), "405 DELETE /echo"),
    ("400-garbage", [b"GARBAGE\r\n\r\n"], R(400, b"bad request\n"), "400 - -"),
    ("400-version", [b"GET / HTTP/2.0\r\n\r\n"], R(400, b"bad request\n"), "400 - -"),
    ("400-four-parts", [b"GET / HTTP/1.1 extra\r\n\r\n"], R(400, b"bad request\n"), "400 - -"),
    ("400-double-space", [b"GET  / HTTP/1.1\r\n\r\n"], R(400, b"bad request\n"), "400 - -"),
    ("400-header", [b"GET / HTTP/1.1\r\nNoColonHere\r\n\r\n"], R(400, b"bad request\n"), "400 - -"),
    ("400-cl-word", [b"POST /echo HTTP/1.1\r\nContent-Length: abc\r\n\r\n"], R(400, b"bad request\n"), "400 - -"),
    ("400-cl-neg", [b"POST /echo HTTP/1.1\r\nContent-Length: -1\r\n\r\n"], R(400, b"bad request\n"), "400 - -"),
]

def request(port, chunks):
    s = socket.create_connection(("127.0.0.1", port), timeout=5)
    for i, c in enumerate(chunks):
        s.sendall(c)
        if i + 1 < len(chunks): time.sleep(0.05)
    data = b""
    try:
        while True:
            b = s.recv(65536)
            if not b: break
            data += b
    except socket.timeout:
        data += b"<timeout>"
    s.close()
    return data

def run_server(path, port):
    fails = []
    # bad port
    p = subprocess.run(cmd(path, ["abc"]), capture_output=True, timeout=30)
    got = (p.stdout + p.stderr).decode("latin-1")
    if got != "usage: server PORT [N]\n" or p.returncode != 2:
        fails.append(("bad-port", got, p.returncode))
    n = len(SRV_CASES)
    proc = subprocess.Popen(cmd(path, [str(port), str(n + 1)]), stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    for _ in range(200):
        try:
            socket.create_connection(("127.0.0.1", port), timeout=0.2).close()
            break
        except OSError:
            time.sleep(0.05)
    else:
        proc.kill(); return [("did-not-listen",)], 0
    # the probe above used one connection
    fails.append(None)
    for name, chunks, exp, _ in SRV_CASES:
        got = request(port, chunks)
        if got != exp: fails.append((name, exp, got))
    try:
        out, err = proc.communicate(timeout=10)
    except subprocess.TimeoutExpired:
        proc.kill(); out, err = proc.communicate()
        fails.append(("did-not-exit-after-N",))
    lines = out.decode("latin-1").splitlines()
    # first connection was the probe (closed without a request): any line for it is accepted
    exp_lines = [c[3] for c in SRV_CASES]
    if lines[-len(exp_lines):] != exp_lines:
        fails.append(("log", exp_lines, lines))
    if proc.returncode != 0: fails.append(("exit", proc.returncode))
    return [f for f in fails if f], len(lines) - len(exp_lines)

if __name__ == "__main__":
    out = sys.argv[1]
    port = 20100
    for f in sorted(glob.glob(os.path.join(out, "*_wc.*"))):
        fails, se = run_wc(os.path.abspath(f))
        print(f"{os.path.basename(f)}: {len(WC_CASES)-len(fails)}/{len(WC_CASES)} wc cases pass; errors on {'stderr' if se else 'stdout'}")
        for x in fails: print("   FAIL", x[0], "expected", repr(x[1]), x[2], "got", repr(x[3][:300]), x[4])
    for f in sorted(glob.glob(os.path.join(out, "*_server.*"))):
        port += 1
        fails, probe_lines = run_server(os.path.abspath(f), port)
        total = len(SRV_CASES) + 1
        print(f"{os.path.basename(f)}: {total-len(fails)}/{total} server checks pass; probe connection logged {probe_lines} line(s)")
        for x in fails: print("   FAIL", repr(x)[:400])
