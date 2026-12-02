# Intent review: developer experience, speed and missing features

Nov 28, 2026. Read-only review of `grammar/ref` (round 10 tool, `intent-ref`), `src/` (the first prototype with the LLVM backend), `examples/real`, the model attempts in `grammar/experiment*`, `FINDINGS.md`, `DECISIONS.md` and `semantics/SEMANTICS.md`. Nothing outside `review/` was changed. Everything ran on a scratch copy, on a 4-core Linux container, clang 18 and gcc 13, CPython 3.

## Summary

The inner loop is quick and the messages are good: `check` takes 2 to 4 ms on every real program, a missing `use` line or a shadowed name gets an error that names the fix, and record/replay pinpoints the first event that changed. Three things stand in the way of real programs, in this order:

1. **The checker doesn't check types.** A function declared `-> Text` whose body returns `x + 1` passes `check` and fails only when run. 9 of 10 simple type errors I tried passed `check` (section 1.2). For a language whose pitch is that models get trustworthy feedback, "check passed" currently says little about types. It also blocks a native backend and an editor service, which both need every expression's type.
2. **Memory is never reclaimed and updates always copy.** `dict.put` copies the whole sorted array, and a text built with `++` in a loop copies the whole text each step. Counting the words in a 100 KB file (20,000 words) used 1.2 GB; a 7.5 MB file ran out of memory, where Python takes 0.29 s and 95 MB.
3. **The real programs have no native path.** The LLVM backend compiles the first prototype's `Int`/`Bool` language only. Where it applies it is 25 to 30 times faster than the interpreter, within 1.7 times of C with overflow checks.

The most common missing library pieces are the `Option` helpers: 62 hand-written `case Some(x) then Some(...)` maps in 29 of 64 programs. Adding them as module functions with laws would make programs shorter and more alike at the same time.

## 1. Developer walkthrough

I wrote a word-frequency tool (`dx/freq.intent`), a module with examples, tests and properties (`dx/t.intent`), a program that fails three calls deep (`dx/deep.intent`), and about 25 one-function files with deliberate mistakes, the way a developer or a model would meet them.

### 1.1 What works well

- **Speed of the loop.** `check` 2 to 4 ms and `test` 3 to 42 ms on every real program (265 ms for `parallel`, which runs real work in its tests). Running an empty program takes 2 ms, standard modules included.
- **Fix-naming errors.** `'option.unwrap_or' needs the line 'use option' under the module line`; `values and functions are lower_snake_case: write 'user_name'`; `'/' has two readings on negative numbers ... write int.floor_div(a, b) or int.trunc_div(a, b)`; `this match over Option doesn't handle: None`; `this statement's value (Result) would be thrown away`. These are the best part of the tool.
- **Property tests** with counterexamples, `requires`-steered input generation, and contract failures that say who is to blame.
- **Record and replay.** A replay after editing the output format stopped with `differs at event 3 of 13: the recording has ... "1 effect", but the program has ... "effect: 1"`, exit code 3. That is a real debugging tool, and the recording is a readable text file.

### 1.2 Friction, most serious first

