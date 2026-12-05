# Is Intent complete and ready to use?

Dec 5, 2026. An assessment, not a change: nothing outside `review/` was touched. Everything ran on a fresh clone of `main` (commit 93cd644) on a 4-core Linux container with gcc 13, clang 18 and CPython 3. The programs, the fuzzer and the crash inputs behind this report are in `review/readiness/`.

## Verdict

**Ready for:** experiments and research on model-written code, and small single-process programs that a person or a model writes and runs with the tool: command-line text tools, parsers, pure algorithms over lists and records, and a toy server on localhost. On those, Intent is already unusually good. One program means one behaviour across five builds, replay and contract-free runs (harness score: 0 unexpected over 11,622 runs), the checker now types every expression, error messages name the fix, and fresh model sessions write correct programs from the docs alone (two new sessions today, on tasks the docs never showed, both passed `check` on their first try).

**Not ready for:** anyone else adopting it, or programs that need numbers, data at scale, binary or Unicode-aware text, network clients, concurrent servers, or a shipped executable. There are no floats; the dictionary is a sorted array, so a 90,000-node Dijkstra takes 36 s where Python takes 0.25 s; the file, network and environment libraries cover only the happy path of a demo; there is no way to build a standalone binary; and the repository's front page still describes the first prototype, which isn't the language any more. Ten minutes of fuzzing also found a memory-safety bug in the lexer, so the hardening step is still needed before a freeze.

In one line: **the core language and its semantics are close to freezable; the platform around them (library, tooling, packaging, docs) is at the prototype stage.**

## What I ran

| what | result |
|---|---|
| `make` and `make test` at the root (the first prototype, `src/`) | builds clean; 50 of 50 |
| `grammar/ref` (`intent-ref`, the real language) and its native build | builds, 3 compiler warnings (format truncation in `main.c`, a dangling-pointer warning in `parse.c:952`) |
| `intent-ref test` on every standard module | 103 examples, tests and laws, all pass |
| `check` and `test` on the 8 programs in `examples/real` | all `ok`, 40 tests pass |
| the determinism harness (`semantics/harness`, all six builds, full run) | score 0: 92 of 92 rule tests in every build; 447 program and command pairs, 11,622 runs, 0 differences, 0 sanitizer reports, 0 timeouts; 2,457 replays all identical; 0 hash groups with two results; 0 type or match errors at run time; 99 files in their one written form (870 s) |
| a mutation fuzzer over `check`, `fmt` and `hash` with ASan and UBSan (`readiness/fuzz.py`, 3,000 inputs, about 10 minutes) | 1 heap buffer over-read in the lexer, 1 signed-overflow UB in the parser (section 3, gap 4) |
| five programs I wrote from scratch (below) | all work; one needed a hand-made termination measure |
| two fresh model sessions given only `GRAMMAR.md`, `lib/` and the tool, each writing a new kind of program | both clean on the first `check`: a CSV group-and-sum tool (quoted fields, 18 of 18 tests) and a to-do app with a file store (39 of 39 tests, every command and error path correct) |

### The programs

