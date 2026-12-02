# Findings from rounds 1 to 11

Measured on Nov 28, 2026, on a 4-core Linux container, with `grammar/ref/intent-ref` (the reference implementation in C11) and the prototype in `src/`. Timings are the best of 5 runs unless noted.

## The programs

All in `examples/real/`. Each one passes `intent-ref check` and `intent-ref test`, and runs.

| program | modelled on | lines | what was checked |
|---|---|---|---|
| `wc.intent` | POSIX `wc(1)`, GNU column widths | 97 | output byte-identical to GNU `wc` for no flags, `-l`, `-w`, `-c`, `-l -c`, one and two files, and a missing file (same message, exit code 1) |
| `http_server.intent` | RFC 9112 request parsing, Go/Python-style router | 174 | served `curl` and a Python client on localhost: 200, 404, 405, 400 and a POST echo body |
| `scheduler.intent` | xv6 `scheduler()`, `sleep()`, `wakeup()` in kernel/proc.c | 117 | round robin, sleep and wakeup, deadlock detection; an invariant that at most one process runs |
| `allocator.intent` | K&R section 8.7 `malloc`/`free` | 102 | heap invariants after any sequence of requests; with free's merging removed, the property test found the bug and shrank it to a one-request input |
| `todo_gui.intent` | TodoMVC in the Elm Architecture | 108 | model, update, view to an HTML tree, rendered to `todo.html` |
| `sorting.intent` | merge sort (CLRS 2.3) | 61 | contracts state "sorted", properties check it against `list.sort` |
| `ffi.intent` | ISO C `labs`, `strlen`, `atol` | 30 | a C function that breaks its `ensures` is reported as the C function's fault |
| `parallel.intent` | Rayon `par_iter`, Go goroutines and join | 42 | `list.par_map` gives the same answer and hash as `list.map` |

Lines count code, contracts and tests, without blanks and comments. Roughly a fifth of each file is contracts, examples and tests.

## Speed and size

| benchmark | result |
|---|---|
| naive `fib(30)` | C `-O2` 4 ms; prototype native build via LLVM 11 ms; CPython 3 116 ms; reference interpreter 171 ms; prototype interpreter 327 ms (one run); prototype with sharing on 3 ms |
| `wc` on 8 MB of text | GNU `wc` 125 ms; Python 116 ms; Intent 117 ms (the work is in the library) |
| merge sort, 100,000 numbers | Python 304 ms; Intent 847 ms with contracts off, 2,239 ms with boundary contracts, out of memory with every call checked (round 1 behaviour) |
| HTTP, 500 sequential requests, new connection each | Intent 5,422 requests/s; Python `http.server` 3,288 requests/s |
| `list.par_map` on 4 cores | 1,049 ms to 295 ms (3.6x) |
| binary size | reference interpreter 179 KB; prototype 105 KB; `fib` native build 17 KB (C: 16 KB) |

The reference interpreter is a tree walker about 1.5 times slower than CPython on call-heavy code, and it never frees memory, so the merge sort of 200,000 numbers used 1.6 GB. Native code through LLVM is within 3 times of C on `fib`. The reference interpreter exists to pin the grammar down; speed comes from the LLVM backend.

## Consistency: four independent attempts at the same functions

Eight fresh model sessions got the same four-function spec (`experiment/SPEC.md`). Four wrote Intent with only `GRAMMAR.md` and the examples to go on; four wrote Python. None saw the others' files.

- **Intent:** all four passed `check` and `test` on the first try. Across the 16 functions there were **5 distinct logic hashes**: `clamp`, `parse_kv` and `total_due` hashed identically in all four, and `count_vowels` in three of four. The four `parse_kv` attempts were written two different ways (a `let` versus the expression inline, and the cases in a different order), and the hash treats both as one program.
- **Python:** with names erased and docstrings dropped, there were **7 distinct shapes** across the 16 functions. `parse_kv` alone came in 3 shapes (`partition` versus `split`, `not key` versus `key == ""`).
- **Where it differed in meaning:** all four Intent attempts used `text.trim`, which also removes tabs; all four Python attempts used `strip(" ")`, which matches the spec exactly. The cause was that round 1 listed library names without signatures or behaviour. Round 2 adds them.
- **What the attempts said was unclear:** library signatures (all four), whether `else if` chains or `int.max(lo, int.min(x, hi))` is the preferred `clamp` (all four chose `else if`), when to add contracts, and how much rule 14 covers.

