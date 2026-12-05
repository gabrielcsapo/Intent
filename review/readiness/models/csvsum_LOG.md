# csvsum.intent log

Docs read: GRAMMAR.md (all) and every file in lib/. Nothing else.

## Plan / design decisions before writing
- CSV splitting done on `text.chars(row)` with two mutually recursive functions
  (plain state / quoted state) over list patterns like `["\"", "\"", ..after]`.
  Chose chars, not bytes, because there is no library function to turn a byte
  (Int) back into Text, so building a field from `text.bytes` is impossible.
- Grouping with `dict.Dict[Text, Stats]`; relying on dict.keys/values being "in key order"
  to mean ascending byte order of the Text keys (docs say "keys kept in order", not which order).

## Check / test / run rounds
- Check round 1: `./intent-ref check csvsum.intent` -> `csvsum.intent: ok (11 function(s), 3 type(s), 5 test(s), 0 warning(s))`.
  **First clean check on round 1; no check errors were hit at any point.**
- `check --strict`: 9 warnings, all of the form
  `csvsum.intent:21:1: warning: 'split_fields' has no 'ensures', so nothing says what it promises`
  (one per non-main function). Left as is: --strict is documented as "for now, a function with
  no ensures", and a meaningful ensures for a CSV splitter is not obvious.
- Test round 1: `13 example(s), 13 passed`, 5 tests ok (two `forall` properties:
  "plain fields come back as joined" ran 114 inputs, "quoted fields come back as written" 200),
  `18 passed, 0 failed`. No test failures.
- Run round 1 on staff.csv salary dept: correct output first time (see below). No runtime errors.
- Error paths all printed to stderr with exit 2: missing file
  (`csvsum: cannot read nope.csv: No such file or directory`), unknown column
  (`csvsum: unknown column: pay`), 2 or 4 args (`usage: csvsum FILE COLUMN GROUP`).
- Extra edge file edge.csv (CRLF line ends, quoted header name with "", quoted group with a comma,
  negative value, non-integer, value with a leading space, empty group, short row): output
  correct and groups in byte order (`""`, `B`, `a`, `b,x`).
- `fmt` disagreed with my hand layout in 5 places; ran `fmt --write`, then check (round 2, clean),
  test and run again: unchanged results.

## Guesses (docs didn't say)
- Dict order: "keys kept in order" was read as ascending byte order of Text keys (it is; confirmed
  by edge.csv: `B` before `a`). Also assumed this is the "ascending order" the task wants
  (byte order, so uppercase sorts before lowercase).
- `text.chars` on a plain ASCII/UTF-8 line behaves as expected; docs don't say what it does on
  invalid UTF-8 (a CSV from disk is read with no UTF-8 check, per section 3).
- Whether `decreases` is required for two mutually recursive functions that each pass on the
  rest of a list pattern: the docs only exempt "a function that calls only itself", so I wrote
  `decreases list.length(left)` on both. check accepted it without a warning, so presumably needed.
- Whether a `test` may contain a lambda (laws may not) -- used one inside a `requires`; accepted.
- Whether `try` works inside a nested `do` block inside a `match` case (it does).
- Whether `dict.empty()` infers its type parameters from the record field it initialises (it does).
- Whether a list pattern with no `..` (`case [path, column, group]`) is allowed with a `_` fallback (it is).
- What int.parse accepts: documented ("optional '-', digits, no spaces, no '+'"); I chose to NOT
  trim, so ` 4` counts as skipped. That's a task-semantics choice, not a doc gap.
- Rows too short to have COLUMN count as skipped; a short row missing the GROUP field would go to
  group "" (task didn't say).

## Missing from the language / library, and workarounds
- No way to turn a byte (Int) back into Text (no `text.from_bytes`/`from_byte`), so a byte-level
  scanner can't build fields; had to scan `text.chars` (one-char Texts) instead.
- No `text.split_lines`; used `text.split(contents, "\n")` plus my own `strip_cr` for CRLF files,
  and filtered out empty lines.
- No `list.index_of`/`position`; wrote `position_of` by recursion.
- No library CSV support, of course; quoted fields spanning several lines (newline inside quotes)
  are NOT supported because the file is split into lines before field splitting.
- Sums overflow at 64 bits as a runtime error (core rule), not handled.
- `fmt` produced two odd layouts: it breaks a lambda body after `=` mid-argument-list
  (`list.filter(list.map(...), fn (r: Text) -> Bool =\n        r != "")`), and it leaves a
  107-column line because a single text literal can't be split, despite the documented 100-column limit.

## Count
- Check rounds before first clean check: 1 (first attempt was clean). Total check runs: 2 (+1 --strict).
