# Design decisions

Each entry says what was decided and why. Round 1 is the grammar written before any real programs; round 2 is what changed after writing eight real-world programs and running an experiment in which four independent model attempts wrote the same functions (see `FINDINGS.md`).

## Round 1

- **One reading per form.** Anything that two careful readers could parse differently is rejected with a fix: mixed `and`/`or`, chained comparisons, `not a == b`, `++` next to arithmetic, dangling `else`. The error names the form to write instead, so a model that guesses wrong is corrected in one step.
- **No `/` or `%`.** Languages disagree on negative operands (C truncates, Python floors). The four named functions make the choice visible.
- **No indexing, no nulls, no exceptions.** `list.get` returns `Option`; failures are `Option` or `Result`; `try` only in `let x = try f(...)`, so every early exit starts a line.
- **No shadowing, no method calls, no pipes, no overloading, no default or named arguments.** Each removes a second way to write the same call.
- **Effects are module names** (`uses console`, `uses net`). A reader can tell what a function touches from its signature, and the runtime may cache or parallelize anything pure.
- **Exhaustive matches without `_` on variants**, so adding a constructor breaks every match that forgot it.
- **Library calls instead of hand-written folds.** A fold that rebuilds `map`, `filter`, `sum` or `count` is rejected with the library call as the fix. This is where models drift most in other languages.
- **Case conventions are grammar.** `userName` is an error with the fix `user_name`.
- **A logic hash per function**, computed after canonical rewrites (names erased, commutative operands sorted, `>` mirrored to `<`, `not` pushed inward, pure `let` inlined, interpolation flattened, `unwrap_or` expanded). Two programs that differ only in spelling get the same hash. Contracts and examples have a separate spec hash.
- **Contracts in the signature** (`requires`, `ensures`, `example`), checked at run time and by `intent test`; properties with `forall` generate and shrink inputs.

## Round 2

1. **Signatures for the whole standard library.** All four independent attempts reported guessing library types and behaviour (what `text.trim` removes, whether `text.chars` returns `Text` or `Int`, argument order of `list.contains`). Section 9 now gives every member's type and meaning. This was the largest source of uncertainty, and the guesses were where results could silently differ from the spec: every Intent attempt used `text.trim`, which removes tabs as well as spaces, while every Python attempt used `strip(" ")`.
2. **Text literals are allowed inside interpolation holes.** Round 1 banned `"{text.join(xs, ", ")}"`. Writing the examples, the author hit that ban five times, because every mainstream language allows it. The ban bought nothing: the hash already treats the literal inline and the literal bound with `let` as the same program (checked: both spellings give logic hash `43f691371d74197c`). Holes inside those inner literals are still rejected.
3. **`e is Ctor`.** A test for one constructor needed a full `match` listing every constructor (seven lines for `is_running` in the xv6 scheduler). `p.state is Running` is now the one way to write it, and a `match` that only answers true for one constructor is rejected with `is` as the fix, so the old form can't come back as a second spelling.
4. **Parentheses around effectful function types in lists.** `fn(Int) -> Int uses console, x: Int` could read `x` as a second effect, and `fn() -> fn() -> T uses net` could give `net` to either function. Both now require `(fn(...) -> ... uses ...)`.
5. **Contracts are checked at function boundaries during `run`.** Checking `ensures is_sorted(result)` on every recursive call of `merge` made merge sort quadratic; with every call checked, sorting 100,000 numbers ran out of memory. `intent test` still checks every call; `run` and `call` skip a function's own contracts when it calls itself (Eiffel draws a similar line between qualified and unqualified calls). `--contracts=all|boundary|off` overrides it.
6. **Property inputs come from the `requires` bounds.** The scheduler's property `requires a >= 1 and a <= 20` used only 6 of 200 generated inputs. Bounds stated directly on an `Int` parameter now steer the generator; the same property now runs 200 inputs.
7. **Clearer lexer errors.** One error per line instead of a cascade, and a message that says what to do; a non-ASCII character outside text says that names and symbols are ASCII.

Considered and left for later:

- **Whether `text.chars(text.ascii_lower(t))` and lowering each character should hash the same.** One of four attempts lowered per character; it is the only hash that differed. It is a true law for ASCII lowering, but adding laws one at a time risks a hash that is hard to predict. Recorded as the first candidate for a small, documented set of library laws.
- **Memory reclamation.** The reference interpreter allocates from an arena and never frees, so a 200,000-element merge sort used 1.6 GB. The native backend needs reference counting or regions; values are immutable, so either is straightforward.

## Round 3 (after the whole-program test)

Eight independent sessions wrote a wc clone and an HTTP server from one fixed spec, four in Intent and four in Python. All eight passed every behaviour check. The Intent attempts split both programs into nearly the same functions with the same names, but the function hashes still mostly differed. The changes below remove the causes that came from the language; the rest are listed after them.

1. **Whitespace is defined, once.** All four Intent attempts wrote their own byte scanner for words, in two different spellings, because `text.words` didn't say what whitespace was and there was no `\v` or `\f` escape to write an example with. The runtime already split on the spec's six bytes. The grammar now says so for `text.words` and `text.trim`, and adds `\v` and `\f`. Checked: with `list.length(text.words(t))` in place of each hand-written scanner, the four `count` functions give one hash, `a29b3a20fb7526db`, the same as the `count` in `examples/real/wc.intent`. Before, they gave four.
2. **`int.parse_natural`.** For a Content-Length, three attempts wrote three different checks around `int.parse` (`-0`, `+5`, a separate digit test). There is now one function for "digits only, never negative", and `int.parse` says exactly what it accepts.
3. **Standard error.** `console.error` and `console.error_line`. The library had only standard output, so error messages had nowhere else to go.
4. **Output is written at every line end.** A server killed without N lost its log lines, because output was buffered and there is no flush. The tool now line-buffers standard output.
5. **Loops that run until something happens are written down.** The grammar now says that a call in last position doesn't grow the stack (checked at 5 million calls) and that `for ... fold` with an effectful body is allowed, and that `==` compares records, variants, lists, `Option` and `Result` by structure. Attempts had found each of these out by trying.
6. **Tool options anywhere.** `check --strict FILE` used to fail with "can't open --strict". Options may now come anywhere after the command, and the tool has its own short section.

