# What makes an Intent program mean one thing

**Goal.** One program has exactly one meaning, and one observable behaviour for the same
effect inputs, on every machine and in every build: interpreter or native, `-O0` or `-O2`,
gcc or clang, one core or many, address randomisation on or off, first run or tenth.

**The measure.** `harness/determinism.py` checks this without model sessions or network, so its
score only moves when the language or the tool changes. It is the thing to keep honing:
add a rule test to `rules/` for each new rule or bug, and keep the score at 0.

```
sh semantics/harness/build.sh grammar/ref /tmp/builds         # five builds (one native), and one that skips contracts
python3 -I semantics/harness/determinism.py . /tmp/builds     # full run, 14 to 21 minutes on 4 cores
python3 -I semantics/harness/determinism.py . /tmp/builds --quick   # gcc -O2 against native, about 4 minutes
```

The latest full result is in `results/latest.md`: 92 of 92 rule tests pass in all five builds,
the native one among them, 447 program and command pairs give identical output across 11,622
runs, no sanitizer reports, 13 groups of same-hash functions agree on every input tried (no
inputs dropped), 189 programs (the HTTP server among them) replay their recordings byte for
byte in 2,457 replays, 251 programs give the same output with every contract skipped, except 6
that stop at a broken contract after the same output, and no run or test of the 111 programs
that pass `check` meets a type error or a value no `match` case catches, and all 99 real
programs, library modules and rule tests are already in the one written form `fmt` gives them,
and 396 copies of them printed at other widths or respaced come back to it. Score 0, with
nothing counted apart, in 982 s, with at most two sanitizer runs at once (four together, each holding
about 3.5 GB on the deepest recursion tests, ran out of the machine's memory). 111 programs pass `check` (106 before the five S20 rule tests, 100 before S19, 92 just after it), and fewer same-hash groups can be
run than before S19 (13 with the S20 rule tests, from 19), because 8 of the model-written servers from the
grammar experiments that passed before recurse without a `decreases` on reads from the network
and an accept loop (rule S19); they fail `check` the same way in every build. The 7 model-written
wc programs S19 also stopped pass again, since `check` now works out their measures. A build with S19's measure step taken out fails 3 rule tests, two of them by
running until the harness stops them. A native build with one planted bug
scores 4 in a quick run, whether the bug is a block that counts no level or the parts of an
expression taken in written order; a direct call that counts its frame as one level scores 9,
and `int.floor_mod` that subtracts its correction instead of adding it scores 3. The tool before the program-wide cap scores 3 in a quick run (its two tasks each hold 1.2 GB, and its message names a task), the one before rule S17 scores 7 in a quick run (the machine killed it partway through 4 rule tests, which is the failure S17 is for), the one before S16 scores 3, the one before S15 scores 2,
the one before S14 scores 4, a copy without the type pass (rule S13) scores 11, and one that
lets a checked `ensures` stop a last-step call again, as before S12, scores 2. Before rules S1 to S9 the tool scored 468 on the first three
parts: 27 rule tests failing, 248 differences between runs (including a constant that fails or not depending
on the environment), 192 sanitizer reports and one hash that gave two results. A copy of the
current tool changed so that a replay reads the real clock and writes files scores 5.

## 1. What is observable

A program's behaviour is:

- the bytes it writes to standard output and standard error, in order on each stream;
- what it does through its other effects (files written, bytes sent, programs called);
- its exit code: what `main` returns, 0 if it returns `Unit`, or 1 if it fails.

A broken contract is a failure like any other, and which contracts are checked is part of
the meaning (rule S12), not a choice of command or option. A program with a type error has no
meaning at all: `check`, and so every command, rejects it before anything runs (rule S13),
and so does it reject a `match` that some value would get through (rule S14).

Effect inputs (the clock, the environment, files and network read, standard input,
arguments and foreign calls) are inputs, like arguments, and so is when an input that waits
for the world arrives (a line of standard input, a connection, bytes from a socket). The order
of tasks' effects is not an input: rule S10 fixes it. Determinism means the same inputs give
the same behaviour; it doesn't make the clock stop. Rule S11 records the inputs, so a run can
be given them again.

A failure's message (which function, which line, which value) is a diagnostic, not part of
the behaviour. That it failed is part of the behaviour. Among pure parts that could each fail,
which one is reported is unspecified, as with GHC's imprecise exceptions, so a compiler may
reorder pure code. The reference tool always reports the first in written order, so in
practice the message is fixed too, and the harness compares it.

## 2. Where meaning could vary: the audit

Each row was confirmed with a probe program (in `probes/`) or by the harness before it was fixed. "One hash, two behaviours"
means two spellings the hash treats as one program behaved differently, which breaks the
hash's promise outright.

| # | Source | What happened | Kind | Rule |
|---|---|---|---|---|
| 1 | Effects inside one operator, `tick("a") + tick("b")` | Hashed as one program with its operands swapped, so the two spellings printed `a b` and `b a` | one hash, two behaviours | S1 |
| 2 | Effects in arguments, with parameters reordered by type | The same: argument order was canonicalised, effect order was not | one hash, two behaviours | S1 |
| 3 | Effects in record fields and `with` updates | Fields are hashed in sorted order but ran in written order | one hash, two behaviours | S1 |
| 4 | A pure `let` that can fail, against writing it inline | Hashed the same; the `let` version failed and the inline one printed 0 | one hash, two behaviours | S2 |
| 5 | Laws: `option.unwrap_or(o, d)` and the `match` it stands for | The call evaluates `d`, the `match` doesn't; one failed, one printed 1 | one hash, two behaviours | S3 |
| 6 | Dicts or functions as dict keys | Ordered by memory address: `dict.values` came back in a different order, and `dict.has` was false for an equal key | varies with memory layout | S5 |
| 7 | `list.par_map` with several failing items | Which failure was reported changed from run to run | varies with schedule | S4 |
| 8 | Deep recursion | Worked in `list.map`, crashed in `list.par_map` (smaller thread stack); the crash point differed by build | varies with build and thread | S6 |
| 9 | A range longer than an Int can count | Crashed | crash | S9 |
| 10 | Joining a task twice | Crashed | crash | S7 |
| 11 | Tasks not joined when `main` returns | Killed mid-way, so whether their output appeared depended on timing; a failure in them was lost | varies with schedule | S7 |
| 12 | A function made inside a `for` loop | Saw the loop's last value, not the one it was made with (90 instead of 60) | wrong meaning | S8 |
| 13 | `main` returning 256 | The system kept the low byte and reported success | silent overflow | S9 |
| 14 | `text.repeat`, `text.pad_left` with huge counts | Size arithmetic could overflow | crash | S9 |
| 15 | Two tasks printing | Lines could tear mid-line, and the order of whole lines changed from run to run | varies with schedule | S7, S10 |
| 16 | A record or constructor with more than 64 fields | Wrote past a fixed buffer | memory error | tool fix |
| 17 | `list.par_map` inside `list.par_map` | Shared one job table between threads | data race | tool fix |
| 18 | `intent-ref call f 99999999999999999999` | Silently became the largest Int | silent overflow | tool fix |
| 19 | A constant first read inside `list.par_map` | Two threads computed it at once, and the second reported "constant depends on itself": the program failed every time in `par_map` and never in `map` | varies with schedule | S4 |
| 20 | A constant that fails, read inside `list.par_map` | Reported its real failure or "depends on itself", depending on timing | varies with schedule | S4 |
| 21 | Type checks of results on two threads at once | A lazily filled table of type names could be seen half filled: "'main' promises Unit but returned Unit", found by the harness in one gcc `-O0` run | varies with schedule | tool fix |
| 22 | `main` failing while a task prints | The program exited at once, so how much of the task's output appeared depended on timing: 838 to 3,766 lines in 8 runs of one program | varies with schedule | S10 |
| 23 | Tasks started under `intent-ref call` | Not joined, so `call` could return before their effects happened | varies with schedule | S7, tool fix |
| 24 | Any run that reads the clock, files, the network or standard input | Couldn't be repeated, so a bug seen once couldn't be looked at again, and the harness had to mask digits | not reproducible | S11 |
| 25 | A `requires` broken only on a function's call to itself | `test` failed and `run` printed 2: `test` checked every call, `run` only calls between functions | varies with command | S12 |
| 26 | `--contracts=off` | A contract that would have failed was skipped, and the program printed a result | varies with option | S12 |
| 27 | An `ensures` on a function whose last step is a call | Checking it stopped that call being a last step. A loop of 3,000,000 steps with an `ensures` that always held ran out of depth under `test`'s checking, and `even` and `odd` calling each other ran out under every mode, though the same logic without the `ensures` ran | one hash, two behaviours | S12 |
| 28 | A contract that fails while it is worked out (a division by zero in a `requires`) | Reported as an ordinary failure, so nothing said it came from a contract, and `--contracts=off` skipped it | varies with option | S12 |
| 29 | A branch, case, example or lambda of the wrong type that a run doesn't reach (`if b then 1 else "never"` in a function that promises `Int`) | Passed `check` and ran; the mistake waited for an input that reached it | varies with input | S13 |
| 30 | `1 == "1"`, `[1] == 1`, a generic `pick[T, U]` returning its `U` as a `T`, a `Dict[Int, Text]` looked up with a `Text` key | Passed `check` and ran to the end with an answer (always false, the wrong value, never found) and no failure anywhere | wrong answer, silently | S13 |
| 31 | Any other type error: a `Text` passed for an `Int`, `x + 1` with `x: Text`, a field read from the wrong record, `try` passing on the wrong error type | Passed `check` and failed when run, at the first input that reached it. All 35 wrong probe programs passed `check`: 29 failed when run and 6 never did (rows 29 and 30) | found only at run time | S13 |
| 32 | A field name two records share (`lines` in `Counts` and `Options` in `wc.intent`) | Hashed by its name, because the checker couldn't tell which record a read was from, so renaming it changed the hash of 8 of wc's functions where renaming any other field changed none | varies with spelling | S13 |
| 33 | A match whose cases cover a constructor only through nested cases (`Ok(Some(x))` and `Ok(None)`) | Rejected as not handling `Ok` | false rejection | S14 |
| 34 | A list match with `[]`, `[x]` and `[x, y, z, ..rest]` | Passed `check` and failed when run on any two-item list ("no case matches [1, 2]") | found only at run time | S14 |
| 35 | A replay after an edit to a contract alone | Stopped where the new contract failed, with no note, because the recording held only the logic hash | unexplained stop | S15 |
| 36 | A chain of last-step calls through a function value, into a function with an `ensures` (`spin` and `bounce`) | Each call into `bounce` was checked and its `ensures` waited as one level, so 4,100,000 steps ran out of depth where the same logic without the `ensures` ran | varies with spelling | S16 |
| 37 | Memory (found by the developer-experience review, `review/REVIEW.md`) | Nothing was ever freed and every `dict.put` copied the whole dict: counting 20,000 words held 1.2 GB, 1,500,000 words ran past 2.5 GB, and a loop that never ends grew until the machine stopped it, at a point that depends on the machine | varies with machine | S17 |
| 38 | A closure stored in the frame it was made in (found while adding S17) | Each held the other, so neither was ever freed: a step making two closures leaked 10 KB each time, and 300,000 steps ran out of memory | leak | S17 |
| 39 | `list.par_map` near the memory cap (found while adding S17) | Values handed to its workers stopped counting as held, so `par_map` finished where `map` ran out of memory, though a law says they are one program | one hash, two behaviours | S17 |
| 40 | `a + b`, `a - b` and `a * b` with two operands of the wrong type (found while adding S18) | Which one the error named was left to the C compiler, since C doesn't fix the order of a call's arguments; a program that passes `check` can't reach it | varies with build | S18 |
| 41 | Interpreter against native code | There was no native build for the current grammar, so whether compiled code means the same couldn't be checked | untested | S18 |
| 42 | Memory across tasks (open item 2 of the last round) | Each task had its own 2 GB, so two tasks each holding 1.2 GB ran, and a program with many tasks could hold many times the cap, failing where the machine ran out | varies with machine | S17 |
| 43 | Recursion that never ends (asked for after S17) | A function calling itself with the same arguments ran until the depth limit, and a last-step chain through a function value, or a last-step call by name, ran flat for ever, so the program hung with nothing to say why | hangs | S19 |
| 44 | Work that finishes, but not soon (open item 7) | Ackermann's function, a `for` over a range 10^18 long, or `forever` code that stopped having effects ran for as long as the machine let it, with nothing to say why | hangs | S20 |
| 45 | Logic hashes (open item 3) | 64 bits, so two different functions shared a hash by chance about once in 2^32 pairs, and then one would be taken for the other | one hash, two programs | 128 bits |

## 3. The rules

"Core" rules are about the language and hold for any library. "Library" rules are promises
of one standard module, stated in its file, and a module of your own needn't follow them.

**S1. One effect per expression (core).** Of the parts of one expression (an operator's
operands, a call's arguments, a constructor's or record's fields, a list's items, the holes
of a text, the updates of a `with`, a range's ends, a loop's source and starting value), at
most one may have effects. The checker refuses more, and says how to fix it:
`let x = A` on its own line. The pure parts are computed first, in written order, then the
one effectful part. Lines of a `do` block still run in written order.
*Why core:* the hash may reorder parts (operands, arguments, fields), so effect order must
never depend on part order. *Cost:* a program names an intermediate result now and then.
None of the 40 model-written programs from the grammar experiments was newly rejected;
`examples/real/parallel.intent` needed one change (two `task.join` calls on their own lines).

**S2. Lets are strict (core).** `let x = e` computes `e` where it stands, used or not, as
the line order suggests. A `let` whose expression can't fail (literals, names, field reads,
comparisons, constructors of such parts) is still only a name, so the hash treats it and
writing it inline as one program. A `let` that could fail (arithmetic, calls) is a step in
the hash, so `let big = a * a` followed by `if c then big else 0` is a different program
from `if c then a * a else 0`, because it is.
*Cost:* the hash merges fewer spellings. On the round 6, 9 and 11 experiments, the share of
functions matching another attempt was unchanged (43%, 51%, 44%). *Rejected:* making lets
lazy kept every merge but moved work past the effects around it; `parallel.intent` then
timed `list.map` at 0 ms, because the work happened after the second clock read.