| # | What happened | Where it bites |
|---|---|---|
| 1 | **Type errors pass `check`.** Passed: body returns `Int` for `-> Text`; `Text` for `-> Bool`; `text.byte_length(x)` with `x: Int`; a user function given the wrong type; `x + 1` with `x: Text`; `if` branches of different types; a record field given the wrong type; `[1, "a"]`; a `let` of the wrong type returned. Caught: only a field name no record has. All fail at run time with `'a' promises Text but returned Int`. `check.c` has a best-effort `static_ret` but no inference (SEMANTICS.md lists this as open item 2). | Every program. A model that sees `ok` stops looking. |
| 2 | **No call stack on a runtime error.** `deep.intent` prints `deep.intent:6: runtime error: division by zero` and nothing about `score`, `report` or the values of `a` and `b`. Contract failures do show values, so the machinery exists. | Debugging anything past one function. |
| 3 | **Fixes are written in prose, not as edits.** The three failures that kept first-run checks below 8 of 8 in rounds 9 and 11 (an unused `use` line, `_` after `Some(0)`, a parameter named like a function) all have an exact mechanical fix, and the checker already knows it. There is no `fix` command and no machine-readable output, so a model or editor retypes it. I also had to hand-sort `use` lines in three of my own benchmark files. | Model loops; first-run pass rate. |
| 4 | **Missing commands for the current grammar.** `intent-ref` has `check test run call hash`. The prototype's `fmt`, `graph`, `build` and `--trace` don't exist for this grammar. There is no `doc` (round 1's consistency loss came from library behaviour that wasn't written down; the module files now hold signatures and examples, but nothing prints them), no REPL, no watch mode, no editor service. | Daily use. |
| 5 | **Test failures hide the actual value.** `FAIL example of clamp: clamp(-1, 0, 3) == 1` doesn't say it returned 0. A shrunk counterexample was `xs = [-1398]`, where `[-1]` is the minimal one, so shrinking doesn't shrink list items. There is no way to run one test by name or to fix a seed. | Test-driven work. |
| 6 | **Errors aren't sorted and parse errors stop at the first.** Two errors in one file came out as line 6 then line 4. A parse error ends the run, so a file with three slips takes three rounds. `n *` followed by `end` reports `unexpected 'end'` instead of a missing operand. | Small, but every session meets it. |
| 7 | **No "did you mean".** `list.lenght` gets `module 'list' has no 'lenght'` with no suggestion. | Typos. |
| 8 | **Misleading first error.** A zero-parameter function that calls `console.write_line` without `uses console` first gets "'hi' is pure and takes no parameters, so it's a constant: write 'const hi'", which is the wrong fix; the right one ("add 'uses console'") comes second. | New users. |
| 9 | **An unused effect isn't flagged.** `fn main() -> Int uses console` that never uses `console` passes, also with `--strict`. Effects are part of the signature, so an over-wide one makes a pure-looking caller impure. | Signature accuracy. |
| 10 | **`call` takes only `Int`, `Bool` and `Text` arguments.** `call t.intent mean "[1, 2, 3]"` fails, so trying a function on a list or record means writing a `main`. | Exploring. |
| 11 | **No floats, so `0.5` reads as a field access**: `expected a field or member name after '.'`. A message saying that Intent has no floats yet would save a round. | Anything numeric. |

## 2. Performance

### 2.1 Measurements

Wall time, best of 3 (sort, wc, text and dict rows are single runs with peak memory polled). "ref" is `intent-ref run` with its default boundary contracts. "native" is the prototype's `intent build --no-memo`, which only exists for `Int`/`Bool` programs, so it appears only in the first two rows. Programs are in `review/bench/`; `run.sh` reproduces them.

| benchmark | C `-O2` | native (prototype) | Python 3 | ref interpreter | ref vs Python |
|---|---|---|---|---|---|
| naive `fib(30)` | 1 ms | 6 ms | 85 ms | 147 ms (142 with contracts off) | 1.7x slower |
| Collatz lengths, 1 to 300,000 (36M steps) | 39 ms; 62 ms with overflow traps | 107 ms | 2,151 ms | 3,191 ms | 1.5x slower |
| merge sort, 100,000 ints (`examples/real/sorting`) | 11 ms, 2 MB | n/a | 186 ms, 15 MB | 1,287 ms, 644 MB; 637 ms, 434 MB with contracts off | 6.9x slower, 43x the memory |
| `wc` on 10.8 MB (`examples/real/wc`) | GNU `wc` 37 ms | n/a | 53 ms | 77 ms, 47 MB | 1.5x slower (work is in C primitives) |
| text built with `++` in a `for` fold | | n/a | 200,000 lines: 78 ms, 34 MB | 10,000 lines: 518 ms, 1.1 GB; 20,000 lines: over 2.5 GB, killed | quadratic |
| `text.join` of the same 200,000 lines | | n/a | | 89 ms, 18 MB | fine |
| word frequency with `dict`, 20,000 words | | n/a | 16 ms, 9 MB | 581 ms, 1.17 GB | 36x slower, 130x the memory |
| word frequency, 1.5M words (7.5 MB) | | n/a | 286 ms, 95 MB | out of memory (killed above 3 GB) | doesn't finish |
| HTTP, 500 sequential requests (FINDINGS.md) | | n/a | 3,288 req/s | 5,422 req/s | faster (work is in C) |

### 2.2 Where the time goes

Profiled with callgrind on a `-O2 -g` build.

- **Word frequency:** 93% of instructions are `memcpy` inside `dict_put` (`builtins.c`). The dict is a sorted array copied on every insert, and the arena keeps every copy. 20,000 inserts over about 3,000 keys copy roughly 1 GB.
- **Text fold:** `++` on text allocates a new text of the combined length each time (lists already extend in place when they own the end of their buffer, `eval.c` `list_concat`; text has no such path).
- **Merge sort:** tree walking (`eval_node` 32%, `call_fn` 12%, `eval_call` 9%), list patterns `[x, ..xs]` in `match_pat` (15%), runtime type checks of every argument and result in `check_val_type` (6.6%), and allocation plus zeroing (`xalloc` and `memset`, 4.6%). Memory: every slice and every `[x] ++ ...` stays in the arena.
- **fib:** `eval_node` 33%, `call_fn` 17%, `eval`/`eval_call` 20%, `check_val_type` 5.3%, lexing the standard modules at start-up about 7% of this short run, and a `pthread_once` on every type check (1.2%).
- **Native Collatz (prototype):** I removed the global evaluation counter and the `ensures` branches from the emitted IR by hand; neither changed the time (108 ms to 106 and 108 ms). I didn't isolate the remaining 1.7x against overflow-trapping C; the likely candidates are the sign fix-ups of `floor_mod`/`floor_div` and the non-tail recursion in `total`.

