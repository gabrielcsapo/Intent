# Log

## wc.intent

### check run 1 (wc.intent)
```
wc.intent: ok (14 function(s), 3 type(s), 0 test(s), 0 warning(s))
```
Passed on the first run; nothing changed.

## server.intent

### check run 1 (server.intent)
```
server.intent: ok (20 function(s), 6 type(s), 0 test(s), 0 warning(s))
```
Passed on the first run; nothing changed.

## Testing (not check runs)

- `./intent-ref test wc.intent`: 11 examples, 11 passed. `./intent-ref test server.intent`: 18 examples, 18 passed.
- wc compared with GNU wc on several files (lines/words/bytes, `-l`/`-w`/`-c` in any order and repeated, missing files, empty file, no trailing newline, a 12345-byte random binary file). All matched except the word count on the binary file, where GNU wc (locale-dependent) said 278 and mine said 282; a Python count with the spec's six whitespace bytes also gives 282, so mine follows the spec. Unknown options (`-x`, `-q`, `-`) print `wc: unknown option 'ARG'` and exit 2.
- server run with `server PORT 14` and a Python client sending 14 requests, some split across several writes (head split mid-line, body arriving after the head, extra bytes past Content-Length): 200 for `/`, `/hello/NAME`, `/hello/` and `POST /echo`, 404, 405, and 400 for a double space, `HTTP/2.0`, a header line with no `:`, `Content-Length: -1` and `abc`. Printed log lines and exit 0 as specified. Without N it ran forever (stopped by timeout) and echoed three 102400-byte bodies; curl also worked. `server abc`, `server` and `server 80 x` print the usage line and exit 2.

## fmt

`./intent-ref fmt wc.intent --write` and `./intent-ref fmt server.intent --write`, both "written in its one form". Changes: in wc, a two-line `example` was joined onto one line (it is over 100 columns, so the 100-column rule does not seem to apply to examples); in server, `else if` became `else` + an indented `if`, a lambda's record body moved onto its own line, and a long record literal was split one field per line.

### check run 2 (wc.intent, after fmt)
```
wc.intent: ok (14 function(s), 3 type(s), 0 test(s), 0 warning(s))
```
### check run 2 (server.intent, after fmt)
```
server.intent: ok (20 function(s), 6 type(s), 0 test(s), 0 warning(s))
```
Tests were rerun and the server client run repeated after fmt, with identical results.

## Summary

- Check runs before the first pass: wc.intent 1, server.intent 1. Neither printed an error or warning.
- Unclear rules or messages: I saw no error messages, so I can't judge any. The rule most likely to cause trouble was S19's inferred measure ("counts an Int down under a condition that keeps it at 0 or more"). It wasn't clear whether `left == 0` counts as such a condition, so I wrote `left > 0`. It also wasn't clear whether an effectful `for ... fold` that appends (`acc ++ [load(path)]`) would be flagged by the `map_loop` law; it wasn't.
- Guesses about GRAMMAR.md: (1) Whether a `decreases` may go negative on the final call. I clamped the body-read measure with `int.max(..., 0)` and only recurse while the head buffer stays under the limit. (2) Whether `else if` is accepted as written. It is, but fmt rewrites it as a nested `if`. (3) What a `for` with no `fold` evaluates to: I assumed `Unit`, based on examples/scheduler.intent. (4) Spec gaps, decided by me: wc's error lines go to stderr; wc with no file arguments prints nothing and exits 0; the server doesn't trim header names; a request line with an empty method or target, a head over 64 KiB, and a peer that closes before the head or the full body arrives all get 400; an N that isn't a number gets the usage line and exit 2.