**S3. Laws must be sound (core).** A law's left side is a call, which computes all of its
arguments; its right side may use a parameter only on some paths. Code is merged with a law
only when every parameter the right side might not compute is bound to code that can't fail,
and no parameter is bound to code with effects. So `match o case Some(v) then v case None then 0 end`
is still `option.unwrap_or(o, 0)`, but with `a * a` as the fallback it isn't.
*Cost:* fewer merges, only where the merge was wrong.
The same holds for `option.map`, `and_then`, `ok_or`, `outcome.map` and `map_err` (Nov 29): `option.ok_or(o, e)` merges with its `match` only when `e` can't fail. `option` and `outcome` are loaded for their laws in every program, so a hand-written two-case `match` over an `Option` or a `Result` hashes as the helper's call whether or not the file has a `use` line.

**S4. `list.par_map` has `list.map`'s outcome (library, `list`).** Its result, and its failure,
are `list.map`'s: if any items fail, the failure reported is the one at the lowest index, as
`list.map` would reach first; items after it may be skipped. An item before it that never
finishes keeps `par_map` from finishing, as it would keep `map`.
A constant is computed once, by the first item to need it; items that need it meanwhile
wait for its value, or its failure, so every item sees the same one.
*Cost:* none on success; on failure it waits for the workers already running.