Limits of this experiment: four attempts per language, at small functions, by one model family, with the same examples to read. It shows that the canonical hash removes the variation that is only spelling; it does not yet show this for whole programs.

## What the programs taught the grammar

These led to the round 2 changes in `DECISIONS.md`:

- Text literals inside `{...}` were banned, and the author hit the ban five times while writing the examples. The ban is lifted; the hash already made the two spellings one program.
- Constructor tests needed a full `match`; `e is Ctor` replaces it.
- Contracts on recursive functions made programs quadratic when checked on every call.
- Property tests wasted inputs that failed `requires`.
- A wrong property in `wc` ("word counts add up when you join two texts") was caught by the property test itself: `"Z" ++ ","` is one word, not two.

## Round 3: whole programs, eight independent attempts

Four sessions wrote a wc clone and an HTTP/1.1 server in Intent from `experiment2/SPEC.md`, given only the round-2 grammar, the tool and six example programs (not wc or the server). Four more wrote the same in Python with the standard library and raw sockets. `experiment2/behave.py` checks each attempt against the spec (20 wc cases including flags in any position, missing files and unknown options, with exit codes; 19 raw-socket requests covering every route, split bodies and seven kinds of 400, plus the usage error), and `experiment2/compare.py` compares the code with names erased.

| | Intent | Python |
|---|---|---|
| Behaviour checks passed | 4 of 4 attempts, 40/40 each | 4 of 4 attempts, 40/40 each |
| Passed `check` and `test` on the first run | 4 of 4 (both programs) | n/a |
| wc: functions per attempt, and names used by all four | 15 to 19; 7 shared names | 1 to 2; 1 (`main`) |
| server: functions per attempt, and names used by all four | 18 to 24; 12 shared names | 4 to 5; 4 |
| wc: identical function hashes | 1 in all four (`digits`), 9 in two or more | none |
| server: identical function hashes | none in all four, 8 in two or more | 3 in two or more |
| Code lines (wc, server), with examples and contracts | 129 to 144, 231 to 262 | 47 to 52, 100 to 103 |

What it shows: the language steers independent writers to the same design. All four Intent servers have `parse_request_line`, `parse_header`, `parse_headers`, `content_length`, `parse_head`, `route`, `render`, `read_head`, `read_body` and `serve`, most with the same types; the Python servers share four names. But at whole-program size the hash rarely matches yet, for four reasons:

1. **Undocumented library behaviour** (fixed in round 3). Every Intent wc hand-wrote a word scanner because `text.words` didn't define whitespace. With `text.words`, all four `count` functions hash identically, and match the reference wc's `count`.
2. **Type and field names.** `RequestLine`, `Head` and `Request` hold the same data under different names.
3. **Error text that no caller reads.** `"bad request line"` versus `"bad request line: {line}"`.
4. **Edge choices the spec left open**, which the code encodes: which of two Content-Length headers wins, whether `-0` is a number.

Speed and size were not the point of this round; they are in the table above. One runtime bug surfaced (output lost when a server is killed) and is fixed.

### After round 3

The four Intent sessions were rerun on the round 3 grammar (`experiment3/`).

| | round 2 grammar | round 3 grammar |
|---|---|---|
| Behaviour checks passed | 4 of 4, 40/40 | 4 of 4, 40/40 |
| Functions hashed the same in all four | 1 | 5 |
| Distinct hashes, both programs | 124 of 148 functions | 108 of 140 functions |
| Error lines on standard error | 0 of 4 (no way to) | 4 of 4 |

The fixes that came from the attempts worked where they applied: `count` and `content_length` went from four versions each to one. The remaining differences are error message text, parameter order, type names and helper extraction (see DECISIONS.md, "Round 3, measured").

### After round 4

The four Intent sessions were rerun on the round 4 grammar (`experiment4/`).

| | round 3 grammar | round 4 grammar |
|---|---|---|
| Behaviour checks passed | 4 of 4, 40/40 | 4 of 4, 40/40 |
| Files passing check on the first run | 8 of 8 | 7 of 8 |
| Server attempts using `Result` | 4 of 4 | 0 of 4 |
| Functions shared by at least two attempts | 17 | 21 |
| Functions hashed the same in all four | 5 | 4 |
| Distinct hashes, both programs | 108 of 140 functions | 101 of 139 functions |
| Same, with type and field names left out of the hash (simulated) | | 7 in all four, 95 distinct |

Rule 17 did what it was meant to: the error text is gone, and the parsers now differ only in the names of the records they build. Those names are the next and largest source of difference (DECISIONS.md, "Round 4, measured").

