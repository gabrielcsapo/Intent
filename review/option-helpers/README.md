# Option and Result helpers (Nov 29 2026)

What changed in the library, the two patches for the reference tool that wait for the
thread that owns it, and the measurement.

## In the library now

- `lib/option.intent`: `map`, `and_then` and `ok_or` beside `unwrap_or`, each with examples.
  Laws `map_match`, `and_then_match` and `ok_or_match` are in (`and_then_match` since patch A).
- `lib/outcome.intent` (new): `map` and `map_err` for `Result`, with examples and the laws
  `map_match` and `map_err_match`.
- The module for `Result` is called `outcome` because `result` is a keyword: it names the
  return value inside `ensures`, so `result.map(...)` there would have two readings.
- `outcome` is not on the tool's list of standard module names, so it isn't reserved as a
  name unless a file has `use outcome`. Reserving it broke four rule tests and two model
  attempts that name a function or value `outcome` (`s14_nested_cases_cover` among them).
- Rewritten to use the helpers: `examples/real/http_server.intent` (`header`, logic hash
  unchanged) and `examples/real/allocator.intent` (`malloc`, two nested `and_then`; with
  patch B its hash equals the original's).

Checked in a scratch copy: `intent-ref test` passes on both modules, the five call/match
pairs hash the same, every real example still passes `test`.

## Patch A (applied Nov 29): `A.diff`, apply with `patch -p1` in `intent/`

- `main.c` `gen_fn`, `builtins.c`, `eval.c`: the property runner can pass a law a function
  that returns an `Option` (`Some(x + 1)`, `Some(x)` if even else `None`, `None`). Today it
  passes one returning `Int`, so `and_then_match` fails with "promises Option[...] but
  returned Int".
- `lib/option.intent`: turns on `and_then_match`.
- `GRAMMAR.md` sections 2, 9 and 11: the helpers, their laws, the `outcome` name, and that
  the call is the spelling to write.

## Patch B (applied Nov 29): `B.diff`, on top of A

- `main.c` `load`: loads `option` and `outcome` for their laws in every program, so a
  hand-written two-case match hashes as the helper's call even when the program never loads
  `option` (allocator didn't, so its `malloc` hashed differently before and after the
  rewrite). A `use` line is still needed to call them. `GRAMMAR.md` section 11 says so.

## Measurement

`experiment/`: 4 fresh sessions on today's kit (`before`) and 4 on the new library, tool
(A + B) and grammar (`after`). Same spec and six examples as round 11 (allocator rewritten
in `after`); round 11's prompt wasn't saved, so both sides got the one in
`experiment/PROMPT.md`. Hashes from the A + B tool for both sets.

| | before | after |
|---|---|---|
| behaviour checks | 8 of 8 files, 20/20 each | 8 of 8 files, 20/20 each |
| first `check` passed | 8 of 8 | 8 of 8 |
| helper calls (map, and_then, unwrap_or) | 2 | 16 |
| hand-written two-case Option maps | 4 | 0 |
| code lines, server (mean, range) | 176 (159 to 189) | 161 (158 to 163) |
| code lines, wc (mean) | 94 | 88 |
| functions, server / wc (mean) | 19.3 / 14.0 | 15.0 / 11.0 |
| share of functions matching another attempt | 45 of 133 (34%) | 23 of 104 (22%) |
| wc | 25 of 56 (45%) | 17 of 44 (39%) |
| server | 20 of 77 (26%) | 6 of 60 (10%) |

Code lines leave out comments, `example` lines and blank lines.

Programs got shorter and closer in size, and the helpers replaced every hand-written map.
The share of matching functions fell. The after servers fold small steps into fewer,
larger functions (one has no `parse_request_line`, three have no `ok` or `not_found`), and a
larger function matches less often. With four attempts a side this is within the noise seen
before: the same kit gave 44% in round 11 and 34% today. Existing attempts (rounds 6, 9, 11)
rehash to the same share under the new library, as expected, since none used a call.

`count.py FILES` counts the two-case matches each helper stands for (45 maps, 11 `ok_or`,
6 `and_then`-like over the 68 programs in `examples/real` and `grammar/experiment*`).
`share2.py REF OUT` is the round 11 `share.py` split by program.

## After both patches (Nov 29, 19:35 UTC)

On the shared tool: `test` passes `lib/option.intent` 13/13 and `lib/outcome.intent` 6/6, every
real example passes, the five call/match pairs hash alike, and allocator's `malloc` hashes as
the original (`ef68a22e884f4f3e`). Full drift run: 82 of 82 rule tests, 0 differences, 0
sanitizer reports, 0 timeouts, score 0 (the earlier ASan memory kill did not recur).