**S5. Values have one order (core for `==`, library for `dict`).** `==` is structural for
every type that has structure. Functions and handles have no equality or order that doesn't
depend on where they sit in memory, so comparing or sorting them, or using them as dict keys,
is a runtime error. Dicts compare by their entries, so a dict can be a key.
*Cost:* a program can't use a function as a key; nothing in the experiments did.

**S6. One depth limit (core).** Evaluation may nest at most 4,000,000 levels, the same on
every thread and in every build. A level is one expression evaluated inside another, plus
`1 + slots / 8` for each call's frame, where slots are the call's parameters and lets.
A call in last position (section 9 of the grammar) doesn't nest. `depth(n) = if n == 0 then 0 else 1 + depth(n - 1)`
takes 5 levels a call, so `depth(799998)` runs inside `list.map` or `list.par_map` and
`depth(799999)` fails with the same message in both, in all four builds.
Each evaluator thread reserves 8 GiB of address space for its stack, committed only as it
is used; the most measured was 1,130 bytes a level (gcc with ASan), so the limit is reached
with almost half the stack to spare.
*Cost:* a deep program fails cleanly instead of crashing; the sort in `examples/real/sorting.intent`
needs 700,000 levels. Counting levels costs a few percent (section 5).

**S7. A program ends when its tasks end (library, `task`).** Tasks not yet joined are joined
when `main` returns, so all their effects happen; a failure in any task is the program's
failure. Joining a task again returns its result again (or its failure again). Each line
written with `console.write_line` or `console.error_line` is written whole.
The order in which tasks' effects interleave is fixed by S10.

**S8. Closures capture values (core).** A function value keeps the values its free names had
when it was made, even inside a loop that rebinds them.

**S9. No silent overflow (core).** Integer arithmetic that overflows is an error (it was
already); so is a range longer than an Int can count, an exit code outside 0 to 255, and a
`text.repeat` or `text.pad_left` result larger than 2^40 bytes.

**S10. Tasks take turns at effects (library, `task`).** Main is task 0, and each `task.spawn`
gives the next id, counting across the whole program. Every effect is an event, and events
happen one at a time: the task whose turn it is does its next event (an effect, a spawn, a
join, finishing, or failing), then the turn passes to the next task in id order that can go,
wrapping round. A task can't go while it waits in `task.join` for a task that hasn't finished,
while it waits for the world, or once it has finished. Pure work isn't an event, so it runs on
every thread at once, and `list.par_map` is unchanged. A failure that ends the program happens
at its task's turn, so the other tasks have done exactly the same events when it stops.
`console.read_line`, `net.accept` and `net.read` wait for the world without holding the turn,
so a server whose tasks wait on sockets doesn't stall the others; where such an input lands
among other tasks' events depends on when it arrived, which S11 records.
Two tasks that print 3 lines each give `a 0, a 1, b 0, a 2, b 1, b 2` on every run.
*Cost:* a task that computes for a long time while it has the turn holds up the other tasks'
effects (not their pure work) until its next event, and one that never reaches an event holds
them up for good. Turns are handed over with a short spin on machines with more than one core, so
two tasks printing 100,000 lines each run a little faster than before on 4 cores, but 5 times
slower on one core, where the turn changes hands at every line (section 5). Tasks are
deterministic but no longer a way to overlap effects that don't wait for the world.
*Rejected:* running each task to its end at `task.spawn` (as if the spawn were a call) is
simpler and also fixed, but a task serving connections would then block the program.

**S11. A run can be recorded and replayed (tool).** `intent-ref run --record=FILE` (or
`call`) writes every event to FILE as one line: its number, its task, the effect, its
arguments and its result. `--replay=FILE` runs the program again with every input taken from
FILE: arguments, standard input, files, the clock, sockets and C calls. It writes console
output again, since that is the run's output, but writes no file, opens no socket and calls no
C function. The replay checks each event against the recording, and at the first one that
differs it stops with exit code 3 and names both, adding whether the program has changed
since it was recorded (its logic hash is in the recording). So a recording of a bug can be
replayed after an edit, and runs exactly until the edit changes what happens. Recordings made
before S12 named a contract mode; the tool asks for those to be recorded again. Since S15 the
recording also says which contracts the run was checked under.
*Cost:* nothing unless asked for; a recording holds every input the run read, including file
contents and network bytes, so it is as private as that data.

