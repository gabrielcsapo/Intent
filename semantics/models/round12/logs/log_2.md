# Log

## wc.intent

### check run 1 (wc.intent)
Command: `./intent-ref check wc.intent`
Output:
```
wc.intent: ok (11 function(s), 4 type(s), 0 test(s), 0 warning(s))
```
No errors or warnings; nothing to change. `./intent-ref test wc.intent`: 5 examples, 5 passed.
Ran by hand on sample files (one file, several files, -l/-w/-c in any order and repeated, a missing file
in the middle, unknown options `-x` and `-`, a 12345-byte file for column width): output and exit codes
matched the spec.

## server.intent

### check run 1 (server.intent)
Command: `./intent-ref check server.intent`
Output:
```
server.intent: ok (17 function(s), 5 type(s), 0 test(s), 0 warning(s))
```
No errors or warnings; nothing to change. `./intent-ref test server.intent`: 18 examples, 18 passed.
Ran `server 18471 13` in the background and drove it with a python3 client: GET /, GET /hello/NAME
(with %20 and a query kept as is), POST /echo with the body split across two sends, a mixed-case
Content-Length with padding and extra bytes past the body, 404, 405, 400 for HTTP/2.0, a double space,
a header with no colon and a non-numeric Content-Length, a head sent in five pieces, POST with no
Content-Length, and a 200000-byte body. All responses and the stdout log lines matched the spec, and the
server exited 0 after 13 connections. Also checked: forever mode with curl, `server 18473 0` exits 0,
and `server abc`, `server` and `server 8080 x` print the usage line and exit 2.

## Formatting
`./intent-ref fmt wc.intent --write` and `./intent-ref fmt server.intent --write`: only line breaks
changed (a long `let ... = if`, a long `case ... then`, the `bad_request` record, the `option.map`
lambda, and `else if` became `else` + an indented `if`).

### check run 2 (wc.intent, after fmt)
```
wc.intent: ok (11 function(s), 4 type(s), 0 test(s), 0 warning(s))
```
### check run 2 (server.intent, after fmt)
```
server.intent: ok (17 function(s), 5 type(s), 0 test(s), 0 warning(s))
```
Tests passed again (5 and 18) and both programs gave the same output as before formatting.

## Summary
- Check runs before first pass: wc.intent 1, server.intent 1 (2 each in total, the second after fmt).
- Unclear: the spec says "print" for the `wc: ...` error lines and the server usage line without naming the stream; I followed GRAMMAR's convention (standard error). It is also unclear whether an empty part in the request line (e.g. a leading space) is a 400; I treated it as one. No checker message was unclear because none appeared.
- Guessed: whether `decreases` must hold (>= 0) on the first call as well as on recursive ones (I wrapped the body measure in `int.max(0, ...)` and capped each socket read so the head measure never goes negative); whether `serve_count`'s countdown under `left > 0` would be worked out by `check` (it was: no warning, no decreases needed); what to do when the peer closes or a read fails before the head or body is complete (I answer 400); and, for wc with no FILE arguments, nothing is specified (it prints nothing and exits 0).
