# Round 12: fresh model sessions on the grammar before the freeze

Four fresh sessions each wrote the wc clone and the HTTP/1.1 server from `SPEC.md` (the
same spec as `grammar/experiment11`), given only `PROMPT.md`, `GRAMMAR.md`, the library
modules, the tool and six example programs (allocator, ffi, parallel, scheduler, sorting,
todo_gui; not wc or the server). They could run `check`, `test`, `run` and `fmt` as often
as they liked, and were asked to log every `check` run and what they found unclear.
This is the first round with S19 (`decreases`, `forever`, measures `check` works out) and
the full `fmt`.

`out/` holds the eight files as the sessions left them (after their own `fmt --write`),
`logs/` their logs, `harness/` the scripts used: `behave.py` (from `experiment11`, paths
made settable), `share.py` (unchanged) and `distinct.py` (distinct logic hashes per program).

## Results

| | round 9 | round 11 | round 12 |
|---|---|---|---|
| Behaviour checks passed (wc 20 + server 20, each attempt) | 40/40 | 40/40 | 40/40 |
| Files that passed `check` on the first run | 5 of 8 | 7 of 8 | 8 of 8 |
| Checker errors met | 3 | 1 | 0 |
| Functions sharing a logic hash with another attempt | 51% | 44% | 32% |
| of them in wc | | 31% | 47% (23 of 49) |
| of them in the server | | 52% | 22% (16 of 73) |

Distinct logic hashes: wc 36 over 49 functions (10 shared by two or more attempts, 1 by
all four), server 64 over 73 (7 shared, none by all). All eight files were already in
`fmt`'s form when the sessions finished. (Round 11's servers can't be measured again with
today's tool: they recurse without a `decreases`, which S19 now rejects.)

## Why the server share fell

The logic hash of a function includes its callees' hashes, so one difference at a leaf
changes the hash of every function above it. `serve_count` is the same text in attempts 1
and 3, and hashes differently because their `handle` differs. In the servers, the leaves
differ in design: a status as a number or as a variant, a reply record with or without
its log line, a read loop with its own buffer limit. None of the differences is only
spelling: `++` against one text with holes, and `if left > 0 then A else B` against
`if left <= 0 then B else A`, already hash as one program, and so do `code` in attempt 1
and `status_code` in attempt 4. `render` differs because its record differs (attempt 1
reads `code(a.status)`, attempt 2 reads a stored `reply.code`).

Both change hashes, so they belong with the wider hashes, before the freeze.

## What the sessions were unsure of

No session met a `check` error or warning. What they had to guess at, and what changed:

- When a measure is checked (three of four sessions clamped it with `int.max(0, ...)` or
  added a `requires`): GRAMMAR now says it is checked only at a call from inside the group,
  and the first call isn't.
- Which count-downs `check` works out (two sessions wrote `left > 0` to be safe): GRAMMAR
  now gives the conditions, and says `n == 0` isn't one.
- The value of a `for` without `fold` (two): GRAMMAR now says it is `()`.
- That a two-case `match` on an `Option` isn't turned into `option.and_then` by `check`
  (two): GRAMMAR now says `check` doesn't ask for those spellings, and that the hash makes
  the two one program, also when the case calls its own function back.
- `fmt` writing `1_048_576` as `1048576` (one): GRAMMAR now says numbers are written in
  plain decimal.
- `fmt` breaking a long `else if` into `else` and an indented `if` (one): `fmt` now keeps
  an `else if` chain at one indent, and the rule test `form_comments_kept` holds one.
- Two sessions first reached for `\u000b` or `\u{0}`; GRAMMAR's `\v` and `\0` cover them.
- All four sent error lines to standard error, as GRAMMAR's conventions say; the spec
  accepts either.