**S12. Contracts are part of the meaning.** A call checks the callee's `requires` before its
body and its `ensures` on the result, the same way in `run`, `call`, `test` and a replay;
there is no `--contracts` option. Calls inside one recursion group check nothing. A group is
a set of functions that call each other directly: one function calling itself, or `even` and
`odd` calling each other. The tool finds groups as the strongly connected parts of the graph
of direct calls, so a contract is a promise to the rest of the program, not to the function's
own steps. Contracts are pure, so checking one can only stop the program: a broken contract,
or one that fails while it is worked out (reported as broken, with the reason), fails the
call, and nothing else changes. The harness's part 5 checks that by running every program a
second time with every contract skipped.
A function with an `ensures` still makes its last-step call a last step: the `ensures` waits,
with the parameters, and is checked on the final result, innermost first, as if each call had
returned in turn. Each waiting `ensures` counts as one level toward the depth limit (S6), so
its memory is bounded.
The logic hash fixes the value and the spec hash the contracts, so two functions with one
logic hash give the same result unless one of them stops at a broken contract; the hash
check now compares them that way, with contracts checked (before, it had to switch them off).
*Cost:* nothing measurable (section 5). `run` checks what it checked before, less the calls
inside a group of several functions, and `test` checks less than before.
*Rejected:* checking every call, as `test` did. `merge` in `sorting.intent` requires both
lists to be sorted, and checking that on each of its own steps makes the sort quadratic:
8,000 ints took 26 s instead of 0.08 s, so the example's 100,000 would take over an hour.
Checking every call except where a proof shows the check can't fail is the better rule, but it
waits on a prover. Making contracts a testing feature only leaves a program that breaks one
with a result in one place and a failure in another.

**S13. Every expression has one type before the program runs (core).** `check`, which every
command runs first, gives each expression a type. Parameters, results, record fields and
constructor fields are written out; the checker works out the rest by unification, with fresh
types for a generic function's type parameters at each call (the library's generic functions
included, and a `let` that names one). A program in which any part would meet a value of the
wrong type is rejected, whether or not a run would reach that part: a branch nobody takes, a
`requires`, an `example`, a lambda never called. Inside a generic function its type
parameters are different types, so `pick[T, U]` can't return its `U` as a `T`. `==` and `!=`
compare two values of one type, so `1 == "1"`, which was always false, is an error. `++` joins
two Texts or two Lists of one type, a hole in a text takes `Int`, `Bool` or `Text`, and `try`
keeps the error type: it needs a function that returns `Result[_, E]` for the same `E`, or an
`Option` for an `Option`. A field is found by the type of the value it is read from, so two
records may share a field name and each read still has one type. The hash uses what the
checker found: every field read and every `with` names its field by its place in that
record, so renaming a field two records share leaves the hash alone, as renaming any other
field always did.
This is part of determinism because a program with a type error behaved one way on the inputs
tried and another way on the rest, and S2 and S3 rely on knowing which parts can't fail; that
is now checked, not assumed. The evaluator keeps its own type guards, and the harness's part 6
checks that no program which passes `check` ever reaches one.
The messages say what the value is and what wanted it: "this is Text, but 'twice' takes Int
for 'x'", "this is fn (Text) -> Int, but 'list.map' takes fn (Int) -> _ for 'f'".
*Cost:* `check` on every real example and library module takes 0.043 s instead of 0.038 s, and
runs and tests are unchanged within this machine's noise (section 5). Every real example,
library module and model-written program that passed `check` before still passes.
*Rejected:* inferring parameter and result types too. Signatures stay written out, so each
error is reported where the mistake is, against a type someone wrote, and inference never
reaches past one function, so an edit can't change the types of code elsewhere.