Considered and left for later:

- **Error text that nobody reads.** `Err("bad request line")` and `Err("bad request line: {line}")` hash differently, though every caller matched `Err(_)`. Candidates: hash an `Err` payload as nothing when no caller binds it, or a checker rule that a `Result` whose errors are always ignored should be an `Option`. The second keeps the hash simple; it needs a whole-module pass.
- **Type and field names are part of the hash.** `RequestLine { method, target }` and `Head { method, target, length }` are different programs to the hash. That is deliberate (names are meaning, and a shown record prints them), but it is now the largest remaining source of difference between attempts.
- **Half-closing a connection.** Three attempts saw a reset when a client sent bytes past Content-Length. A `net.close` that drains briefly, or a `net.shutdown`, would fix it.
- **The spec's own gaps.** Where error lines go, wc with no files, `-lw`, repeated Content-Length, and a client that closes early were all unspecified; the attempts split on each. Those are spec fixes, not language fixes.

### Round 3, measured

Four new sessions wrote both programs again with the round 3 grammar (same spec, same six examples). All four passed all 40 behaviour checks, and every one passed `check` on its first run; one `test` failed first on a miscounted example of the author's own.

- Functions with the same hash in all four attempts went from 1 to 5 (wc: `count`, `add`, `digits`; server: `parse_args`, `content_length`). Distinct hashes across both programs fell from 124 to 108, over 140 functions instead of 148.
- `count` hashed the same in all four, as the simulation predicted, and the same as the reference wc's `count`.
- `content_length` hashed the same in all four once `int.parse_natural` existed; in round 2 it had four versions.
- All four sent error lines to standard error with `console.error_line`. In round 2 the four Intent attempts had nowhere else to send them, and the Python attempts split two and two.

What still differs, from reading the pairs that almost match: free-text `Err` messages (the two `parse_request_line` pairs are identical except for the message), the order of parameters (`format_line(show, c, ...)` against `format_line(c, show, ...)`), record type names (`Show`, `Shown`, `Selection`), and whether a small helper is pulled out or written inline. These are the next candidates, in that order; the first two can be fixed in the hash or the checker without asking writers to agree on names.

## Round 4 (error text and parameter order)

1. **A `Result` whose error nothing reads must be an `Option` (rule 17).** In round 3 the four server attempts wrote the same parsers with different `Err` text, while every caller matched `Err(_)`. The text was dead data that split the hash. The checker now follows each `Result` through function results, parameters and `let` bindings, and reports a function whose error is never read: every use matches `Err(_)`, tests it with `is`, compares it with `Ok(...)`, or passes it on to a place where it isn't read. The fix it gives is to return `Option` and use `None`. It only runs in a module with `main`, because a library's callers live elsewhere. Checked on the round 3 attempts: it flags the same 8 server parsers in all four and nothing in wc.
2. **`try` works on `Option`.** Without it, rule 17 would push writers from `let x = try f(...)` to nested matches. A `try` on an `Option` must be inside a function that returns `Option`, and a `try` on a `Result` inside one that returns `Result`, so there is still one reading.
3. **The hash ignores the order of parameters of different types.** `format_line(show, c, ...)` and `format_line(c, show, ...)` are the same function. Parameters are put in a canonical order by a stable sort on their type, and every call's arguments are moved to match. Parameters of the same type keep their written order, because swapping them changes the meaning. Externs and lambdas keep the written order.

### Round 4, measured

Four new sessions wrote both programs with the round 4 grammar (same spec, same six examples).

- All four pass all 40 behaviour checks. Seven of the eight files passed `check` and `test` on the first run; one wc hit the shadowing rule (a parameter named like a top-level function).
- No server attempt uses `Result` at all now: every parser returns `Option`, and the free-text errors are gone. In round 3 all four used `Result` with different messages.
- Functions shared by at least two attempts rose from 17 to 21, and distinct hashes fell from 108 of 140 functions to 101 of 139. Functions with the same hash in all four went from 5 to 4: `add` fell to three of four only because one attempt wrote it inline.
- Parsers that now match where they didn't: `parse_header` and `parse_headers` hash the same in three attempts.

What still splits them is mostly names. `parse_request_line` is the same logic in all four, but builds a record called `Head`, `RequestLine` or `Request`. One attempt called the 200 status `Okay` because `Ok` is taken by `Result`. A simulation that hashes user constructors by position and fields by index (types still checked by name) gives 7 functions the same in all four instead of 4, and 95 distinct hashes instead of 101; `code`, `reason`, `render` and `parse_args` join the four-way matches.

Considered and left for later:

- **Hashing records and variants by shape, not name.** That is the simulation above. It is the largest remaining gain, but it makes `Point { x, y }` and `Size { w, h }` the same to the hash. Unison takes a similar line (names are metadata). It changes what the hash means, so it's a decision, not a fix.
- **An effectful map.** Every attempt maps file names to results with `for ... fold acc = [] do acc ++ [f(x)] end`, because `list.map` takes only pure functions. They all wrote it the same way, so it doesn't split the hash, but it is the most common workaround.
- **`option.map`**, and whether a pattern like `Some(0)` beside `Some(n)` counts as covering `Some` (it does; the grammar doesn't say so).

## Round 5 (names out of the hash)

1. **Records and variants are hashed by shape.** A constructor is hashed by its position in its type, with the type's number of constructors and its own number of fields; a field by its position in its record; a `with` update by the positions it sets; a const by its value. Prelude types (`Option`, `Result`, `Order`, `Split`) keep their names. Parameter order uses the same shapes, so it doesn't depend on type names either. Type names are still checked, and names never reach a program's output (only failure reports print them), so one hash still means one behaviour. Checked: `Point { x, y }` and `Size { w, h }` with the same functions give the same hashes, while `p.x` against `s.h` (different positions) differs. A field name that two records share falls back to its name, because the checker doesn't yet know the record's type at every field access.

### Round 5, measured

The fairest single number is the share of functions whose hash matches a function in at least one other attempt:

| | share of functions matching another attempt |
|---|---|
| Round 3 attempts, round 3 hash | 49 of 140 (35%) |
| Round 4 attempts, round 4 hash | 59 of 139 (42%) |
| Round 4 attempts, round 5 hash | 68 of 139 (49%) |
| Round 5 attempts (new), round 5 hash | 55 of 127 (43%) |

On the same code, leaving names out raised the share from 42% to 49%. The four new sessions landed at 43%: all four pass all 40 behaviour checks again, but they made different design choices, which the hash rightly counts as different programs. The server attempts split two and two on whether an HTTP status is a number or a variant (`Reply { code: Int }` against `Status = Success | BadRequest | ...`), and on how far to split helpers out. Four attempts per round is a small sample: the run-to-run spread is about as large as the gain from this change.

Three of four sessions hit the same checker error: a parameter named `width` clashing with a function named `width`. The grammar's no-shadowing rule implies it, but doesn't say it, and the error points at the parameter.

Conclusion: the hash now leaves out what it can safely leave out. What's left is design (number or variant, helper or inline) and the spec's own gaps, which a hash should not hide. The next gains are in the library and the spec, which is where the core/library split goes next.

## Round 6 (core and library)

Gabriel's direction: the grammar should hold only principles that every program uses, and the rest should be libraries that are imported and exported like user code.

1. **Modules are real.** `use` lines load other files: `net.http` is `net/http.intent`, found next to the program and then in the library directory. Names from another module are always qualified, and every top-level item is exported (no private marker, so nobody has to decide or guess what is reachable). `use` lines are sorted, listed once and all used; `as` exists only for two modules whose last names clash. These rules are the same for the standard modules and for a program's own.
2. **Effects are declared by modules.** A module that performs an effect says `effect` under its module line, and the effect is named after it. `console`, `fs`, `env`, `clock`, `net`, `task` and `ffi` are now declared by their modules in `ref/lib/`, and a program can declare its own (`module db` with `effect`). Before, the seven names were fixed in the checker.
3. **The standard library is a set of Intent modules.** Each member is either written in Intent or an `extern` bound to one of the runtime's primitives (`"intent_text_words"`), with its type, its meaning as a comment, and examples that `intent-ref test lib/text.intent` checks. Section 9 of the grammar, which listed all 77 members, is now a pointer to `ref/lib/` plus what is still built in. 23 members are written in Intent, including whitespace (`text.is_whitespace`, used by `text.trim`), `list.filter`, `list.any` and `option.unwrap_or`. One primitive was added for this: `text.byte_at`.
4. **Functions passed to functions declare their effects in the parameter's type, and the checker holds them to it.** `list.filter` takes `keep: fn(T) -> Bool`, so an effectful `keep` is rejected. Before, only the built-in table could say "takes a pure function"; a program's own higher-order function accepted any effects, which was a hole in the core. That rule now comes from types, so it works the same for the library and for user code.
5. **Rule 11 now says what three of four round-5 sessions tripped over:** a parameter or local can't take the name of a top-level function in the same module. Section 5 now says which positions are last steps (for loops written as recursion) and how to write an effect that happens only sometimes (`if c then effect else ()`). Section 10 says tool options come before the file.

Still built in, on purpose for now: the types `Dict`, `Order`, `Split`, `Listener`, `Conn` and `Task` (the core can't declare an opaque type yet, and types aren't qualified by module), rule 14 (loops that rebuild `list.map` and friends), and three hash laws (`option.unwrap_or` is a `match`, `par_map` is `map`, `to_text` in a hole is the value). Those are laws of the standard modules that the checker and hash hard-code. The next step is a way for a module to state its own laws, checked by its tests.

Found and fixed along the way in the reference implementation: a lambda inside an `example` overwrote the function's parameters in the checker, and `for _ in` wrote outside the frame.

### Round 6, checked before the new sessions

- All 42 programs that passed under round 5 (the 8 real examples, 6 kit examples, and every attempt from rounds 1 to 5, with `use` lines added) give the same `check` and `test` output as before. The 8 round-2 and round-3 servers that rule 17 rejects are rejected the same way.
- The attempts in `experiment` to `experiment5` are kept as the sessions wrote them, without `use` lines, so under round 6 each needs one `use` line per module it calls before it checks.
- The round-5 attempts still pass all 40 behaviour checks, and the share of functions matching another attempt is unchanged: 49% for round-4 code, 43% for round-5 code. Moving functions into Intent didn't change what matches, because a call into a library function is hashed by that function's body and every attempt calls the same body.
- Speed of the reference interpreter, best of three runs. `wc` on a 16 MB file: 0.21 s before and after. `sorting`: 1.9 s to 1.5 s. `parallel`: 1.3 s to 1.8 s, because its prime test loops through `list.all`, which is now Intent. All 8 example test suites: 0.28 s to 0.36 s. Microbenchmarks over 200,000 items: `list.filter`, `list.count` and `int.max` cost the same; `text.starts_with` 0.08 s to 0.12 s; `text.trim` 0.08 s to 0.36 s. A compiler to LLVM would remove most of this gap, since these are plain loops; in the interpreter, the hot text and list loops stay primitives.

### Round 6, measured

Four new sessions wrote wc and the HTTP server from the core grammar plus the module files in `lib/` (`experiment6/`, same spec as round 5).

- All four pass all 40 behaviour checks. All eight files passed `check` on their first run, and no session hit a checker or parse error; the only failures were two sessions' own miscounted bytes in their examples. In round 5, three of four hit the same parameter-name clash, which rule 11 now states.
- The share of functions matching another attempt rose from 43% to 48% (wc 36% to 47%, server 49% to 49%). Six server functions are now the same in all four attempts, against one. All four servers chose a `Status` variant this time where round 5 split two and two, and that accounts for much of the server gain. Four sessions are a small sample and that choice may be chance; nothing in the grammar changed about it.

What the sessions said was unclear, in order of how many said it:

- Where error messages go (all four, every round): the spec says "print". All four chose standard error. This is the spec's gap, not the grammar's.
- Whether rule 14 forbids a pure fold that adds up records (three of four). It doesn't; the rule only matches the four list shapes it names. Rule 14 should say so, or better, become a law the `list` module declares.
- There is no `list.filter_map` (two of four built it from `list.concat(list.map(...))`). With the library in Intent, adding it is a few lines in `lib/list.intent` and no change to the grammar.
- When a field name shared by two records falls back to its name in the hash (two of four).
- Smaller: whether `case Some(0)` before `case Some(n)` repeats a case; why a `match` on `text.split` needs a `[]` case when the result is never empty; `--strict` warned about the library's own functions (fixed: it now warns only about the file being checked).

Conclusion: moving the library out of the grammar cost nothing in consistency and made the grammar shorter and the library checkable on its own. The gaps the sessions found are now mostly library and spec questions, and library questions can be answered in Intent without touching the core.

## Round 7 (laws stated by modules)

Gabriel's answer to round 6's open item: a module should state its own laws, checked by its own tests, so the last library rules leave the checker and the hash.

1. **A module states its laws.** `law name[T](params) = A == B` says that B means A for every value of the parameters. One equation has three readers: `intent test` on the module checks it on generated inputs, the hash reads code shaped like B as A, and when B is a `for` loop and A calls the module's own function, a loop shaped like B is an error whose fix is A (rule 14). A module of your own states laws the same way, and they apply to every program that uses it.
2. **The checker and the hash no longer know any library function by name.** Removed: the four hard-coded loop shapes of rule 14, the `option.unwrap_or` case in the hash, `par_map` in two places, and `to_text` inside text holes. The standard modules now state nine laws: six in `list` (map, filter, count, sum and sum of map as folds, and `par_map` is `map`), one in `option` (`unwrap_or` is its `match`), and one each in `int` and `bool` (`to_text(n)` is `"{n}"`). All nine pass their tests.
3. **How a law matches.** Each parameter matches any expression, the same one each time; names the law binds match any names bound in the same place; `+`, `*`, `==` and `!=` match in either order and cases in any order. One higher-order case: a function parameter applied to names the law binds (`keep(x)` inside `for x in xs`) matches any pure expression that uses no other bound name, and stands for the lambda over it. That is the decidable fragment of higher-order matching (Miller's patterns), which is enough for every loop rule 14 named. A law may not contain `fn`, and every parameter on its left must appear on its right, so a match always says what the left side is.
4. **Which laws reject code.** Only a law whose right side is a loop and whose left side is a call to its module's function. The `match` that `option.unwrap_or` stands for stays legal, as it was in round 6: a two-case `match` is ordinary code, and rejecting it would break programs that never use `option`. It is still hashed as the call. Making every law reject its right side would leave one spelling per law; that is a choice for later, with data from new sessions.
5. **A law needs its module loaded.** Laws are part of their module, so a program that never uses `option` and writes the `match` gets it hashed as a `match`. Round 6 hashed the other way (the call as the `match`) and caught that case. On the twelve attempts from rounds 4 to 6 it made no difference. The alternative is to load every standard module for every program, with `use` deciding only which names are visible.
6. **Smaller.** A call to a primitive is hashed by the primitive's qualified name, the same whether it is reached through a `use` line or from inside its own module. A law's test evaluates both sides and compares them; an input on which both sides fail (an overflow, say) is skipped, and a failure names what each side gave, with generated functions shown as what they do (`fn (x) = x > 0`).

### Round 7, checked

- `check` and `test` output is identical to round 6 on all 50 files (the 8 real programs, the kit examples, and every attempt from rounds 1 to 6), so rule 14's errors are the same word for word, now built from the laws' left sides.
- Round 5 and round 6 attempts still pass all 40 behaviour checks.
- The share of functions matching another attempt is unchanged: 49% for round-4 code, 43% for round 5, 48% for round 6. Hash values changed, since `unwrap_or` now reads the other way, but which functions match did not.
- Speed: `check`, `test` and `hash` over the 50 files take 1.30 to 1.33 s, against 1.17 to 1.34 s in round 6.
- A law in a program's own module works like the library's: a module `nums` with `total_double` and a law for its loop turns that loop, written in another file, into an error with the fix `nums.total_double(items)`.
- No new sessions this round. What a session writes doesn't change: the one new keyword is `law`, and rule 14 rejects the same loops with the same messages. Three of four round-6 sessions asked whether rule 14 forbids their folds over records. Rule 14 now points to the five laws in `lib/list.intent`, which show exactly which loop shapes are rejected.

## Round 8 (types declared by modules)

Gabriel's answer to round 7's open item: let modules declare opaque and qualified types, so the last types the core knew by name move into their modules.

1. **A module's types are named like its functions.** A type or constructor that a module declares is bare inside that module and `module.Name` everywhere else, through a `use` line: `net.Conn`, `dict.Dict[Text, Int]`, `case text.Less`, `text.Split { before: a, after: b }`, `x is text.Less`. A bare name means the current module's own, or else the prelude's. The same rule now holds for a program's own modules: a module `shapes` that declares `Box` is used as `shapes.Box`, which wasn't possible before (types were global by bare name, so two modules couldn't both have a `Box`, and a root file couldn't have its own `Split`).
2. **Opaque types.** `type Conn` with no `=` declares a type with no constructors. Nothing can build, match or read one except its module's primitive externs, and the checker requires at least one of them to return it. `lib/dict` declares `Dict[K, V]`, `lib/net` declares `Listener` and `Conn`, `lib/task` declares `Task[T]`. The runtime still needs to know which C value each one is, for contracts and tests; that is a four-line table beside the primitives, keyed by module and type name, not a rule of the core.
3. **`Order` and `Split` move to `lib/text`**, next to `compare` and `split_once`. The C primitives look their constructors up in `text` when they first run.
4. **The prelude is only `Option` and `Result`.** No module may declare a type named like either, and no module may declare `Some`, `None`, `Ok` or `Err`. Every other name belongs to the module that declares it, so a program may now have its own `Less` beside `text.Less`.
5. **The hash.** Types of the prelude and the standard modules keep their names in the hash, now as full names (`net.Conn`); a program's own types and its own modules' types are hashed by shape as in round 5. Because of the full names, functions that take a `net.Conn` or a `text.Split` got new hash values, but which functions match did not change.
6. **What old code needs.** Code that wrote a bare `Conn`, `Listener`, `Split`, `Order`, `Less`, `Dict` or `Task` is now an error with the fix in the message: "'Conn' is declared in module 'net'; write net.Conn". Every server attempt from rounds 2 to 6 wrote `Conn` and `Listener`. For measuring, the work copies of those attempts were rewritten by a script (qualify the names, add a `use` line if one was missing); the attempts in `experiment*/` are kept as written.

### Round 8, checked

- With the names qualified, `check` and `test` output is identical to round 7 on all 50 files.
- Round 5 and round 6 attempts still pass all 40 behaviour checks.
- The share of functions matching another attempt is unchanged: 49%, 43% and 48% for rounds 4, 5 and 6.
- All library examples and laws pass, and `check`, `test` and `hash` over the 50 files are no slower (under 1.0 s on this machine today, against 1.30 s for round 7 earlier).
- New error cases each give one message with the fix: a bare `Conn`, `net.Conn` without `use net`, `text.Nope`, `dict.Dict(...)` (no constructors), matching `net.Conn`, a `dict.Dict` with one type argument, an opaque type that nothing returns, and a module declaring `Option`. A user module's `shapes.Box`, `shapes.Rect(b)` and a root file with its own `Split` and `Order` beside `text`'s all work.
- No new sessions this round: a session now has to write `net.Conn` where it wrote `Conn`, which the kit's grammar will say, and the checker's message names the fix. Whether sessions get it right first time is worth checking in the next round that runs sessions.

## Round 9 (four fresh sessions on the round 8 grammar)

Rounds 7 and 8 changed the grammar without new sessions, so round 9 reran the round 6 experiment unchanged except for the kit: the round 8 grammar, library and tool, the same spec, and the same six example programs (none of which names a moved type). Four sessions, `experiment9/`.

### Round 9, measured

| | round 6 | round 9 |
|---|---|---|
| Behaviour checks passed | 4 of 4, 40/40 | 4 of 4, 40/40 |
| Files that checked on the first run | 8 of 8 | 5 of 8 |
| Share of functions matching another attempt | 64 of 133 (48%) | 67 of 131 (51%) |
| wc | 47% | 48% |
| server | 49% | 53% |
| Server functions the same in all four | 6 | 2 |

- Qualified types caused no errors: all four sessions wrote `net.Conn`, `net.Listener` and `text.Split` correctly the first time (23 uses, none bare).
- The three files that failed their first check each hit a different old rule, none from rounds 7 or 8: an unused `use int`; `case Some(0)` followed by `case _` on an `Option` (the third round in which a session tripped on this); and a parameter named `start` like a top-level function (rule 11, the fourth time across rounds). All three messages named the fix, and each took one more run.
- Every test failure was a session miscounting bytes in its own example.
- The share rose from 48% to 51%, while server functions identical in all four fell from 6 to 2. With four attempts per round both moves are within what chance gives, so the honest reading is that rounds 7 and 8 left consistency where it was.
- What the sessions said was unclear: where error messages go (all four, again; all chose standard error); whether two records may share field names (three of four did it, and the grammar says only how the hash treats it); whether `to_text(n)` or `"{n}"` is preferred (one session read the law's direction as the answer); that `_` is not allowed after `Some(0)`; and two library gaps (a digit count, and a text search from a position, without which one server re-searches its whole buffer after each read). The kit's grammar also refers to `DECISIONS.md` and `ref/`, which are not in the kit.

## Round 10 (explaining the rules sessions trip on, and two library gaps)

Round 9's sessions met no new rule, but three of eight files hit an old one, and every session asked the same questions. Round 10 answers them in the grammar and the library. Nothing in the core changed: no rule was added, removed or loosened.

1. **A section of the rules people get wrong first.** `GRAMMAR.md` section 12 shows, with wrong and right code, the four rules sessions have tripped on more than once: a `match` over a variant has no `_` even after a narrower case like `Some(0)` (three rounds); a parameter can't take a top-level function's name (four times across rounds); every `use` line is used, and holes and effects need none; and another module's types carry its name. It also restates rule 10 (`let _ =`). The rules themselves were already in sections 2, 5 and 6; they were stated, but not shown.
2. **Conventions the sessions kept asking about**, in section 9: errors and usage go to standard error with `console.error_line` and a non-zero exit (all four sessions in rounds 6 and 9 asked, and all chose this); a law's left side is the spelling to write, so a number as text is `"{n}"` everywhere and `int.to_text` only as a function value (the hash already treats them alike; this settles what a reader sees); and two records may share a field name, which section 3 now says outright instead of only in the hash section.
3. **`int.digit_count(n)`**, written in Intent in `lib/int.intent`: the number of decimal digits, not counting a `-`. Every wc attempt in rounds 6 and 9 wrote its own (`text.byte_length("{n}")`, `text.byte_length(int.to_text(n))`, or a recursion), each under a different name, so this is the most repeated helper in the experiments. It is in `int`, not `text`, because it is a fact about a number; the round 9 report called it a text function loosely. `examples/real/wc.intent` now uses it.
4. **`text.find_from(t, part, start)`**, a primitive: the first match at or after `start`, as a position in all of `t`, or `None` (also when `start` is past the end). Without it a server that appends each read to a buffer re-searches the whole buffer for `\r\n\r\n` after every read, which one round 9 session pointed out. It is a primitive like `text.find`, since it is a loop over bytes.
5. **The `_` error now writes the fix.** "a match over Option lists every constructor instead of '_' ..." now ends "replace this case with 'case Some(_) then ...' and 'case None then ...'", naming exactly the constructors the earlier cases don't already cover, with the module (`case text.Equal`) when the match uses it.
6. **The grammar no longer points outside itself.** It referred to `DECISIONS.md` and `ref/`, which the sessions' kit doesn't contain. It now names the library directory (`lib/` beside the tool) and stands alone.

### Round 10, checked

- All 50 programs and attempts check, test and hash exactly as in round 8; none had the `_` case, so the new message shows nowhere in them. The round 9 attempts still check.
- Library tests: `int` 16 (the three `digit_count` examples and its contract), `text` 35 (three `find_from` examples), all passing; every snippet in section 12 was checked with the tool.
- No new sessions were run; round 11 can measure whether section 12 brings first-run checks back to 8 of 8 and whether the wc attempts converge on `int.digit_count`.

## Round 11 (four fresh sessions on the round 10 grammar)

The round 9 experiment again, with only the kit changed: the round 10 grammar (with its section 12 of rules people get wrong first), library and tool, the same spec and the same six examples. Four sessions, `experiment11/`.

### Round 11, measured

| | round 9 | round 11 |
|---|---|---|
| Behaviour checks passed | 4 of 4, 40/40 | 4 of 4, 40/40 |
| Files that checked on the first run | 5 of 8 | 7 of 8 |
| Share of functions matching another attempt | 67 of 131 (51%) | 56 of 128 (44%) |
| wc | 26 of 54 (48%) | 15 of 49 (31%) |
| server | 41 of 77 (53%) | 41 of 79 (52%) |
| Server functions the same in all four | 2 | 4 |

- First-run checks went from 5 of 8 to 7 of 8. Nobody hit the `_`-after-`Some(0)` rule or the parameter-named-like-a-function rule. The one failure was an unused `use option`, the case section 12 shows, so that example did not stop everyone.
- The new helpers were picked up by all four: every wc uses `int.digit_count` (round 9: four hand-written versions under three names) and every server uses `text.find_from`. All four sent errors to standard error, now citing the grammar instead of guessing.
- The share fell in wc and held in server. The wc attempts now agree on spelling but split the work into different helpers: three `column_width` functions all end in `int.digit_count(...)` yet take the whole `Counts` in one and only the byte total in two, and count the shown columns with a helper in some and with `list.length(...)` inline in others. Those are differences of decomposition, which no round so far has touched. With four attempts per round the overall move (51% to 44%) is within what chance gives; rounds 4 to 11 range from 43% to 51%.
- What the sessions still found unclear: `Ok` is a prelude name, so a status variant can't use it (two named theirs `Success`); whether rule 17 applies to a library extern's `Result` (`net.write`, `fs.read_text`); no `option.map` or keep-the-`Some`-values helper; whether `text.Split` may be reused for a program's own pair; and, in the spec, which of several `Content-Length` headers counts (three took the first, one the last).

## Determinism of meaning (Nov 28)

After round 11 the small consistency rounds stopped, and the work turned to making one program mean one thing. The definition, the audit of 21 places where meaning could vary, the rules, their costs and the ranked open list are in `semantics/SEMANTICS.md`; `semantics/harness/determinism.py` is the measure (rule tests, a differential run over four builds and three environments, and a hash-soundness check), scoring 0.

1. **One effect per expression** (grammar rule 18). The hash reorders operands, arguments and fields, so with two effects in one expression two spellings of one hash printed in two orders. Now refused, with `let` on its own line as the fix. No model-written program was newly refused.
2. **Lets are strict, and a `let` that can fail is a step in the hash** (rule 19, section 11). Lazy lets were tried first: they kept every merge, but moved work past the clock reads around it (`parallel.intent` timed `list.map` at 0 ms), so they were set aside. The experiments' consistency share was unchanged (43%, 51%, 44% on rounds 6, 9 and 11).
3. **Laws merge only when sound** (section 11): `option.unwrap_or(o, a * a)` and its `match` failed differently, so a parameter the right side may skip must bind code that can't fail.
4. **`par_map` fails like `map`, tasks are joined at exit, functions have no `==`, dicts compare by contents, closures capture values, exit codes are 0 to 255** (sections 8 and 9).
5. **One depth limit, 4,000,000 levels**, counted the same everywhere; every evaluator thread reserves 8 GiB of address space so the limit comes before the stack's end in every build (measured at most 1,130 bytes a level). A first limit of 100,000 calls broke `examples/real/sorting.intent`, which needs 700,000 levels.
6. **Thread races in the tool**, found by the harness: a constant first read inside `par_map` failed as "depends on itself", and a half-filled table of type names made `main` "return Unit, not Unit" now and then. Fixed.
7. **Tasks take turns at effects** (section 8). Two tasks printing interleaved differently on every run, and a `main` that failed while a task printed cut the task off anywhere from 838 to 3,766 lines in. Now each effect is an event at its task's turn, in id order, and a failure is one too, so both are fixed. Pure work still runs in parallel; the cost is that a task computing while it has the turn holds up the others' effects. Running each task to its end at the spawn was simpler but would block a server.
8. **Record and replay** (`--record`, `--replay`). Every effect already went through one C layer, so recording it there covers the clock, files, arguments, standard input, sockets and C calls. A replay touches nothing outside and stops at the first event that differs, so an edited program can be replayed against a recording of a bug. The harness now replays every program it runs, and the HTTP server serving three requests, byte for byte.
9. **Contracts are part of the meaning** (section 4). `test` checked every call, `run` only calls between functions, and `--contracts=off` none, so a program that broke a contract inside its own recursion failed in `test` and printed a result in `run`. Worse, checking an `ensures` stopped a last-step call being one, so adding an `ensures` that always held made `even` and `odd` run out of depth. Now there is one rule and no option: check every call except within a recursion group, and let a waiting `ensures` keep the last step. Checking every call was rejected because `merge`'s `requires` made the sort quadratic (8,000 ints in 26 s). The harness runs every program with contracts skipped as well and finds that they only ever add failures.
10. **Every expression has one type before the program runs** (rule S13). The checker resolved names but typed only a few simple cases, so all 35 wrong programs written to probe it passed `check`: 29 failed when run, at the first input that reached the mistake, and 6 never failed at all (`1 == "1"` was always false, a generic `pick[T, U]` returned its `U` as a `T`, a dictionary looked up with the wrong key type found nothing). Now `check` infers every expression's type from the written signatures, with unification for generics, and rejects all 35 with a message naming what the value is and what wanted it. Every real example, library module and model-written program that passed before still passes, and `check` takes about 0.3 ms more a file. Inferring signatures as well was rejected: written signatures keep each error at the line of the mistake and stop an edit from changing types elsewhere.
11. **A field two records share is hashed by its place too.** Until S13 the checker couldn't tell which record a read of a shared field name was from, so the hash used the name, and renaming `lines` in `wc.intent` changed 8 of its functions' hashes. Now every read and `with` is hashed by the field's place in the record the checker found. This changed the hashes of 24 of 201 programs (`wc`, the HTTP server, the allocator and the model-written `wc` and server programs), and how many of those programs agree with each other is unchanged.
12. **A `match` is checked through its nested cases** (rule S14). The check looked only at the top of each case, so it rejected `Ok(Some(x))` with `Ok(None)` as not handling `Ok`, and it passed a list match with `[]`, `[x]` and `[x, y, z, ..rest]` that failed on every two-item list. It now uses the usefulness search from Maranget's "Warnings for pattern matching" (2007) and names a value that gets through. No program that passed before is rejected, and `check` is no slower. A top-level `_` over a variant is still not allowed, so adding a constructor still flags every `match`.
13. **A recording keeps a hash of the contracts it ran under** (rule S15). Contracts are outside the logic hash, so a replay after an edit to a contract alone stopped with no reason given. Recordings now hold a hash of every contract the program can reach, and the replay says when only a contract changed. Putting contracts into the logic hash instead was rejected: two functions that compute the same thing would then hash differently because one promises more, which is what S12 keeps apart.
14. **A chain of last-step calls checks each function's contracts once** (rule S16). Recursion through a function value isn't a recursion group, so every call into a function with an `ensures` was checked and its check waited as one level of depth: `spin` passing itself to `bounce` ran out of depth at 4,000,000 steps where the same logic without the `ensures` didn't. Now a chain that comes back to a function it has entered treats the call as the function's own step, as a group does. Working out groups through function values before running was rejected, since which function a value holds is known only at run time.
15. **Memory is freed, and a task may hold 2 GB of values** (rule S17). The tool never freed anything and every `dict.put` copied the dict, so counting 20,000 words held 1.2 GB (Python: 9 MB) and where a program ran out depended on the machine. Values are now reference counted, each name's last read moves its value instead of sharing it, and a value with one holder is changed in place, as in Perceus (Koka, Lean): the same count now holds 4 MB and takes 11 ms instead of 476. The cap counts the bytes values ask for, so it is the same in every build, and `list.par_map` counts its items in list order so it runs out where `list.map` does. A tracing collector was rejected, since when it runs, and so what it counts, varies with timing.
16. **A native build, through LLVM, that takes the evaluator's steps** (rule S18). `make native` compiles every function and closure body to LLVM IR, builds it with clang and loads it before running. It counts the same levels, takes parts in the same order and calls the same checks as the evaluator, and the determinism harness runs it as a fifth build: 69 rule tests, 10,374 runs and 2,197 replays all match. Calls between compiled bodies that check no contract are made directly, a function whose last step calls itself loops in place, and Int and Bool values stay in registers, all counting the same levels; against the evaluator, `fib(30)` is about 6 times faster and a Collatz loop about 14 times. Rust and C as targets were rejected, since each brings its own rules on evaluation order and overflow.

17. **One memory cap for the whole program** (rule S17). The 2 GB cap was per task, so two tasks could each hold 1.2 GB and a program with many tasks could hold many times the cap. Now every task publishes its count at the start of each of its events, and a task fails at its turn, or at the allocation between turns, if its count and what the others held at their last events pass 2 GB. Turns come in a fixed order, so the failure lands at the same step in every build. Reserving memory at turns was rejected for now, since a growing task would wait for every other task's next event.

18. **Every recursion says why it finishes** (rule S19). A recursion that never ended hung the program, or ran until the depth limit, with nothing to say why. Now a function that can call itself again has a `decreases` clause, an Int that is 0 or more and smaller at each call of its recursion group, and `check` rejects one without it; the measure is checked at every call in every build, so a recursion that wouldn't finish fails at the first call that doesn't go down. Code meant to run for ever, like a server's accept loop, uses the `forever` effect instead, which reaches `main`'s signature, so a hang can only happen where a signature says so. 12 functions in 6 of the 8 real programs and 7 library functions needed a measure; only the HTTP server uses `forever`. Inferring measures was rejected at first (see item 20); a timeout was rejected, since where it fires depends on the machine.

19. **Option and Result laws in every program** (Nov 29, rule S3). The new `option.map`, `and_then` and `ok_or` and `outcome.map` and `map_err` each have a law, and `test` now passes a law functions that return an `Option`, so `and_then`'s law is checked too. `option` and `outcome` are loaded for their laws in every program, so a hand-written two-case `match` over an `Option` or a `Result` hashes as the helper's call with or without a `use` line; this narrows item 5 of round 7 to the other modules. A `use` line is still needed to call them.

20. **Check works out the plain measures** (Nov 29, rule S19). A function that calls only itself gets its `decreases` from `check` when one of three written shapes proves it: a list passed on as the shorter rest of a pattern on it, an Int counting down under a condition that keeps it at 0 or more, or an Int counting up to a bound passed on unchanged. The measure is parsed from its text and checked and hashed like one written out, so the two spellings are one program, and it can't fail a run. Item 18 rejected inference because acceptance would depend on the checker's cleverness; with the shapes fixed and written down, it depends on the rule. 7 of the 15 model programs S19 stopped now pass unedited, and 11 of the 19 written measures are no longer needed. Guessing a measure and checking it only at run time was rejected.

21. **A measure check works out is not written** (Nov 29, rule S19). After item 20 a function could be written with or without its plain measure, the same hash both ways, so two copies could still differ by a line. Now `check` warns about a written measure that is the one it works out, and the new `intent-ref fmt` leaves it out, with a `use` line only such measures needed; a different measure stays, since it is a different spec. `fmt` took the 11 out of the real programs and the library, and 3 rule tests, with every hash unchanged, and the harness checks that every file stays in that form. Making it an error was rejected, since the program with the measure is correct and hashes the same.

22. **`fmt` prints the whole written form** (Nov 29). Two copies of a program with the same hashes could still differ in indents, line breaks, spacing, parentheses, the order of record fields, `use` lines and effects, and number and escape spellings, so a diff between two model sessions showed changes that meant nothing. `intent-ref fmt` now parses the file again before anything resolves it and prints it from the tree in one layout (the rules head `grammar/ref/fmt.c`), keeping every comment in order. One semantic edge went with it: measure inference and the law check had looked at whether an expression was in parentheses, so dropping a redundant pair could have changed what `check` accepted; they no longer do. `fmt` put 21 files in that form (6 real programs, 5 library modules, 10 rule tests) with every hash and every `check` and `test` output unchanged. The harness checks that every file is in it, and that the same file printed 40 or 1000 columns wide, or with its spacing scrambled, comes back to it. A formatter with choices (kept line breaks, aligned columns) was rejected, since each choice is a second way to write the same program.

23. **Round 12 sessions, before the freeze** (Nov 29, `semantics/models/round12/`). Four fresh sessions wrote wc and the HTTP server on the grammar with S19 and the full `fmt`: all 40 behaviour checks passed and all 8 files passed `check` on the first run (round 11: 7 of 8), so no rule was changed. What they guessed at went into GRAMMAR.md: when a measure is checked, which count-downs `check` works out, the value of a `for` without `fold`, that `check` doesn't ask for the `option` and `outcome` spellings, and that numbers are written in decimal. `fmt` now keeps a long `else if` chain at one indent. The share of functions matching another attempt fell to 32% (wc rose to 47%, the server fell to 22%), because a hash includes its callees' and the servers' leaves differ by design. None of the differences is only spelling: `++` against one text with holes, and an `if` with its condition negated and branches swapped, already hash as one program.

24. **Wider hashes and a step budget, before the freeze** (Nov 29). Logic, spec and contract hashes are 128 bits, so a function is taken for another by chance about once in 2^64 pairs instead of 2^32; `hash` prints 32 hex digits in the same layout, and older recordings are refused. A task takes at most 1,000,000,000 steps between two effects, a step being a call or a turn of a `for`, and fails at the same step in every build past that (rule S20 in `semantics/SEMANTICS.md`), so nothing hangs, `forever` code included, unless it keeps having effects. `--steps=N` sets the budget and a recording keeps it. The grammar doesn't change.
