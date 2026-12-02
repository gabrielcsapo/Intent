import socket
import sys

REASONS = {200: "OK", 400: "Bad Request", 404: "Not Found", 405: "Method Not Allowed"}


class BadRequest(Exception):
    pass


def is_uint(s):
    return s != "" and all("0" <= ch <= "9" for ch in s)


def read_request(conn):
    """Return (method, target, body) as bytes; raise BadRequest on malformed input."""
    buf = b""
    while b"\r\n\r\n" not in buf:
        chunk = conn.recv(65536)
        if not chunk:
            raise BadRequest()
        buf += chunk
    head, rest = buf.split(b"\r\n\r\n", 1)
    lines = head.split(b"\r\n")

    parts = lines[0].split(b" ")
    if len(parts) != 3 or any(p == b"" for p in parts) or not parts[2].startswith(b"HTTP/1."):
        raise BadRequest()
    method, target, _version = parts

    length = None
    for line in lines[1:]:
        if b":" not in line:
            raise BadRequest()
        name, value = line.split(b":", 1)
        if name.strip().lower() == b"content-length":
            value = value.strip().decode("latin-1")
            if not is_uint(value):
                raise BadRequest()
            length = int(value)

    body = b""
    if length:
        body = rest
        while len(body) < length:
            chunk = conn.recv(65536)
            if not chunk:
                raise BadRequest()
            body += chunk
        body = body[:length]
    return method, target, body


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
    conn.sendall(head + resp_body)
    sys.stdout.buffer.write(log + b"\n")
    sys.stdout.buffer.flush()


def main(argv):
    if len(argv) not in (1, 2) or not all(is_uint(a) for a in argv):
        print("usage: server PORT [N]")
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