**S14. Every `match` catches every value, nested cases included (core).** `check` works out
whether some value gets through every case by the usefulness search of Maranget ("Warnings
for pattern matching", 2007): a column of patterns is split by constructor, a list being `[]`
or an item followed by a list, and a constructor counts as covered when its cases together
cover every value of its fields. So `Ok(Some(x))` and `Ok(None)` cover `Ok`, `Some(true)` and
`Some(false)` cover `Some`, and `[]`, `[Some(x), ..rest]` and `[None, ..rest]` cover a list.
When a value gets through, the message names one: "this match over Result doesn't handle:
Ok(None), Err(None)", "this match over a list doesn't handle: [_, _]". A variant is still
never matched by a top-level `_`, and numbers and text still end with a catch-all.
Before S14 the check looked only at the top of each case, and it was wrong both ways. It
rejected matches that catch every value, as above, and it passed a list match with `[]`, `[x]`
and `[x, y, z, ..rest]`, which failed when run on any two-item list. The second is a failure
that waits for an input, as in S13, so S14 is part of the same rule: what passes `check` can't
fail for a reason `check` could see. The harness's part 6 now also looks for "no case
matches" in every run of a program that passes `check`.
*Cost:* none measurable: `check` on every real example and library module takes 0.047 s
before and after. Every program that passed `check` before still passes, and only one probe
program changed: `semantics/probes/s13/g14_nested_match.intent` is now rejected for its
type error instead of the match.
*Rejected:* letting `_` cover the other constructors of a variant once nested cases made the
check exact. The top-level rule is there so that a new constructor makes every `match` that
doesn't handle it an error, and nesting doesn't change that.

**S15. A recording knows the contracts it ran under (tool).** Beside `main`'s logic hash, a
recording (format 3) keeps a hash of every `requires` and `ensures` the run could check: those
of every function the target reaches through its body or through a contract, each tied to
that function's logic hash and sorted, so the order functions are reached in doesn't matter.
Contracts are in the spec hash, not the logic hash (S12), so before S15 a replay after an edit
to a contract alone stopped where the new contract failed and gave no reason. Now it adds "a
contract has changed since it was recorded; the logic hasn't". A logic change is still
reported as "the program has changed". Format-2 recordings, which have no contract hash,
still replay, and only their logic is compared.
*Cost:* the hash is worked out once, when a recording or a replay starts: recording `wc`
takes 5.9 ms before and after.

**S16. A chain of last-step calls checks a function's contracts once (core).** When a chain
of last-step calls comes back to a function it has already entered, that call is the
function's own step, as a call inside its recursion group is (S12), so its `requires` and
`ensures` aren't checked again. This finds recursion through a function value, which the
groups can't see: `spin` passing itself to `bounce`, which calls it as its last step. Before
S16 every call into `bounce` was checked and each `ensures` waited as one level of depth, so
the chain stopped at 4,000,000 levels where the same logic hash without the `ensures` kept
going. Now the chain checks `bounce` once, when it enters it, and that `ensures` is checked
on the final result with the parameters of that call, so a broken one names the call that
entered the chain. A chain's waiting checks are now at most one for each function with a
contract, however long it runs.
A call that isn't a last step starts a chain of its own, so recursion through a function
value that isn't a last step still checks each level, and uses one level of depth for each
call whether or not it has a contract, as the same logic without one does.
Since S19 a chain like `spin`'s runs flat only in code that uses `forever`; elsewhere a
last-step call through a function value takes a level, so the chain ends at the depth limit.
*Cost:* none measurable: a chain keeps a short list of the functions with contracts it has
entered, and `test` on every real example and library module gives the same output.
*Rejected:* finding the groups through function values before the program runs. Which
function a value holds is known only when it runs, so the groups would have to guess, and a
guess that differed between a check and a compiler would be two meanings for one program.

**S17. A program holds at most 2 GB of values, all its tasks together, counted the same everywhere (core).** A value is
freed when nothing holds it any more, so only what a task holds at once counts: a loop that
makes 4 GB of text in 2 MB pieces finishes, and a loop that never ends doesn't grow. The count
is the bytes the values ask for (a 16-byte header, then the text's bytes, or 16 bytes for each
item of a list or field of a record, and so on), not what the machine hands back, so it is the
same in every build and on every 64-bit machine, whatever the allocator. A program that would
hold more than 2 GB fails before it asks for the memory, at the same step every time, with
"out of memory in 'f': the program would hold N MB of values at once, and a program may hold
2048 MB". All of a program's tasks share the cap. Pure work runs on every thread at once (S10),
so what the other tasks hold at a given moment is timing; what counts instead is what each
held at the start of its own last event, and events come in turn order, so that total is the
same at each event on every run. A task whose count and the others' come to more than 2 GB
fails at its turn, before the event; between its events it may hold 2 GB less what the others
held at its last event, so it fails at the same allocation every time, even if one of them
has finished meanwhile (`s17_one_cap_for_the_program`, `s17_cap_checked_at_each_turn`). A
task that has finished counts for nothing (`s17_finished_task_frees_its_share`). A value
handed to another task (a function given to `task.spawn`, a task's result) stops counting for
the task that made it and counts for no task, since which thread frees it is timing. Values `list.par_map`
hands its workers still count for its caller, and its items are counted in list order, each
starting with what the items before it kept, so it runs out exactly where `list.map` would.
Freeing is what makes the cap a rule and not a wall: without it, where a program failed
depended on the machine's memory, and almost every long program would have.
*How:* each value carries a count of the names, lists and closures that hold it. Before a
program runs, the tool marks each name's last read in a function body (backward liveness, in
the order the evaluator works), and at that read the value moves out instead of being shared.
A value with one holder can then be changed in place by `dict.put`, `dict.remove`, `++` on
text and `with` on a record, since nothing else can see it; a dict built by a fold is updated
in place instead of copied at every step. This is the scheme of Perceus (Reinking, Xie, de
Moura and Leijen, "Perceus: Garbage Free Reference Counting with Reuse", PLDI 2021), used by
Koka and Lean. Intent values are immutable, so they can't form cycles, and counting frees
everything with no collector and no pauses. The one way to a cycle was a closure: it kept the
frame it was made in, and when it was stored in that frame each held the other, so a step that
made two closures, one calling the other, was never freed (1 GB after 100,000 steps). A
closure now keeps a copy of the frame as it was when the closure was made, as S8 already did
in a function with a loop, and the copy exists before the closure does, so it can't hold it. Whether a change happens in place is never
visible: the rule test `s17_in_place_is_invisible` holds an old dict through a name, a closure
and a list, and each reads the same afterwards.
*Cost:* see part 5. Programs that build a dict or text in a loop are 30 to 50 times faster and
hold 300 times less memory, and 1,500,000 words now count in 0.56 s in 109 MB, where they ran
past 2.5 GB. Loops of arithmetic and calls are 5 to 10% slower, since every call now counts
its arguments in and out, and `wc` on 10.8 MB is 0.02 s slower and 8 MB bigger, since each of
its 1.9 million words now carries a header.
*Rejected:* a tracing collector. When it runs would vary with timing and the machine, and the
cap would have to count what is reachable at a collection, which is not the same step in
every build. A cap on the machine's own memory use (its resident size) was rejected for the
same reason. For the cap across tasks, reading the other tasks' counts as they are at each
allocation was rejected, since that is timing, and so was a cap the tasks reserve from, taking
the turn whenever one grows: it would bound the machine too, but a task that grows would wait
for each other task's next event, so pure work in one task would stall the others.

**S18. A native build takes the evaluator's steps (tool).** The native build (`make native`,
or `-DINTENT_NATIVE`) compiles every function and closure body to LLVM IR before the program
runs, builds it with clang `-O2` and loads it, so the calls run machine code instead of
walking the tree. LLVM is the project's chosen target, not Rust. What it computes is fixed by
rules S1 to S17, so the compiled code has to take the same steps: the parts of an expression
in the order of S1, the same levels counted for S6 (a compiled body fails at 4,000,000 levels
at the same call), the same values counted, moved and freed for S17, and the same checks with
the same messages. Integer arithmetic (with overflow checks), comparisons, `and`, `or`, `not`,
`if`, blocks, `let`, `try`, `for` over a range or a list, matches on numbers and booleans, and
names are compiled inline. Calls, other matches, records, lists, `with`, holes and ranges call
the helper in `eval.c` that does that step, so the two share every check. Text literals,
constants and making a closure are handed to the evaluator whole.
A call from one compiled body to another takes `call_fn`'s steps in the IR, in its order: the
levels for the call and its frame (S6), the call counted, each argument's type checked, a frame
on the stack, the callee's effects set, the result's type checked, the frame's values freed
(S17). It does this only when `call_fn` would check no contract on that call (rule S12: the
caller is in the callee's recursion group, or the callee has none) and the frame can live on
the stack (no closure or task keeps it, no `try`); any other call goes through `call_fn`. A last
step that calls another function is handed to `call_fn`'s trampoline from where the compiled
call left it, so a contract owed there is still checked (S12, S16). A body whose last step calls
itself goes round again in place, with the frame freed, the arguments checked and the call
counted as the trampoline would, when the function has no `ensures` to keep waiting. Int and
Bool parameters, and lets that always hold one, are read from registers: each slot belongs to
one name, only a move changes it, and they hold no reference, so the frame keeps its copy for
anything else that reads it. `int.floor_div`, `floor_mod`, `trunc_div`, `trunc_rem`, `min`,
`max` and `abs` are worked out inline on two Ints whose division can't fail; anything else goes
to the builtin, which gives the error.
Compiled code is kept in a cache keyed by the IR's hash, which names no addresses, so a
program is built once (0.2 s for `fib`, 0.34 s for `wc`) and later runs start 1.4 ms later
than the evaluator's. The harness runs the native build as its second build, so `--quick`
compares it with gcc `-O2`, and every rule test, run, replay and contract check covers it.
*Found on the way:* `a + b` with two values of the wrong type named whichever one the C
compiler checked first, which C leaves open; the evaluator now checks `a` first. The type
checker rules this out for a program that passes `check`, so no test could see it.
*Cost:* see part 5. Against the evaluator, recursion is about 6 times faster and a loop of
calls about 14 times; work in the library's C (`wc`, counting words) is about the same.
*Rejected:* compiling to Rust or C. Either would bring a second compiler's rules on
evaluation order and overflow; LLVM IR states each step. Also rejected: jumping straight back
to the top of a body from its last step. The trampoline frees what the enclosing steps hold
when the body returns, so a jump would free less, or later, and S17's count would differ.

**S19. Every recursion shows why it finishes, or says it runs for ever (core).** A function
that can call itself again, directly or through others that call it back (its recursion
group, the strongly connected part of the graph of calls by name, as in S12), must have a
`decreases` clause: an Int that is 0 or more and smaller at every call of the group. `check`
rejects a recursive function without one, a `decreases` on a function that can't recur, and a
`decreases` that calls its own group. The measure is worked out as a clause is, purely, after
the callee's `requires` and before its body, in every build including the one that skips
contracts, as the depth limit is: a call from inside the group fails when it isn't 0 or more
and smaller than the measure of the call that made it, with the parameters and both values in
the message. So a recursion that wouldn't finish fails at the first call that doesn't go down,
at the same call in every build, instead of running until the depth limit or for ever.
A call into the group from outside it, from a clause, or from a library function that calls
back (`list.map`, `list.par_map`) starts afresh, so each entry is measured on its own.
Code meant to run for ever, a server's accept loop or an event loop, says so with the
`forever` effect, from the library module of that name (`uses console, forever`), and has no
`decreases`. Callers must list their callees' effects, so `forever` reaches `main`'s
signature, and a hang can only happen where a signature says so. Pure code can't use it.
`for` runs over a list or a range, which is finite, so it needs nothing. A last-step call
through a function value, which no group can see (S16), runs flat only in `forever` code;
anywhere else it takes a level of depth, so such a chain ends at the depth limit (S6).
Waiting for input (`net.accept`, `console.read_line`) is not a loop: the program waits for the
world, which a recording replays. What C does through `ffi` is outside the check, and a join
can't wait for itself, since a task never gets its parent's handle.
In the real examples 12 functions in 6 of the 8 programs needed a `decreases`, most of them
the length of a list or the bytes still to read (`decreases list.length(lines)`,
`int.max(0, want - text.byte_length(have))`), and 7 library functions did; the HTTP server's
`serve` and `main` are the only code that uses `forever`. A Collatz loop has no known measure,
so it has to say `forever`, which is honest: no one knows that it finishes.
*Found on the way:* nothing else in the tool could run without end: every other loop is a
`for`, a builtin over a list, or a wait on the world.
*Cost:* a function with a `decreases` works out one more expression per call. The common
measures (a parameter, `n - k`, the length of a list parameter, and sums of those) are run as
a few steps instead of a clause, and the native build compiles them inline. See part 5.
*Not covered:* finishing in principle isn't finishing soon. Ackermann's function has a
measure and a range can be 10^18 long, so a program can still run for longer than anyone
waits. A step budget would bound that, at the cost of choosing a number.
*Measures check works out (Nov 29).* A function that calls only itself, with no `decreases`
and no `forever`, gets a measure from `check` when one of three fixed shapes proves that
every call goes down, tried in this order, the first that fits taken:
1. *Lists.* Each call passes every list parameter in the measure either unchanged or as the
   `..rest` of a list pattern on it, with fewer elements put back in front than the pattern
   took off (`tiles([b] ++ rest, ...)` after `case [a, b, ..rest]`), and shrinks at least
   one. Measure: the sum of their lengths in parameter order, `list.length(a) + list.length(b)`.
2. *Counting down.* An Int parameter is passed as `n - c`, `c` a literal of at least 1, where
   the conditions around the call show `n >= c`: the branch of an `if`, the cases of a
   `match` after `case 0`, and the lower bounds in `requires`, which the call must keep.
   Measure: `n`.
3. *Counting up.* An Int parameter is passed as `i + 1` where a condition around the call
   shows `i < B`, with `B` made of literals, parameters passed on unchanged and pure
   primitives (`text.byte_length(t)`). Measure: `B - i`.
The measure is parsed from its text in the function's module and then checked, typed and
hashed like one written out, so the two spellings are one program, and it is run the same
way. Each shape proves its measure stays at 0 or more and goes down, so a measure check
works out can never fail a run. A list measure in a module without `use list` names the
length primitive itself, which hashes as `list.length` does. A group of functions that call
each other still writes its measures, and so does anything else; the message says when
`check` finds one by itself. This answers the reason inference was first rejected: what is
accepted depends on these three written shapes, the same in every build, not on how clever
a checker is. In the grammar experiments 7 of the 15 model-written programs that S19 had
stopped now pass `check` unedited (every wc); the 8 servers still need a measure or
`forever` for their accept loop and their reads from the network, which wait on the world
and have no bound in the program. Of the 19 measures written into the real examples and the
library, 11 are now what `check` works out (the same hash with or without them), and 8 are
not plain to see: `sort` halves its list with `take` and `drop`, `isqrt` stops when `(k + 1) * (k + 1)`
passes `n`, `scheduler` counts down with no lower bound, `repeat` and `digit_count` divide,
`skip_whitespace` steps either way, and the HTTP server's two reads grow a text toward a limit.
`check` runs 0.1% more instructions over the 68 programs.
*One written form (Nov 29).* A written measure that is the one `check` would work out (the
same hash) says nothing the function doesn't, and two copies of the function would differ
only by it. So `check`, and every command, warns about it, naming the measure, and
`intent-ref fmt` leaves it out, with any `use` line that only such measures needed; a
different measure, like `decreases n + 1` where `check` works out `n`, is kept, since it is a
different spec. `fmt` writes to stdout, or back to the file with `--write`, and changes
nothing else yet. It took the 11 out of the real examples and the library, and 3 rule tests
that had one, and every function hashes as before. The harness's part 7 puts every real
program, library module and rule test through `fmt` in every build: the output must be the
file itself, the same in every build, unless a rule test says how many lines it removes
(`-- expect fmt-removes: N`), and then it must be a fixed point with the same hashes. Making
the warning an error was rejected: a model that writes the obvious measure has written a
correct program with the same hash, and `fmt` puts it in its one form.
*The whole written form (Nov 29).* `fmt` now prints the rest of the form too: it parses the
file again before anything resolves it and prints it from the tree, in one layout (two
spaces per level, 100 columns, one line when it fits, one item per line when not, the rules
heading `grammar/ref/fmt.c`), with parentheses only where they are needed, record fields in
the order their type declares, `use` lines and effects sorted, numbers in decimal, one
spelling for each text escape, and every comment kept in order. For that to be safe, measure
inference and the law check no longer look at whether an expression was written in
parentheses, so dropping a pair can't change what `check` accepts. It put 21 files in that
form (6 real programs, 5 library modules, 10 rule tests), with every hash and every `check`
and `test` output unchanged. Part 7 now also prints each file 40 and 1000 columns wide, and
with its spacing scrambled (any indent, wider gaps, extra blank lines), and `fmt` must bring
every copy back to the file with the same hashes. Of the 40 model-written programs in the
grammar experiments, the 12 that pass `check` all format to a fixed point with their hashes
unchanged; `fmt` needs a program that passes `check`, since record order needs the types.
*Rejected:* a timeout, since where it fires depends on the machine; guessing a measure and
checking it only at run time, which would turn a program `check` used to stop into one that
can fail later.

**S20. A task takes at most a fixed number of steps between two effects (core).** A step is
a call (each turn of a chain of last-step calls too) or a turn of a `for`. A task may take
at most 1,000,000,000 steps since its last effect (a call of an effectful builtin, or of C
through `ffi`), and the step past that fails, naming the function or the `for` it was in
(`'count' took more than 1000 steps since the last effect`), at the same step in every
build. Each `test` case starts afresh. Each item of `list.map` and `list.par_map` starts
from the steps the map started with, and the items' steps are added up after them, in
order, so `par_map` can run its items apart and still fail where `map` does (S4).
`--steps=N`, from 1 to 10^15, sets the budget for `run`, `call` and `test`; a recording
keeps it on a `steps` line of its header, and a replay uses that one. Builtins written in C
take no steps: what they work on is a value, so S17's 2 GB bounds them, and a range they
read is made into a list first. The rule tests are the five `s20_*` files.
*Why:* S19 shows that every recursion outside `forever` code finishes, not when, and
`forever` code that stops touching the world would hang. Now both fail, at a step that is
the same everywhere, and the only way to run without end is to keep having effects, as a
server does when it waits on the network.
*Not covered:* two spellings with the same logic hash can take different numbers of steps
(a hand-written map against `list.map`), as they can take different levels (S6), so past
the budget they can fail at different places. A budget of 10^9 steps is about 70 seconds
of calls in the evaluator and 9 in the native build.
*Cost:* one add and one compare per call and per turn. Best of three against the tool
before: the gcc `-O2` evaluator is within its noise (sort +2%, `parallel.intent` -3%,
`fib(30)` -7%, 20,000,000 calls 0%, a 20,000,000-turn `for` -15%), and the native build
pays up to 15% where a loop does nothing else (sort +13%, 20,000,000 calls +9%, the `for`
+15%, `fib(30)` +4%, `parallel.intent` -18%). The harness's hash check now calls with
`--steps=10000000`, so an input too big to finish fails soon and is compared, where it was
dropped after 20 s.
*Rejected:* a timeout, which depends on the machine; one budget for the whole run, which
would end a server; and counting the work inside builtins, which S17 already bounds.

## 4. Still open, ranked

Ranked by how likely an ordinary program is to meet it.

1. **The native build still leans on the evaluator's runtime.** Rule S18 compiles each body
   and calls compiled bodies directly, but a call that checks a contract, a closure call, and
   a builtin that calls back into Intent (`list.map`, `list.all`) still go through `call_fn`;
   values other than Int and Bool stay boxed in frame slots; and records, lists and text are
   made by the evaluator's helpers. Sorting and `parallel.intent` gain little for that reason.
   Next, if speed matters: compiled contract checks, and closures called directly. Each has to
   keep S6's count of levels (`s18_depth_in_a_block_666665` and `_666666`) and S12's checks
   (`s18_last_step_checks_contracts`).
2. **The program's memory is counted at the tasks' turns.** S17 caps the whole program at
   2 GB, but the others' part is what they held at their last events, so between turns the
   machine can hold more: each task that grows before its next event can take up to 2 GB less
   what the others held at its own last one. And a value handed between tasks (a spawned
   function and what it holds, a task's result) counts for no task. Fix, if it matters:
   reserve memory at turns, at the cost that a growing task waits for the others' next events,
   and count a task's result for the task that joins it.
3. **Where a waiting input lands.** In an ordinary run, when a line of standard input or
   bytes from a socket arrive decides where that task's next event falls among the others'.
   That is the world's timing, so it can't be fixed, but it is recorded, and a replay puts
   each one back where it was.
4. **A replay doesn't redo what C does.** A C function called through `ffi` gives its
   recorded result in a replay and isn't called, so whatever it did outside the program (a file
   it wrote, memory it kept) doesn't happen. That is the point of a replay, but it means a
   program that reads back through Intent what C wrote outside works only from its recording.
5. **Floats.** Not in the language. If added, they need one rounding mode, no fused
   multiply-add unless written, and a fixed result for every library function.

Settled before the freeze (Nov 29): hash collisions, item 3 of the last list (logic, spec
and contract hashes are 128 bits now, so two different functions share one by chance about
once in 2^64 pairs; `hash` prints 32 hex digits, and a recording made before is refused,
since it can't be compared), and finishing soon, item 7 (rule S20).

Settled in this round: hanging against failing, item 4 of the last list. Pure code can't use
`forever` (S19), so every pure part finishes or fails, and S1 runs the pure parts of an
expression before its one effectful part, so a hang can only come after them.

## 5. Cost in speed

Measured on the round's real examples with the gcc `-O2` build, before and after all of the
above (best of three):

| Program | Before | After |
|---|---|---|
| `run examples/real/sorting.intent` (100,000 ints) | 1.23 s | 1.13 s |
| `run examples/real/parallel.intent` (map, par_map, two tasks) | 1.68 s | 1.87 s |
| `test examples/real/sorting.intent` | 0.01 s | 0.02 s |
| `test lib/list.intent` | 0.03 s | 0.03 s |

Rules S10 and S11, measured the same way (best of three; the sort is best of ten, since it
varied most):

| Program | Before | After |
|---|---|---|
| `run examples/real/sorting.intent` | 0.99 s | 1.00 s |
| `run examples/real/parallel.intent` | 1.67 s | 1.68 s |
| one task printing 200,000 lines | 0.08 s | 0.09 s |
| two tasks printing 100,000 lines each, 4 cores | 0.31 s | 0.25 s |
| the same on one core | 0.08 s | 0.40 s |

Before S10, on one core each task printed its lines in a burst while the system let it run;
now the turn changes hands at every line.

Rule S12, measured the same way (the sort is the fastest of eight runs of each tool, taken in
turn, since this machine was noisier):

| Program | Before | After |
|---|---|---|
| `run examples/real/sorting.intent` | 1.53 s | 1.42 s |
| `run examples/real/parallel.intent` | 2.00 s | 2.00 s |
| `test` on every real example and library module | 0.46 s | 0.47 s |
| `test examples/real/sorting.intent` | 0.018 s | 0.011 s |
| a 3,000,000-step loop with an `ensures` | 0.20 s | 0.19 s |
| `even` and `odd`, 3,000,000 steps, with an `ensures` | ran out of depth | 0.13 s |

Rule S13, measured the same way (best of eight, each tool in turn):

| Program | Before | After |
|---|---|---|
| `check` on every real example and library module | 0.038 s | 0.043 s |
| `check examples/real/http_server.intent` | 0.003 s | 0.003 s |
| `test` on every real example and library module | 0.36 s | 0.36 s |
| `run examples/real/sorting.intent` | 1.51 s | 1.51 s |

Rule S17, measured the same way (best of three; memory is the most the process held):

| Program | Before | After |
|---|---|---|
| counting 20,000 words (`dict.put` in a fold) | 0.51 s, 1,161 MB | 0.016 s, 4 MB |
| counting 1,500,000 words | stopped past 2.5 GB | 0.56 s, 109 MB |
| joining 10,000 lines with `++` in a fold | 0.52 s, 1,086 MB | 0.011 s, 3 MB |
| joining 200,000 lines | stopped past 2.5 GB | 0.083 s, 29 MB |
| `run examples/real/parallel.intent` | 1.61 s, 1,252 MB | 1.53 s, 3 MB |
| `run examples/real/sorting.intent` (100,000 ints) | 1.51 s, 660 MB | 1.65 s, 279 MB |
| `run examples/real/wc.intent` on 10.8 MB | 0.068 s, 43 MB | 0.088 s, 51 MB |
| `fib(30)` | 0.144 s | 0.154 s |
| a Collatz loop over 300,000 numbers | 3.00 s | 3.31 s |

Python, from the developer-experience review: 20,000 words in 16 ms and 9 MB, 1,500,000 in
286 ms and 95 MB, 200,000 lines in 78 ms and 34 MB. Of the sort's 279 MB, 13 MB are values;
the rest is the C stack of its merge, which recurses 100,000 deep, not as a last step.

The type pass adds about 0.3 ms a file and nothing once the program runs. A copy of the new tool
with the pass removed ran the sort in 1.45 s and the clang build took 1.54 s before and 1.66 s
after, so differences under 10% here are noise.

Rule S18, the native build against the gcc `-O2` evaluator: the first native build, whose
calls all went through `call_fn`, and the current one, with direct calls and Ints in
registers (best of three, twice, compiled code already cached; this machine was slower than
for the earlier tables, so compare across a row, not with them):

| Program | Evaluator | Native, first | Native, direct calls |
|---|---|---|---|
| `fib(30)` | 0.272 s | 0.123 s | 0.043 s |
| a Collatz loop over 300,000 numbers | 5.37 s | 2.38 s | 0.37 s |
| `run examples/real/sorting.intent` (100,000 ints) | 2.52 s | 1.53 s | 0.83 s |
| `run examples/real/parallel.intent` | 2.65 s | 1.21 s | 1.06 s |
| `run examples/real/wc.intent` on 10.8 MB | 0.111 s | 0.116 s | 0.116 s |
| counting 1,500,000 words | 0.79 s | 0.71 s | 0.72 s |
| `test lib/list.intent` | 0.032 s | 0.034 s | 0.034 s |

Most of what is left in sorting is making lists and matching them, done by the evaluator's
helpers; in `parallel.intent` it is `list.all` calling a closure through `call_fn` for each
divisor, and `isqrt`, whose `ensures` sends each of its last steps through `call_fn`'s
trampoline.

Names and number literals are read without counting a level, which kept the count cheap; a
first version that counted every node made `parallel.intent` 30% slower. Timings vary by about
10% from run to run on this machine.

Rule S19, counted in instructions (callgrind), since this machine's timings now vary by 20% or
more from run to run; before is the tool and library without S19, after is the current one with
the annotated programs:

| Program | Evaluator | Native |
|---|---|---|
| `fib(25)`, one measured call per step (`decreases n`) | +6% | +21% |
| `run examples/real/sorting.intent` (100,000 ints) | +4% | +3% |
| counting primes below 20,000 (`isqrt` with `n - k`, `list.all` with a length) | +4% | +9% |

A first version that worked out every measure as a clause cost the prime count 13% in the
evaluator and 29% natively; running the common measures as a few steps, and compiling them
inline in the native build, brought it to the figures above. The calls made are the same
before and after. One timing doesn't follow the instruction count: the serial half of
`parallel.intent` takes about 850 ms natively against 540 ms before, on one core too, while it
runs 9% more instructions, makes the same calls, and a build with the measure step taken out is
just as slow. The same count with no tasks in the program takes 560 ms against 510 ms. Its
cause isn't found yet. `check` takes the same time (3 to 5 ms for the HTTP server).

## 6. Files

- `rules/`: one program per rule or bug, each stating what it must do (`-- expect stdout:`,
  `-- expect exit:`, `-- expect check-error:`, `-- expect same-hash:` and so on). Add one
  for every new rule.
- `harness/build.sh`: builds the tool five ways (gcc `-O0`, gcc `-O2`, clang `-O2`, gcc with
  AddressSanitizer and UndefinedBehaviorSanitizer, and native, rule S18), and one more with every contract skipped
  (`-DINTENT_UNCHECKED`), which only the contract check uses.
- `harness/determinism.py`: the rule tests, the differential run, the hash-soundness check (it
  drops an input on which a call runs over 20 s, and allows a stop at a broken contract of a
  function the member calls, which its own spec hash doesn't cover) and
  the replay check (every program that runs, and the HTTP server serving three requests, is
  recorded once and replayed in every build and environment in an empty folder; the replay
  must match byte for byte and leave the folder empty). A rule test can also say
  `-- expect replay-edit: OLD => NEW` with `replay-stdout` and `replay-stderr-has`, for a
  replay of the program edited, and `-- expect test-exit:` and `test-output-has` for what
  `intent-ref test` must do with it. Part 5 runs and tests every program again with the
  build that skips contracts. Part 6 looks through every run and test of a program that
  passes `check`, in parts 2 and 5, for one of the evaluator's own type errors, and runs each
  rule test that expects a check error too, so a checker that misses one is caught twice.
  It looks for "no case matches" as well (rule S14). Part 7 puts every real program, library
  module and rule test through `fmt` in every build, and copies of each at other widths and
  spacings (one written form).
- `grammar/ref/fx.c`: where S10 and S11 live. Every effect the tool has passes through it.
- `grammar/ref/eval.c`, `call_fn`: where S12 lives, with the recursion groups beside it.
- `grammar/ref/types.c`: S13, run at the end of `check_program` once names are resolved.
- `grammar/ref/check.c`, `match_gap` and `ctor_gap`: S14, used by `check_match`.
- `grammar/ref/hash.c`, `fn_contract_hash`, and `grammar/ref/fx.c`, `fx_header`: S15.
- `grammar/ref/eval.c`, `call_fn`, the `entered` list: S16.
- `grammar/ref/mem.c` (counting, freeing, the cap) and `grammar/ref/own.c` (last uses): S17,
  with `list_par_map` in `grammar/ref/builtins.c` for the count in list order and `mem_gate`
  in `grammar/ref/fx.c` for the program's total at each turn.
- `grammar/ref/native.c` (the IR it writes, the cache, loading) and the `irt_` helpers at the
  end of `grammar/ref/eval.c`: S18.
- `grammar/ref/eval.c`, `termination_check` (the static part, run by `load` after the
  checker) and `measure_step` (the run-time part, called by `call_fn` and the native build's
  `irt_measure`), with `measure_inline` in `grammar/ref/native.c`, and
  `grammar/ref/lib/forever.intent`: S19. The measures `check` works out are `infer_measure`
  in `grammar/ref/eval.c`, parsed by `parse_expr_text` and checked by `check_measure` and
  `type_measure`.
- `grammar/ref/fmt.c`: the one written form `intent-ref fmt` prints, its rules in the header.
- `models/round12/`: four fresh model sessions on the grammar before the freeze, with their
  files, logs and results.
- `probes/`: the programs the audit used, as first written.
- `results/latest.md`: the last full run.
