import socket
import sys

REASONS = {200: "OK", 400: "Bad Request", 404: "Not Found", 405: "Method Not Allowed"}


class BadRequest(Exception):
    pass


def read_request(conn):
    """Return (method, target, body). Raise BadRequest on malformed input."""
    buf = b""
    while b"\r\n\r\n" not in buf:
        chunk = conn.recv(4096)
        if not chunk:
            raise BadRequest()
        buf += chunk
    head, rest = buf.split(b"\r\n\r\n", 1)
    lines = head.decode("latin-1").split("\r\n")

    parts = lines[0].split(" ")
    if len(parts) != 3 or not parts[0] or not parts[1] or not parts[2].startswith("HTTP/1."):
        raise BadRequest()
    method, target, _version = parts

    headers = {}
    for hl in lines[1:]:
        if ":" not in hl:
            raise BadRequest()
        name, value = hl.split(":", 1)
        headers[name.strip().lower()] = value.strip()

    length = 0
    if "content-length" in headers:
        cl = headers["content-length"]
        if not cl or not all("0" <= ch <= "9" for ch in cl):
            raise BadRequest()
        length = int(cl)

    body = rest
    while len(body) < length:
        chunk = conn.recv(min(65536, length - len(body)))
        if not chunk:
            raise BadRequest()
        body += chunk
    return method, target, body[:length]


def route(method, target, body):
    if method == "GET":
        if target == "/":
            return 200, b"hello\n"
        if target.startswith("/hello/"):
            return 200, ("hello, " + target[len("/hello/"):] + "\n").encode("latin-1")
        return 404, ("not found: " + target + "\n").encode("latin-1")
    if method == "POST":
        if target == "/echo":
            return 200, body
        return 404, ("not found: " + target + "\n").encode("latin-1")
    return 405, b"method not allowed\n"


def handle(conn):
    try:
        method, target, body = read_request(conn)
        code, resp_body = route(method, target, body)
        log = "%d %s %s" % (code, method, target)
    except BadRequest:
        code, resp_body = 400, b"bad request\n"
        log = "400 - -"
    head = (
        "HTTP/1.1 %d %s\r\n"
        "content-type: text/plain\r\n"
        "content-length: %d\r\n"
        "connection: close\r\n"
        "\r\n" % (code, REASONS[code], len(resp_body))
    ).encode("latin-1")
    conn.sendall(head + resp_body)
    sys.stdout.buffer.write((log + "\n").encode("latin-1"))
    sys.stdout.buffer.flush()


def is_number(s):
    return s != "" and all("0" <= ch <= "9" for ch in s)


def main(args):
    if len(args) not in (1, 2) or not all(is_number(a) for a in args):
        print("usage: server PORT [N]")
        return 2
    port = int(args[0])
    limit = int(args[1]) if len(args) == 2 else None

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
                    conn.shutdown(socket.SHUT_RDWR)
                except OSError:
                    pass
                conn.close()
            handled += 1
    finally:
        srv.close()
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
