# Log

## wc.intent

Before the first check I fixed one thing by eye: my draft test used `\u000b` for
vertical tab, which is not an escape in section 1; changed it to `\v`.

### check 1
```
wc.intent: ok (13 function(s), 3 type(s), 1 test(s), 0 warning(s))
```
Nothing to change. `./intent-ref test wc.intent`: 11 examples and 1 test passed.

Runs (scratch test files in a KIT subfolder, removed at the end): single file, `-l`, repeated `-l`, `-w -c`, two files
with total, a missing file in the middle (message on stderr, exit 1), missing file
only, `-x` / `-` / `--lines` among files (unknown option, exit 2, nothing read),
a 12345-byte file next to a small one (width 5 from the byte total). All as SPEC.md says.

## server.intent

### check 1
```
server.intent: ok (17 function(s), 5 type(s), 0 test(s), 0 warning(s))
```
Nothing to change. `./intent-ref test server.intent`: 19 examples passed.

Runs: `abc`, no arguments, `8080 x` all print `usage: server PORT [N]` and exit 2;
`8080 0` exits 0 at once. With `18731 14` in the background and a python3 client
(scratch script in a KIT subfolder, removed at the end): `GET /`, `GET /hello/ann%20b`,
`POST /echo` with the body split across two sends and a mixed-case padded
Content-Length, the head itself split across three sends, `POST /echo` with no body,
404 for GET and POST, 405 for DELETE and HEAD, and 400 for a double space, `HTTP/2`,
a header line with no `:`, Content-Length `-3` and `abc`. Every response was byte for
byte as SPEC.md says, stdout had one `CODE METHOD TARGET` line per connection
(`400 - -` for the 400s), and the server exited 0 after 14 connections. Without N,
curl got `GET /hello/bob` and a 266 KB `POST /echo` back intact; then I stopped it.

## fmt

`./intent-ref fmt wc.intent --write` and `./intent-ref fmt server.intent --write`
only rewrapped long lines (an `example` call, record literals over 100 columns,
match cases moved under `then`) and re-indented the body of a `for` inside a `let`
and of a call's arguments inside a `let`. Both files pass `check` again after it
(same counts, 0 warnings) and their tests still pass.

## Summary

Check runs before first pass: wc.intent 1 (passed on the first run), server.intent 1 (passed on the first run).
Unclear rules or messages: none of check's messages came up; it was unclear whether rule 18's "one part with effects" lets a multi-line `match` or `if` with an effect stand as a statement in a `do` block (it does), and whether a two-case `match` on an Option that does more than return the value (route's strip_prefix match) would be pushed to `option.map`/`unwrap_or` (it was not).
Guessed at in GRAMMAR.md: whether a `decreases` measure must be >= 0 on the first call too (I added a `requires` and trimmed the body so it always is); whether `try` may sit in a `do` block nested inside a `match` case (it may); what a `for ... do` without `fold` evaluates to (taken as Unit, from the example); and, from SPEC.md rather than the grammar, that error messages go to stderr per section 9's convention and that an empty method or target, a bad N, extra arguments, or a peer closing before the head or body is complete all count as 400 or usage errors.
