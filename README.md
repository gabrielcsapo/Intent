# Intent

Intent is a new, Turing-complete programming language designed to be written by language models. It aims to make generated code more accurate and more consistent. It does that by removing ambiguity: every meaning has exactly one form, and any form that could be read two ways is rejected with the fix.

This folder holds a working prototype of the core. The toolchain is plain C11 (about 2,800 lines) and needs nothing but a C compiler. Native compilation emits LLVM IR as text and hands it to `clang`. No Rust, no LLVM libraries and no other dependencies.

## Build and run

```
make                 # builds ./intent with cc
./intent demo        # a guided tour of every idea below
make test            # 50 end-to-end tests, including native builds
```

Commands:

```
intent run   <file> <fn> [args...] [--no-memo] [--trace]
intent check <file>                         static checks, then a bounded contract check
intent fmt   <file>                         print the one canonical form
intent graph <file> <fn> [--dot]            the node graph (pipe --dot to `dot -Tsvg`)
intent build <file> <fn> [-o out] [--no-memo] [--emit-ll]
                                            native executable through LLVM IR
```

`intent build` looks for the runtime in `$INTENT_RUNTIME`, then next to the executable, then in `./runtime`. `demo-output.txt` is a full captured run of the demo.

## Where the code lives

The canonical home of Intent is the GitHub repository https://github.com/gabrielcsapo/Intent. All work is committed there and pushed to `main`. The project's shared folder is a working copy kept in sync with what was pushed, so when you change it, commit and push the change to `main` too, and pull before you start.

## The language

```
-- Naive Fibonacci, written the slow way on purpose.
fn fib(n: Int) -> Int
  requires n >= 0
  ensures result >= 0
= if n < 2 then n else fib(n - 1) + fib(n - 2)
```

A program is a list of functions. Each one has typed parameters, a return type, the effects it uses, `requires` clauses (what callers must guarantee), `ensures` clauses (what it promises, with `result` bound to the return value) and a body that is one expression. Types are `Int` (64-bit, checked) and `Bool`. Control flow is `if`, recursion and calls. That is enough for Turing completeness.

## 1. Ambiguity removed

Ambiguity is the core focus. When two models, or one model on two days, write the same logic in different ways, reviewers can't tell the versions are equal, caches miss and diffs are noisy. When one spelling has two readings, a model picks the wrong one and nothing complains. Intent attacks both problems.

**One meaning, one form.** These pairs build the same graph node, so they get the same hash:

| written | is the same node as |
|---|---|
| `0 < x` | `x > 0` |
| `not (x <= 0)` | `x > 0` |
| `1 + x`, `y * x` | `x + 1`, `x * y` |
| `x - -3` | `x + 3` |
| `-(-x)`, `x * 1`, `x + 0` | `x` |
| `fib(n - 2) + fib(n - 1)` | `fib(n - 1) + fib(n - 2)` |
| renamed function or parameters, different layout, extra parentheses | the original |

Normalization runs as each node is built (`canon` in `src/graph.c`). It orders the operands of `+`, `*`, `==` and `!=`. It mirrors comparisons so the operand with the lower rank sits on the left (`result`, then parameters, then compound expressions, then literals). It pushes `not` into comparisons, cancels double negation and folds negative literals.

`fmt` fixes layout, spacing, parentheses and spelling, but it keeps the operand order the author wrote. The hash ignores that order, and the label table remembers which way round each node was written, so `fmt` never moves code around and a diff only shows real changes. If one function writes the same expression both ways, the first spelling wins.

Two things are deliberately left alone. The order of `and` and `or` is kept, because the left side guards the right (`y != 0 and floor_div(x, y) > 1`). Constants are not folded, so `60 * 60` keeps the intent that `3600` would hide.

**No form with two readings.** These are rejected, and the error says how to write each reading:

- `/` and `%`. On negative numbers they mean different things in different languages (`-7 / 2` is -4 in Python and -3 in C). Write `floor_div`, `trunc_div`, `floor_mod` or `trunc_rem`.
- Chained comparisons such as `0 < x < 10`. Write `0 < x and x < 10`.
- `and` mixed with `or` without parentheses. Write `(a and b) or c` or `a and (b or c)`.
- An `Int` where a `Bool` is needed. There are no implicit conversions and no nulls. Write `flags != 0`.