### After round 5

Round 5 left record, variant, field and const names out of the hash. On the round 4 attempts this raised the share of functions matching another attempt from 42% to 49%. Four new sessions (`experiment5/`) all passed the 40 behaviour checks and reached 43%: their remaining differences are design choices (an HTTP status as a number or a variant) rather than names. See DECISIONS.md, "Round 5, measured".

### After round 6

Round 6 split the core grammar from the library: modules with `use` lines, effects declared by the modules that perform them, and the standard library rewritten as Intent modules in `ref/lib/`, 23 of whose members are written in Intent. Four new sessions (`experiment6/`) worked from the core grammar plus the module files.

| | round 5 | round 6 |
|---|---|---|
| Behaviour checks passed | 4 of 4, 40/40 | 4 of 4, 40/40 |
| Checker errors hit by the sessions | 3 (the same parameter-named-like-a-function clash) | 0 |
| Share of functions matching another attempt | 55 of 127 (43%) | 64 of 133 (48%) |
| wc | 36% | 47% |
| server | 49% | 49% |
| Server functions the same in all four | 1 | 6 |

Every old program and attempt checks, tests and hashes as before once `use` lines are added. See DECISIONS.md, "Round 6, measured".

### After round 7

Round 7 moved the last library rules out of the core: rule 14 and the hash's three library laws are now nine `law` items in `lib/list.intent`, `lib/option.intent`, `lib/int.intent` and `lib/bool.intent`, checked by those modules' tests. Every program and attempt checks and tests exactly as in round 6, and the share of matching functions is unchanged (49%, 43%, 48% for rounds 4, 5 and 6). No new sessions were run, since nothing a session writes changed. See DECISIONS.md, "Round 7".

### After round 8

Round 8 moved the last six types the core knew by name into the modules that make them: `dict.Dict`, `net.Listener`, `net.Conn` and `task.Task` are opaque types declared in their modules, and `text.Order` and `text.Split` are ordinary types in `lib/text.intent`. A module's types and constructors are now named `module.Name` outside it, like its functions, which also lets a program's own modules export records (`shapes.Box`). The core now builds in only `Int`, `Bool`, `Text`, `Unit`, `List`, `Option` and `Result`. Old code has to qualify the moved names (every server attempt wrote a bare `Conn`); with that done, every program and attempt checks and tests exactly as in round 7, and the share of matching functions is unchanged (49%, 43%, 48%). No new sessions were run. See DECISIONS.md, "Round 8".

### After round 9

Four fresh sessions on the round 8 grammar (`experiment9/`) all passed the 40 behaviour checks and wrote every moved type with its module (`net.Conn`, `text.Split`) correctly the first time. The share of matching functions was 51% (round 6: 48%), within the noise of four attempts. Three of eight files needed a second check run, each for an older rule that sessions keep meeting: `_` after `Some(0)`, a parameter named like a top-level function, and an unused `use` line. See DECISIONS.md, "Round 9".

### After round 10

Round 10 changed no rule. It showed, with code, the four rules fresh sessions kept tripping on (grammar section 12), wrote down the conventions they kept asking about (errors to standard error, `"{n}"` over `int.to_text`, shared field names), and added the two helpers they kept writing for themselves: `int.digit_count` and `text.find_from`. The checker's `_` error now writes the replacement cases. Every program and attempt checks, tests and hashes as before. See DECISIONS.md, "Round 10".

### After round 11

Four fresh sessions on the round 10 grammar (`experiment11/`) passed all 40 behaviour checks, and 7 of 8 files checked on the first run (round 9: 5 of 8); the one failure was an unused `use` line. All four used the new `int.digit_count` and `text.find_from`. The share of matching functions was 44% (round 9: 51%): server held at 52%, wc fell to 31% because the attempts now spell the same steps alike but cut the program into different helpers. Spelling and rules are no longer the main source of difference; decomposition is. See DECISIONS.md, "Round 11".

### Where the rounds stopped

The small consistency rounds end at round 11, by Gabriel's decision (Nov 28). Matching functions moved 43%, 48%, 51% and 44% across rounds 5, 6, 9 and 11, swings that four attempts a round can't tell from chance, while first-run checks rose to 7 of 8 and every attempt passed every behaviour check. The round 12 idea (hashing small helpers as if written inline) was not started, since it would change how sameness is measured rather than how code is written. The next direction is what makes Intent's semantics deterministic, as a task of its own.
