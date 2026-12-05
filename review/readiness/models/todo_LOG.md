# todo.intent: build log

Sources read: GRAMMAR.md and lib/*.intent only.

## Check rounds

- Round 1, `./intent-ref check todo.intent`: `todo.intent: ok (25 function(s), 4 type(s), 5 test(s), 0 warning(s))`.
  **First clean check: round 1.** No check errors at any point.
- `./intent-ref test todo.intent`, first run: 33 examples and 5 tests passed, 0 failed.
- `./intent-ref check --strict`: 20 warnings, one per function with no `ensures`
  (for example `todo.intent:36:1: warning: 'escape' has no 'ensures', so nothing says what it promises`).
  I left these alone. Strict mode is opt-in, and most of these functions have no useful `ensures`.
- `./intent-ref fmt` changed the layout in about 10 places (indentation of continued `++`,
  `if` after `case ... then`, and lambda bodies), so I ran `fmt --write`. Check and test still pass,
  and `fmt` is idempotent on the result.

## Errors hit

- check: none.
- test: none on the real file.
- run: none. Every error the program printed was one it was meant to print.
- A mutation experiment (see below) produced these expected test failures:
  `FAIL  example of escape: escape("a\tb%c") == "a%09b%25c"` and
  `FAIL  a file with one item round-trips / counterexample: next_id = 2 finished = true label = "\n"`.

## Things I had to guess (the docs didn't say)

1. **What `forall` can generate.** The docs say only "generates inputs for each parameter by type".
   I guessed that `Text`, `Bool`, `Int` and `List[Text]` all work. They do (200 inputs each).
   I didn't try a record type as a `forall` parameter. To be safe I built records inside the test body.
2. **How adversarial the `Text` generator is.** It is not very adversarial. In a mutation test I
   removed the `%` -> `%25` escaping, which breaks round-tripping for any text containing
   `%09`/`%0A`/`%25`. The `forall` round-trip properties still **passed** (200 inputs). Only the
   hand-written example caught the bug. Breaking newline escaping was caught, with shrinking to
   `label = "\n"`. So I added an explicit example, `unescape(escape("50%09 and %0A%%25"))`. The docs
   don't say which bytes or substrings the generator favours.
3. **Whether a constructor can be passed as a function value** (`outcome.map(r, MarkDone)`).
   The docs don't say. I wrote `fn (id: Int) -> Command = MarkDone(id)` instead.
4. **Whether a text literal can be a pattern inside a list pattern** (`case ["todo 1", next_line, ..rest]`).
   The pattern grammar suggests yes, and it worked.
5. **Whether `["add", ..words]` matches `["add"]` with `words = []`.** I assumed yes and handle
   the empty text in `add_command`. It works.
6. **Whether a `test` body can be a `do` block with `let`s.** The docs say only "a pure Bool expression".
   It works.
7. **Whether a constructor may be named `List`.** I assumed it would clash with the core type and named it `ShowList`.
   Untested.
8. **Whether `open` is a reserved word.** It isn't in the keyword list, and using it as a local worked.
9. **The program's behaviour where the spec is silent.** `done` and `remove` print nothing on
   success. `done` on an item that is already done succeeds. `add` with empty or whitespace-only
   text is an error. Every error is prefixed `todo: ` and exits 1. Extra arguments to
   `list`/`stats` give a usage error.
10. **What a missing `todo.db` looks like to `fs.read_text`.** It gives an `Err(Text)`, but the docs
    don't document the error text, so I can't tell "missing" from "unreadable". I treat any read
    error as an empty list.
11. **`INTENT_LIB`.** It was not needed when running from kitB. For the transcript I ran from the
    `run/` subfolder with `INTENT_LIB=../lib` set as a precaution, and I didn't test without it.

## What the language or library lacked, and the workarounds

- **No `fs.exists`, and no structured error from `fs.read_text`.** I can't tell a missing file from a
  permission error, so an unreadable `todo.db` is silently treated as empty. The next write may then
  fail, or overwrite the file if it is writable but unreadable.
- **No rename, temp-file or delete in `fs`,** so saves can't be atomic. A crash mid-write could
  truncate `todo.db`.
- **No bytes-to-text or code-point-to-text constructor** (nothing like `text.from_bytes`). I couldn't
  write a clean left-to-right unescaper for a backslash-style escape. Workaround: percent-escaping
  (`%` -> `%25`, tab -> `%09`, LF -> `%0A`, CR -> `%0D`), decoded with a chain of `text.replace`
  calls with `%25` last. This is correct because every `%` in escaped text starts an escape. The
  argument is in a comment in the code, and examples and the round-trip property check it.
- **No `try` in tests** (tests are `Bool`, not `Result`), so the "ids never reused" test is three
  nested `match`es. That's clunky but fine.
- Minor: the docs refer to `semantics/SEMANTICS.md` (rules S13, S14, S16, S17, S19, S20) and to
  `grammar/ref/fmt.c`, neither of which is in the kit. Section 4 says `intent test` where the tool
  is `intent-ref test`. None of this blocked me.

## Design notes

- Format: line 1 `todo 1` (format and version), line 2 `next N` (the id counter, so ids are never
  reused even after removing the highest id or every item), then one item per line:
  `ID<TAB>o|x<TAB>escaped text`. Loading checks that ids strictly increase and are all below `next`.
- Pure core: `parse_command` (args -> `Command`), `execute` (`Db` + `Command` -> `Step` with the new
  db, the output lines and a changed flag), and `render_db`/`parse_db`. Effects are only in
  `load_db`, `save_db`, `run` and `main`. Only `add`, `done` and `remove` write the file.
- Tests: 34 examples (on escape, unescape, render_item, render_db, parse_next, parse_mark,
  parse_item, parse_db, parse_id, parse_command, list_lines, execute and others). Four `forall`
  properties: escape round-trip, escaped text holds no tab or newline, a one-item file round-trips
  (`forall (next_id: Int, finished: Bool, label: Text)`), and an n-item file round-trips
  (`forall (labels: List[Text])`). Plus one plain test that ids are never reused after a remove.
  Final result: 39 passed, 0 failed.