### 2.3 Fixes, with estimated gains

| fix | what changes | estimated gain | cost |
|---|---|---|---|
| **Reference counting with in-place reuse** (Perceus, as in Koka and Lean 4). Values are immutable, so a count of 1 means nobody else can see a change: `dict.put`, `text ++`, `list` updates and record `with` can then update in place, and freed values are reused. DECISIONS.md round 2 already calls this "straightforward" for the native backend. | Memory reclaimed; updates in place when unshared. | Word frequency 1.17 GB to under 10 MB, and the 1.5M-word run finishes in about Python's time; the text fold becomes linear (200,000 lines in well under 100 ms); merge sort 644 MB to a few MB. Semantics unchanged. | Medium to high in the interpreter; medium if built into the native backend from the start. |
| **A persistent dict** (a hash array mapped trie, or a B-tree to keep key order for `dict.keys`). | `put` and `remove` O(log n) instead of O(n). | Word frequency from quadratic to n log n even before reference counting; with it, near Python. | Low, about 300 lines in one file. |
| **Static types in the checker** (fix 1 of section 4). | The interpreter stops checking each argument and result at run time. | 5 to 7% on call-heavy code, plus the `pthread_once` (1%). Main value is elsewhere. | Medium. |
| **A native backend for the current grammar**: records, variants, lists, text, closures, effects through the same runtime primitives, reference counting from day one. | Real programs compile through LLVM. | Measured on the prototype: `fib` 147 to 6 ms (25x), Collatz 3,191 to 107 ms (30x). Library-bound programs (`wc`, HTTP) gain less, since their time is already in C. | High. Needs static types first. |
| **Interpreter: resolve names and compile the tree to closures** before running. | No per-node dispatch on kind and no name lookups. | Typically 2 to 3 times for tree walkers. Only worth it if native is far off. | Medium. |
| **Cache the parsed standard modules** (or embed them pre-parsed). | Start-up skips lexing about 34,000 tokens. | 1 to 2 ms per run; matters for test loops that start many processes. | Low. |
| **Native micro-fixes**: use `requires` facts (`n >= 1`) to drop sign fix-ups in `floor_div`/`floor_mod`; keep evaluation counting to a debug build. | | Unmeasured; my IR edits showed the counter isn't the cost. | Low. |

## 3. Missing features

Counts are over 64 files: the 8 real programs and the 56 model-written attempts in `grammar/experiment*`.

