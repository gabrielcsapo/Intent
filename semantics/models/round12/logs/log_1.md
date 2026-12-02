# Log

## wc.intent

Before the first check I replaced a test input I had written as `"\u{0}"`, which is not one of the escapes in GRAMMAR.md section 1. I changed it to `" a\tb\r\nc\v\fd "`, which expects 4 words. No check had run yet.

- check run 1: `wc.intent: ok (11 function(s), 4 type(s), 1 test(s), 0 warning(s))`. There were no errors or warnings, so nothing changed.
- `test`: 6 examples and 1 test passed.
- I ran it by hand on small files: one file, `-l`, `-w -c`, two and three files, a missing file in the list, a missing file alone, `-x`, `-`, repeated flags, an empty file, and `-l` on two files where the width comes from the total bytes. I checked the output against the spec, and against the system `wc` for the multi-file cases. Every case matched.
- `fmt --write`: it split the long `example row(...)` call into one argument per line and indented the two `for ... fold` bodies inside `let` one more level. After that, check reported ok with 0 warnings, test passed, and a second `fmt` changed nothing.

## server.intent

- check run 1: `server.intent: ok (19 function(s), 6 type(s), 0 test(s), 0 warning(s))`. There were no errors or warnings, so nothing changed.
- `test`: 16 examples passed.
- `run server.intent abc` and `run server.intent` with no port each printed `usage: server PORT [N]` and exited 2.
- I ran `run server.intent PORT 12` in the background and sent it 12 requests from python3:
  - GET `/`
  - GET `/hello/NAME` with `%20` and `?`
  - POST `/echo` with the body sent in two pieces
  - POST `/echo` with a lowercase, padded Content-Length and extra bytes after the body
  - POST `/echo` with no Content-Length
  - GET of an unknown target, giving 404
  - DELETE, giving 405
  - four kinds of 400: an `HTTP/2.0` version, a double space in the request line, a header with no `:`, and a Content-Length of `-3`
  - a request whose head arrived in four pieces, splitting the `\r\n\r\n`

  Every response and every stdout line matched the spec, and the server exited 0 after 12 connections.
- In forever mode (no N), curl got the right response bytes for GET `/hello/x`. A 400 KB POST `/echo` came back byte-identical, and PUT gave 405. I stopped the server with pkill.
- `fmt --write`:
  - It removed the `_` digit separators from `1_048_576` and `65_536`.
  - It moved a `option.map(...)` case body, a nested `match` after `then`, and a long `if` after `then` onto their own lines.
  - After that, check reported ok with 0 warnings, test passed, and a second `fmt` changed nothing.

## Summary

- Check runs before the first pass: wc.intent needed 1, and server.intent needed 1.
- Unclear rules or messages: rule 272 says to write `option.and_then` rather than the two-case `match` it stands for, but `check` accepted my `case Some(x) then ...; case None then None` matches. Some of them hold effectful calls (net.read, read_body), and others recurse (header_length). So it is unclear whether that convention is enforced at all, or only for pure matches. I could not tell whether the explicit `decreases` on `read_head` and `read_body` is one of the measures `check` "works out" and warns about. It gave no warning, so I kept them. I also could not tell whether `serve_count`'s `if left > 0` countdown needs one; I left it out and got no complaint.
- Guesses about GRAMMAR.md and the spec:
  - The spec says "print" for the `wc: ...` and `usage: ...` messages. I sent them to standard error, following the section 9 convention and real wc.
  - In `server PORT N`, a non-numeric N is also treated as a usage error.
  - The last Content-Length header wins.
  - An empty method or target in the request line is a 400.
  - A peer that closes before the blank line gets a 400 and counts as a handled connection.
  - A body cut short by the peer closing is echoed as it arrived.
  - The log line is printed after the write and before the close.
  - I assumed that `net.read(conn, max)` never returns more than `max` bytes, because the `decreases` measures depend on it.
  - fmt drops `_` digit separators, even though section 1 allows them in int literals.
