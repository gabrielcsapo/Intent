import re
import socket
import sys

REASONS = {200: "OK", 400: "Bad Request", 404: "Not Found", 405: "Method Not Allowed"}
DIGITS = re.compile(rb"[0-9]+\Z")


class BadRequest(Exception):
    pass


def read_request(conn):
    buf = b""
    while b"\r\n\r\n" not in buf:
        chunk = conn.recv(4096)
        if not chunk:
            raise BadRequest()
        buf += chunk
    head, rest = buf.split(b"\r\n\r\n", 1)
    lines = head.split(b"\r\n")
    parts = lines[0].split(b" ")
    if len(parts) != 3 or not all(parts) or not parts[2].startswith(b"HTTP/1."):
        raise BadRequest()
    method, target, _version = parts
    headers = {}
    for hl in lines[1:]:
        if b":" not in hl:
            raise BadRequest()
        name, value = hl.split(b":", 1)
        headers[name.strip().lower()] = value.strip()
    length = 0
    if b"content-length" in headers:
        cl = headers[b"content-length"]
        if not DIGITS.match(cl):
            raise BadRequest()
        length = int(cl)
    body = rest
    while len(body) < length:
        chunk = conn.recv(65536)
        if not chunk:
            break
        body += chunk
    return method, target, body[:length]


def route(method, target, body):
    if method == b"GET":
        if target == b"/":
            return 200, b"hello\n"
        if target.startswith(b"/hello/"):
            return 200, b"hello, " + target[len(b"/hello/"):] + b"\n"
        return 404, b"not found: " + target + b"\n"
    if method == b"POST":
        if target == b"/echo":
            return 200, body
        return 404, b"not found: " + target + b"\n"
    return 405, b"method not allowed\n"


def handle(conn):
    try:
        method, target, body = read_request(conn)
        code, resp = route(method, target, body)
        log = "%d %s %s" % (code, method.decode("latin-1"), target.decode("latin-1"))
    except BadRequest:
        code, resp = 400, b"bad request\n"
        log = "400 - -"
    head = (
        "HTTP/1.1 %d %s\r\n"
        "content-type: text/plain\r\n"
        "content-length: %d\r\n"
        "connection: close\r\n"
        "\r\n" % (code, REASONS[code], len(resp))
    ).encode("ascii")
    conn.sendall(head + resp)
    sys.stdout.write(log + "\n")
    sys.stdout.flush()


def main(argv):
    if not argv or len(argv) > 2 or not argv[0].isascii() or not argv[0].isdigit():
        print("usage: server PORT [N]")
        return 2
    port = int(argv[0])
    limit = None
    if len(argv) == 2:
        if not argv[1].isascii() or not argv[1].isdigit():
            print("usage: server PORT [N]")
            return 2
        limit = int(argv[1])
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", port))
    srv.listen(16)
    handled = 0
    try:
        while limit is None or handled < limit:
            conn, _ = srv.accept()
            try:
                handle(conn)
            except OSError:
                pass
            finally:
                try:
                    conn.close()
                except OSError:
                    pass
            handled += 1
    finally:
        srv.close()
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