| feature | evidence | note |
|---|---|---|
| **`option.map`, `option.and_then`, `result.map`, `result.map_err`, `option.ok_or`** | `case Some(x) then Some(...)` written by hand 62 times in 29 files; `case None then None` 57 times in 28. DECISIONS.md round 4 lists `option.map` as left for later. | Add each with a law (`map(o, f) == match o case Some(x) then Some(f(x)) case None then None end`). Then rule 14's mechanism makes the call the one spelling and the hash treats both alike, so this raises consistency as well as cutting code. |
| **An effectful map or `for_each`** | DECISIONS.md round 4: "the most common workaround", every attempt writes `for ... fold acc = [] do acc ++ [f(x)] end` to map with effects. | `list.map` takes only pure functions. A `list.map_with` (or `uses` on `map`'s function parameter) plus a law. |
| **Sort with a key or comparator, and `list.zip`, `list.enumerate`/`index_of`, `list.fold` as a function** | `list.sort` sorts by structure only. My word-frequency tool needed "sort by count, descending" and the only way is a record whose first field is the negated count. | `sort_by(xs, key)` with a stable sort covers most uses without exposing comparator functions. |
| **A dict that scales, and a `Set`** | Section 2. Only one of 64 files uses `dict` at all, likely because the spec programs didn't need it. | `dict.update`, `dict.entries`, `dict.fold` too. |
| **Floats** | No program could compute a mean, a percentage, a timing ratio or a layout. SEMANTICS.md item 9 states the conditions (one rounding mode, no fused multiply-add unless written, fixed library results). | Needed for GUI, statistics and most "real world" programs. |
| **Bytes and mutable buffers** | `Text` doubles as bytes ("normally UTF-8"); `allocator.intent` models memory as a list of block records; there is no fixed-size array with O(1) update. | A `Bytes` type and an `Array[T]` with unique ownership (in-place updates under reference counting) cover allocators, parsers, network buffers and OS-style code. |
| **Text building** | 44 accumulations of the form `acc ++ ...` in folds across 40 files (text and lists together); on text it is quadratic today. | Reference counting fixes the speed; a `text.Builder` isn't needed then. |
| **Concurrency beyond spawn and join** | Only 1 file uses `task.spawn`. The HTTP server serves one connection at a time. There are no channels, no timeouts, no `select`, and no `net.shutdown` (DECISIONS.md round 3: clients saw resets). | Channels with the existing turn-taking rule keep effects deterministic. |
| **FFI beyond `Int`, `Bool` and `Text`** | `ffi.intent` binds `labs`, `strlen` and `atol`. No pointers, structs, callbacks, or link options. | Needed for OS and GUI work. Opaque handle types (like `net.Conn`) are the natural shape. |
| **Packages and versions** | Modules are found by path, next to the program or in `$INTENT_LIB`. No manifest, no versions. | Imports pinned by content hash fit the graph design directly, as in Unison. |
| **Constraints on generics** (equality, order) | Comparing two functions, or using one as a dict key, is a runtime error (GRAMMAR.md section 9). | `[T: Ord]` would move that to `check`. Needs static types. |
| **Generics and closures** | Already there: type parameters on functions and types, lambdas that capture by value (`s8_closures_capture_values`). | Not missing, listed because the brief asked. |
| **Error handling** | Works: `try` on `Result` and `Option`, rule 17 keeps unread errors out. Missing: converting one error type into another at a `try`, and `try` outside `let`. | Low priority; `result.map_err` covers the first. |

## 4. Ranked across the three areas

Impact first, then cost. "Unblocks" names what can't start until the item lands.

| rank | item | area | impact | cost | unblocks |
|---|---|---|---|---|---|
| 1 | **Type inference in the checker** (annotated signatures, local inference, generics at top level) | DX, speed | very high | medium (likely 1,500 to 2,500 lines of C) | native backend, editor service, generic constraints, dropping runtime type checks, SEMANTICS item 2 |
| 2 | **Option and Result helpers, `sort_by`, effectful map, each with a law** | features, consistency | high | low (module files, plus a few primitives) | |
| 3 | **Machine-readable diagnostics with edits, and a `fix` command** | DX for models | high | low | first-run check rate; an editor service |
| 4 | **Persistent dict, plus `Set`** | speed, features | high | low | |
| 5 | **Reference counting with in-place reuse** | speed, memory | very high | medium to high | long-running servers, large inputs |
| 6 | **Native backend for the current grammar** | speed | very high (25 to 30x measured) | high | needs 1; best built with 5 inside it |
| 7 | **Runtime call stack with argument values; test output with actual values, item shrinking, `--filter`, `--seed`** | DX | medium | low | |
| 8 | **`fmt` and `doc` for the current grammar** | DX | medium | low | |
| 9 | **Floats with fixed semantics** | features | medium to high | medium | GUI, statistics |
| 10 | **Editor service** (diagnostics, hover type, go to definition) | DX | high for people | medium | needs 1 |
| 11 | **Bytes and unique mutable arrays** | features, speed | medium | medium | OS-style and parser code |
| 12 | **Channels, timeouts, `net.shutdown`** | features | medium | medium | concurrent servers |
| 13 | **Richer FFI** | features | medium | medium | OS and GUI |
| 14 | **Hash-pinned packages** | DX | medium | medium | sharing libraries |
| 15 | **Interpreter speedups** (closure compilation, cached standard modules) | speed | low to medium | medium | only if native is far off |
| 16 | **Smaller checker fixes**: sort errors by line, keep parsing after an error, "did you mean", right first error for a missing `uses`, flag unused effects, a "no floats yet" message | DX | low each | low | |

## 5. Recommended first step

Type inference in the checker. It turns `check` from "the grammar is respected" into "the program is well-typed", which is the feedback a model acts on, and every large later item (native code, an editor service, constraints, cheaper runtime checks) needs it. Items 2, 3 and 4 are small and independent and could run alongside.

It changes `grammar/ref/check.c`, which the contracts work is also changing, so it should start once that lands or be coordinated with it.

## Files

- `bench/`: benchmark programs in Intent, Python and C, `run.sh` to reproduce, `gen_words.py` for inputs, `best.sh` for best-of-N timing.
- `dx/`: the walkthrough programs (`freq.intent`, `t.intent`, `deep.intent`) and `meas.py`, which reports wall time and peak memory and kills a run above a memory cap.