**Unstated intent is flagged.** A function with no `ensures` gets a warning, because nothing says what it promises, so nothing can check it.

## 2. The program is a graph

Code is stored as a content-addressed, hash-consed graph. Each node's hash covers its kind and its children's hashes, so equal subexpressions are one node. Parameters are positions, not names, and names live in a label table outside the graph, so renaming changes no hash. A call points at the callee's hash, and recursion is an edge back to the function's own node. The demo shows `fib` lowering to 21 requested nodes and 15 stored ones.

## 3. Shared work

A pure function's answer depends only on its hash and its inputs, so answers are cached under that key. Naive `fib(30)` runs 31 body evaluations instead of 2,692,537. After that, `fib(92)` needs only 62 new ones. Effectful functions are never cached.

## 4. Contracts with counterexamples

`requires` and `ensures` are checked at runtime. A failure names the clause, the inputs, the result, the clause with values filled in and who is to blame: the caller for `requires`, the body for `ensures`. Integer overflow and division by zero are errors, never silent wraps.

`intent check` also runs a bounded checker. It tries every input from -12 to 12 plus the values on each side of every literal the function mentions, smallest first. On `examples/bugs.intent` it finds `abs(-1)`, `average(0, 0)` and `clamp_percent(-1)`. A pass is evidence, not proof. An SMT prover is meant to replace the checker at the same entry point (`src/verify.c`).

## 5. Declared effects

A function that calls `print` must say `uses console`, and contracts must be pure. Effects are part of the signature, so a reader, a cache or a model can trust a pure signature.

## 6. Edit and replay

Replacing a function changes its hash and the hash of everything that calls it, and nothing else. In the demo, editing `shipping` changes `shipping` and `total`. On replay, `subtotal` and `unit_price` answer from the cache. A trace keeps every call's inputs and outputs, so you can step back through a run. An edit whose bounded check finds a counterexample is rejected before it replaces anything.

## 7. Native code through LLVM

`intent build` emits LLVM IR as text and compiles it with `clang -O2` against a 100-line C runtime (`runtime/intent_rt.c`). Native code keeps every guarantee:

- checked overflow uses `llvm.sadd/ssub/smul.with.overflow`;
- each contract clause becomes a branch to `intent_fail`, which prints the same report as the interpreter;
- the memo table is keyed by the same content hash, so native `fib(30)` also runs 31 evaluations;
- the four division operators match the interpreter for every sign combination (tested).

## Layout

```
src/parser.c    lexer and parser; rejects ambiguous forms
src/check.c     types, effects, pure contracts, call-graph checks
src/graph.c     hash-consed store, normalization, lowering, edits
src/print.c     canonical printer, graph listing, Graphviz output
src/eval.c      evaluator, cache, contract checks, failure reports
src/verify.c    bounded contract checker (SMT goes here)
src/llvm.c      LLVM IR emitter and native build
src/main.c      command line and demo
runtime/        C runtime linked into native executables
examples/       fib, shop, bugs, effects
tests/run.sh    end-to-end tests
```

## Limits of the prototype

- Only `Int` and `Bool`. No data types, strings or collections yet.
- The bounded checker is evidence, not proof.
- Native code supports at most 4 arguments per cached call.
- The interpreter walks the tree recursively on a 1 GB stack.

## Next steps

1. **Data types.** Records and tagged unions with exhaustive matching, so "no nulls" covers real data. Then lists and strings.
2. **SMT proofs.** Translate `requires and not ensures` to SMT-LIB and ask a solver. A model is a counterexample and `unsat` is a proof. Proven clauses can then compile to `llvm.assume` instead of runtime checks.
3. **More ambiguity rules.** Measure where models disagree on real tasks, and turn each frequent disagreement into a canonical form or a rejection.
4. **A persistent store.** Save the graph and cache to disk, so edits, replays and caches survive between runs and can be shared.
5. **Self-hosting.** Rewrite the parser, checker and LLVM emitter in Intent itself once data types exist, keeping the C version only as a bootstrap.
6. **Model evaluation.** Have models write the same tasks in Intent and in an existing language, and compare how often the code is correct and how often separate runs produce the same hash.
