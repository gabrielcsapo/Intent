import socket
import sys

REASONS = {200: "OK", 400: "Bad Request", 404: "Not Found", 405: "Method Not Allowed"}


class BadRequest(Exception):
    pass


def is_number(s):
    return s.isascii() and s.isdigit()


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
    for raw in lines[1:]:
        if b":" not in raw:
            raise BadRequest()
        name, value = raw.split(b":", 1)
        headers[name.decode("latin-1").lower()] = value.strip(b" \t").decode("latin-1")

    length = 0
    if "content-length" in headers:
        cl = headers["content-length"]
        if not is_number(cl):
            raise BadRequest()
        length = int(cl)

    body = rest
    while len(body) < length:
        chunk = conn.recv(4096)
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
        code, resp_body = route(method, target, body)
        log = b"%d %s %s" % (code, method, target)
    except BadRequest:
        code, resp_body = 400, b"bad request\n"
        log = b"400 - -"
    head = (
        "HTTP/1.1 %d %s\r\n"
        "content-type: text/plain\r\n"
        "content-length: %d\r\n"
        "connection: close\r\n"
        "\r\n" % (code, REASONS[code], len(resp_body))
    ).encode("ascii")
    try:
        conn.sendall(head + resp_body)
    except OSError:
        pass
    sys.stdout.buffer.write(log + b"\n")
    sys.stdout.buffer.flush()


def main(argv):
    if len(argv) not in (1, 2) or not is_number(argv[0]) or (len(argv) == 2 and not is_number(argv[1])):
        sys.stderr.write("usage: server PORT [N]\n")
        return 2
    port = int(argv[0])
    limit = int(argv[1]) if len(argv) == 2 else None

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
            finally:
                try:
                    conn.shutdown(socket.SHUT_WR)
                except OSError:
                    pass
                conn.close()
            handled += 1
    finally:
        srv.close()
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