| program | what it does | check rounds to clean | outcome |
|---|---|---|---|
| `grep.intent` | `-i`, `-n`, `-c`, several files, exit codes like grep | 1 | correct first run |
| `json.intent` | JSON parser and printer (no floats, no `\u` escapes) | 3 (multi-line type syntax, `}}` in text, missing `use option`) | then failed at run time on its termination measure, see gap 9; fixed with a hand-made measure. A 0.9 MB file parses and prints in 0.62 s, 23 MB (Python's C parser: 0.04 s) |
| `kv.intent` | HTTP key-value store: GET, PUT, DELETE, list keys | 2 (three missing `use` lines; rule 17 on an unread error) | correct; 1,000 sequential requests in 0.17 s |
| `dijkstra.intent` | shortest path on a 300 x 300 grid with a leftist heap and a dict | 2 (an unused `use` line, which is an error that blocks running) | correct (matches Python), but 36 s against Python's 0.25 s, see gap 2 |
| `pcount.intent` | word counts of many files, one task per file, more names from stdin | 2 (rule 18: two effects in one expression) | correct; 8 files of 7.5 MB in 0.91 s against 0.15 s for one (1.3x speed-up on 4 cores) |

Every check error I met was one the checker explained with the fix. The most common by far was a missing or unused `use` line (5 of 9 errors).

## 1. What is solid

- **Determinism.** The harness's claim holds on a fresh clone: all 92 rule tests pass in every build, and 11,622 runs across gcc -O0 and -O2, clang -O2, ASan/UBSan and the native build, with address randomisation on and off and on one core, gave 0 differences; 2,457 replays matched their recordings byte for byte; 251 programs behaved the same with contracts skipped, apart from 6 that stop at a broken contract as designed. Rules S1 to S20 in `semantics/SEMANTICS.md` cover evaluation order, effects, contracts, memory, depth, steps and termination, each with a rule test.
- **Static types now.** The Nov 28 review found 9 of 10 simple type errors passing `check`. Today all six of my probes are caught with clear messages (`this is Text, but '+' takes Int on both sides; join text with '++' or a "{hole}"`), and part 6 of the harness found no type error reaching run time.
- **Memory.** Values are freed and updated in place when unshared (S17). The word-frequency run that ran out of memory at 3 GB on Nov 28 (1.5 million words) now takes 0.60 s and 109 MB (Python: 0.24 s, 96 MB). Text built with `++` in a loop is linear (20,000 lines: 0.09 s, 29 MB).
- **Messages.** Errors name the fix: `'list.get' needs the line 'use list' under the module line`, `an interpolation hole takes Int, Bool or Text, not Option[Int]; turn it into Text first`, `decreases 'parse_value' broken ... it is 32, and the call before was 32`.
- **Contracts, examples, property tests and laws** run from one `test` command; record and replay is a real debugging tool.
- **One written form.** `fmt` owns layout; every shipped program is in its form.
- **Models write it.** Round 12: 8 of 8 files passed `check` first time and 40 of 40 behaviour checks. Today two more fresh sessions, given only `GRAMMAR.md`, `lib/` and the tool, wrote a CSV group-and-sum tool and a to-do app with a file store. Both passed `check` on the first run, with no check, test or run errors, and both came out correct.

## 2. Readiness by area

| area | state | evidence |
|---|---|---|
| Spec | Good for the core, not frozen | `GRAMMAR.md` (EBNF plus 19 rules) and `SEMANTICS.md` (S1 to S20) are precise and mostly consistent. Still titled "round 10". Floats, bytes and lexicographic measures aren't decided, and each touches the grammar. |
| Implementation correctness | Good on valid programs, weak on hostile input | Harness 0; but the lexer reads past its buffer on a file that ends inside a text literal (section 3, gap 4). |
| Error messages | Very good content, rough delivery | Fix-naming text everywhere; but errors come out of line order, one error can print two or three times, a parse error stops the run, no "did you mean", no call stack at run time, failing examples don't show the value they got. |
| Standard library | Thin | 15 modules, about 110 functions. Text and list are decent. `fs` is read and write whole files only; `env` is arguments only; `net` is a localhost server only; no floats, bytes, set, random, time formatting, process. |
| Modules and packages | Modules yes, packages no | A second file next to the program works with `use util`. No manifest, versions, registry or hash-pinned imports. |
| Tooling | `check test run call hash fmt` plus record/replay | No REPL, editor service, debugger, `doc`, `fix`, machine-readable diagnostics, test filter or seed, or `build`. |
| FFI | Minimal | C functions over `Int`, `Bool` and `Text` only. |
| Performance | Fine for scripts, slow for data | Interpreter about 2x slower than Python on calls (`fib(32)`: 0.44 s against 0.21 s); the native build 0.10 s. Sorting 100,000 ints: 1.7 s, 257 MB (native 0.96 s, 51 MB; Python 0.21 s). Dict inserts are O(n). |
| Native code | In-process only | `intent-native` compiles each body with clang on first run and caches it under `~/.cache/intent-native` (first run of hello world 0.14 s, then 0.007 s). There is no standalone executable for this grammar; the root `intent build` only knows the old Int/Bool prototype. |
| Docs and onboarding | The weakest area | The root `README.md` describes the first prototype (`src/`, "only Int and Bool", `intent demo`, `intent build`), not the language in `grammar/ref`. There is no tutorial, no LICENSE (the repo is public, so nobody may legally reuse it), no CI. |
| Written by models from docs | Strong | Round 12: 8 of 8 first-run `check`. Today: 2 of 2 on new kinds of program. What the sessions had to guess is in section 3, gap 14. |

## 3. Gaps, ranked by how much they block real use

1. **No floats.** Anything numeric beyond integers is impossible: means, percentages, timings, JSON numbers with a fraction, graphics. `0.5` is even misread as a field access (`expected a field or member name after '.'`). SEMANTICS open item 5 already states the conditions (one rounding mode, no implicit fused multiply-add, fixed library results). It adds a literal form and a type, so it belongs before the grammar freeze.
2. **The dictionary is a sorted array.** `dict_put` in `builtins.c` does a `memmove` of half the entries on every new key, so building a dict is quadratic even in place. Dijkstra on a 300 x 300 grid: 36 s in the interpreter and 36 s native, against 0.25 s in Python; time per call grows from 0.27 us at 2,500 nodes to 0.63 us at 22,500. Word counting gets away with it only because it has 3,000 distinct keys. There is no `Set` either. A persistent hash map or B-tree (about 300 lines, the Nov 28 review's estimate) fixes it without touching the grammar.
3. **The front door is wrong.** The README a newcomer reads documents a different, older language and tool. The real toolchain lives three folders down as `grammar/ref/intent-ref`; the two tools share a repo, examples and a `Makefile` target name. Add to that no tutorial, no LICENSE and no CI. Nobody outside this project could pick Intent up today.
4. **Memory-safety bugs on malformed input.** In ten minutes the fuzzer found that a file ending in `"abc\` or `"{` makes the lexer read past the end of its buffer (`lex.c:83`, heap-buffer-overflow under ASan; `readiness/crash_lexer_*.intent`), and that `-(-9223372036854775808)` negates `INT64_MIN` in `parse.c:355` before reporting the literal as too big (UB; `readiness/ub_parser_negation.intent`). Both are small fixes, but they show that step 4 of the agreed plan (fuzz and harden) hasn't happened yet. An editor service would hit these on every half-typed file.
5. **Thin I/O library.** `fs` has `read_text` and `write_text` only: no append, exists, list, delete, mkdir, rename or binary read. `env` has no environment variables. There is no process spawn, no exit before `main` returns, no random numbers, no time formatting. `net` listens on 127.0.0.1 only: no `connect`, no DNS, no TLS, no bind address, no timeouts or shutdown, so Intent can't write an HTTP client or a server reachable from another machine. Reading standard input to the end needs `uses forever`, which then spreads to `main`.
6. **Text and bytes.** There is no way to make text from a byte or a code point, so a JSON `é` escape or a binary protocol can't be written; case mapping is ASCII only; `Text` doubles as bytes with no `Bytes` type.
7. **No standalone executables or packages.** Every run needs the tool, its `lib/` and, for native speed, clang at run time. No `build`, install, release or version, and no package manifest or hash-pinned imports (which fit the graph design well).
8. **Diagnostics for a model loop.** The content is right but the delivery costs rounds: no machine-readable output and no `fix` command, though the most common errors (a missing or unused `use` line: 5 of my 9) have one mechanical fix; an unused `use` line is an error that blocks `run` rather than a warning; errors aren't sorted by line and one error can print two or three times (`json.intent:10:3` came out three times for one mistake); parse errors stop at the first; no "did you mean" (`list.lenght`); no call stack or argument values on a run-time error (`deep.intent:6: runtime error: division by zero` and nothing else); `FAIL example of shortest: ...` doesn't say what it returned; a zero-parameter function missing `uses console` still gets "write 'const hi'" first.
9. **Termination measures for mutual recursion.** A recursive-descent parser (`parse_value` calls `parse_items` calls `parse_value` at the same position) fails S19 at run time, because each call in the group must make the measure strictly smaller. It took a hand-made pair of measures (`2 * (n - at)` and `2 * (n - at) + 1`) to pass. Lexicographic measures (`decreases a, b`), or a documented pattern, would fix it; the former is a grammar change, so decide before the freeze. Relatedly, an honest "loop until done" in pure code (Collatz) can't be written without a fuel parameter, and `review/bench/loop.intent` no longer passes `check` for that reason.
10. **Concurrency.** `task.spawn` and `task.join` only. No channels and no shared state, so a server can't serve connections concurrently while sharing a store (my key-value server is sequential). Effects take turns, so I/O-bound tasks barely overlap.
11. **Speed.** Fine for scripts. Call-heavy code is about 2x slower than Python in the interpreter and 2x faster natively; data-heavy code is 5 to 8x slower than Python even native, because records, lists and text still go through the evaluator's helpers (SEMANTICS open item 1).
12. **FFI.** C functions over `Int`, `Bool` and `Text` only; no pointers, structs, callbacks or link options. Enough for `strlen`, not for a GUI or OS bindings.
13. **Small grammar inconsistencies.** `fn f() -> T` may put `=` on the next line, `const c: T` may not; `type T =` may continue onto `| A` lines, `type T` then `= A` may not. A model guessed wrong on the second one.

14. **What fresh model sessions still had to guess or work around** (`readiness/models/*_LOG.md`). Both worked around the missing byte-to-text function (gap 6): one scanned `text.chars` instead of bytes, the other chose percent-escaping decoded with chained `text.replace` because it couldn't write a left-to-right unescaper. One couldn't tell a missing file from an unreadable one, and couldn't save atomically (no exists, rename or delete; gap 5). The `forall` generator for `Text` is weak: with the `%` escaping deliberately broken, four round-trip properties still passed 200 inputs each, and only a hand-written example caught it. The docs don't say what `forall` can generate, which order `dict.keys` uses, whether a constructor can be passed as a function, or whether two functions that call each other on a list's rest need a `decreases` (they do). `GRAMMAR.md` points at `SEMANTICS.md` and `fmt.c` for rules a reader needs, and still says `intent test` where the tool is `intent-ref test`. `fmt` breaks a lambda after `=` in the middle of an argument list and leaves a 107-column line when a text literal can't be split.

Missing but not blocking yet: a REPL, an editor service (needs gap 8's machine-readable output), a `doc` command, generic constraints (`[T: Ord]`), `sort_by`, `zip` and `enumerate` (every program writes its own counter in a fold).

## 4. What to build next, and how it fits the v1 freeze

The agreed plan (Nov 29) was: model rerun, wider hashes and step budget (both done), then **freeze grammar v1 with a conformance suite**, then fuzz and harden, then speed. This audit suggests one change to that order: decide the few grammar-shaped gaps before the freeze, and harden before calling anything v1.

1. **Harden now (tool only).** Fix the two fuzzer findings, run the fuzzer for hours across all commands (including `run` and `test` on mutated programs), add the crash inputs as rule tests. Small, and it makes the freeze trustworthy.
2. **Decide the grammar-shaped items, then freeze v1.** Floats (literal syntax and type, gap 1), lexicographic `decreases` (gap 9), the two layout inconsistencies (gap 13), and whether `Bytes` is a core type or a library one (gap 6). Then freeze, with `semantics/rules` (92 tests) promoted to the conformance suite, plus a test per EBNF production.
3. **Fix the front door (no grammar change).** Rewrite the root README around `intent-ref`, move the first prototype into an `archive/` or `prototype/` folder, add a LICENSE, a 20-minute tutorial and CI that runs the harness in `--quick` mode.
4. **Library breadth (no grammar change).** A persistent dict and `Set` (gap 2), `fs` and `env` basics, `net.connect` and a bind address, text from bytes or code points, `sort_by`, `zip`, `enumerate`, random and time formatting. Each with examples and laws, as the existing modules do.
5. **Diagnostics for models.** Sorted, de-duplicated errors, recovery after a parse error, JSON output with edits, a `fix` command for `use` lines and the other mechanical fixes, call stacks with values, actual values in failing examples. This should raise the first-run pass rate on bigger programs, which is the project's main metric.
6. **Ship programs.** `intent-ref build` to a standalone executable through the native backend, then packages pinned by content hash.
7. **Speed and depth.** Native code for records, lists and text (SEMANTICS open item 1), channels, richer FFI, then an editor service.

Items 3, 4 and 5 are independent of each other and of the freeze, so they can run in parallel once step 2 is settled.

## Files

- `readiness/grep.intent`, `json.intent`, `jbench.intent`, `kv.intent`, `dijkstra.intent` (with `dj.py`, the Python reference), `pcount.intent`: the programs written for this audit.
- `readiness/fuzz.py`: the mutation fuzzer. `readiness/crash_lexer_backslash.intent`, `crash_lexer_hole.intent`, `ub_parser_negation.intent`: minimal inputs for the two bugs.
- `readiness/models/`: the two fresh model sessions' programs (`csvsum.intent`, `todo.intent`), their logs and the CSV inputs.
