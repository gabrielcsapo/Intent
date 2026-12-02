# Intent grammar, round 10: the core

This is the core grammar of Intent as of round 10. It stands on its own: everything a program needs is here and in the standard modules' files. The core holds only rules that apply to every program. Everything a library decides (what whitespace is, how text splits, which effects exist, which loops have a shorter name) lives in Intent modules in the library directory (`lib/` beside the tool), written in Intent over a small layer of runtime primitives, and a program uses them exactly as it uses its own modules. It is written so that every program has one reading, and so that two people (or two models) who mean the same thing tend to write the same thing. The tool, `intent-ref` (section 10), parses, checks, hashes, runs and tests everything described here. Section 12 shows, with code, the rules that people new to Intent most often get wrong.

Notation: EBNF. `{ x }` is zero or more, `[ x ]` is optional, `|` is choice, quoted text is a literal token. `NL` is a line break.

## 1. Lexical structure

```
lower_ident  = [a-z] { [a-z0-9_] } ;          (* values, functions, fields, modules *)
upper_ident  = [A-Z] { [A-Za-z0-9] } ;        (* types and constructors *)
int_lit      = digit { digit | "_" } | "0x" hex { hex | "_" } ;
text_lit     = '"' { char | escape | hole } '"' ;
escape       = "\n" | "\t" | "\r" | "\v" | "\f" | "\\" | '\"' | "\{" | "\}" | "\0" ;
hole         = "{" expr "}" ;                 (* Int, Bool or Text; may contain text literals without holes *)
comment      = "--" { any char but NL } ;
```

- Case is part of the grammar. `userName` is rejected with the fix `user_name`, and `Http_Server` with `HttpServer`. Nobody has to guess a convention.
- Keywords: `and as case const decreases do effect else end ensures example extern false fn fold for forall if in is law let match module not or requires result test then true try type use uses with`.
- Line breaks matter in exactly one place: they separate the statements of a block (section 5). Everywhere else they are layout. An expression continues onto the next line when the next line starts with a binary operator, `then` or `else`, or when the line ends with an operator, a comma or an open bracket. A call's `(` and a field's `.` must be on the same line as what they apply to, so `f` on one line and `(x)` on the next is never a call.
- Trailing commas are allowed. Layout, spacing and parentheses never change meaning or hash; `fmt` owns them. `intent-ref fmt` prints every file in one form: two spaces per level, 100 columns, one line when it fits and one item per line when not, parentheses only where needed, record fields in declared order, `use` lines and effects sorted, numbers in plain decimal (`0xFF` and `1_000` are read, and written `255` and `1000`), comments kept in order. The full rules head `grammar/ref/fmt.c`.

## 2. Files and modules

```
file        = module_decl { use_decl } [ effect_decl ] { item } ;
module_decl = "module" module_path NL ;
module_path = lower_ident { "." lower_ident } ;
use_decl    = "use" module_path [ "as" lower_ident ] NL ;
effect_decl = "effect" NL ;
item        = type_decl | fn_decl | extern_decl | const_decl | test_decl | law_decl ;
```

- One module per file, named on the first line. Module `net.http` is the file `net/http.intent`, found next to the program first and then in the library directory (`$INTENT_LIB`, or `lib/` beside the tool).
- The standard modules (`int`, `bool`, `option`, `outcome`, `text`, `list`, `dict`, `console`, `fs`, `env`, `clock`, `net`, `task`, `ffi`) are ordinary modules in the library directory. Nothing is special about them except that the tool ships them.
- Everything from another module is used qualified, and only through a `use` line: `use list` then `list.map(xs, f)`, never a bare `map`. Types and constructors too: `use net` then `conn: net.Conn`, `use text` then `case text.Less` and `text.Split { before: a, after: b }`. Every top-level type, constructor, function, constant and extern is exported; there is no private marker, so a reader never has to ask whether something is reachable.
- `use` lines are sorted, each module is listed once, and every one is used. `as` is only for two modules whose last names are the same: `use net.http as http_server` beside `use web.http`.
- Inside a module, its own items are named bare. A bare type or constructor name is the module's own, or else one of the prelude's (`Option`, `Some`, `None`, `Result`, `Ok`, `Err`), so two modules can each have a `Split` or a `Less` and a reader always knows which one is meant. No module may declare a prelude name. A local name may not equal a module name or a top-level name (rule 11), so `list.length` and `count` each mean one thing.

## 3. Types

```
type_decl    = "type" upper_ident [ type_params ] [ "=" ( record_body | variant_body ) ] NL ;
type_params  = "[" upper_ident { "," upper_ident } "]" ;
record_body  = "{" field_decl { "," field_decl } [ "," ] "}" ;
field_decl   = lower_ident ":" type ;
variant_body = [ "|" ] variant { "|" variant } ;
variant      = upper_ident [ "(" field_decl { "," field_decl } [ "," ] ")" ] ;

type         = [ lower_ident "." ] upper_ident [ "[" type { "," type } "]" ]   (* net.Conn: another module's type *)
             | "fn" "(" [ type { "," type } ] ")" "->" type [ "uses" effects ]
             | "(" type ")" ;                  (* only around a function type with uses *)
```

- A function type with `uses` is wrapped in parentheses when something follows it in a list, and when it is the result of another function type: `fn twice(f: (fn(Int) -> Int uses console), x: Int)`. Without them, `fn(Int) -> Int uses console, x: Int` could read `x` as a second effect, and `fn() -> fn() -> T uses net` could give `net` to either function.

Core types: `Int` (64-bit, overflow is an error), `Bool`, `Text` (immutable bytes, normally UTF-8; files and sockets are read as they are, with no UTF-8 check, so a cut can land inside a character), `Unit` (written `()`), `List[T]`, `Option[T] = Some(value: T) | None` and `Result[T, E] = Ok(value: T) | Err(error: E)`. `Option` and `Result` are core because `try` and rule 17 work on them; they are the prelude, named bare in every module. Every other type is declared by a module and named `module.Type` outside it: the standard modules declare `dict.Dict[K, V]`, `text.Order = Less | Equal | Greater`, `text.Split = { before: Text, after: Text }`, `net.Listener`, `net.Conn` and `task.Task[T]`.

- A type with no `=` is opaque: `type Conn`. It has no constructors, so no code can build, match or read one, inside its module or out; its values come from its module's primitive externs, and at least one of them must return it. A `forall` test or law can't make up values of an opaque type, so such functions are tested with examples. That is how a library offers a handle or a map without the core knowing about either. A module written wholly in Intent declares a record or variant instead.

- A record has named fields; a variant has constructors. There are no tuples, no nulls, no classes, no inheritance and no implicit conversions.
- Variant fields are named in the declaration (that is the documentation) and positional at use: `Rect(w: Int, h: Int)` is built as `Rect(3, 4)` and matched as `Rect(w, h)`.
- Records are built with every field named: `Point { x: 1, y: 2 }`. Field order does not matter to the meaning; the canonical order is the declaration order.
- Two records may have fields of the same name: with `type Counts = { lines: Int, bytes: Int }` and `type Limits = { lines: Int }`, `c.lines` reads the field of `c`'s own type. Name a field for what it holds, even when another record already uses the name.

## 4. Functions, constants, externs, tests and laws

```
fn_decl     = "fn" lower_ident [ type_params ] "(" [ params ] ")" "->" type NL
              [ "uses" effects NL ]
              { "requires" expr NL }
              { "ensures" expr NL }
              [ "decreases" expr NL ]
              { "example" expr NL }
              "=" expr NL ;
params      = param { "," param } [ "," ] ;
param       = lower_ident ":" type ;
effects     = lower_ident { "," lower_ident } ;

const_decl  = "const" lower_ident ":" type "=" expr NL ;

extern_decl = "extern" "fn" lower_ident [ type_params ] "(" [ params ] ")" "->" type NL
              [ "uses" effects NL ]
              { "requires" expr NL }
              { "ensures" expr NL }
              { "example" expr NL }
              "=" text_lit NL ;                (* the symbol *)

test_decl   = "test" text_lit [ "forall" "(" params ")" ] NL
              { "requires" expr NL }
              "=" expr NL ;

law_decl    = "law" lower_ident [ type_params ] "(" params ")" NL
              "=" expr "==" expr NL ;          (* the right side means the left side *)
```

- Parameter and return types are always written. Inside bodies, types are inferred, and `check` types every expression whether or not a run would reach it: a branch, an `example` and a lambda that never runs are checked too. Inside a generic function its type parameters are different types. `==` and `!=` compare two values of one type, so `1 == "1"` is an error rather than `false`. A field is found by the type of the value it is read from, so two records may share a field name.
- The clauses come in this order and no other: `uses`, `requires`, `ensures`, `decreases`, `example`, then `=`. `result` names the return value inside `ensures`.
- Every recursion says why it finishes. A function that calls itself, or is one of a group that call each other directly, has a `decreases`: an `Int` that each call within the group makes smaller and keeps at 0 or more, like `decreases list.length(xs)` or `decreases n - i`. It is worked out like a contract, on every call, and a call that doesn't make it smaller fails, so a recursion that would run for ever fails at the same call in every build. It is checked only at a call from inside the group, where the new value must be 0 or more and smaller than the caller's; the first call isn't checked, so a function that stops when the measure reaches 0 needs no `int.max` or `requires` to keep it from going below. A function meant to run until it is stopped, like a server's accept loop, says `uses forever` instead, and so does every function that calls it, so a program can only run for ever where a signature says it may; pure code never can. Only a recursive function has a `decreases`, and a `forever` one has none. A function that calls only itself may leave it out when it passes a list on as the shorter rest of a pattern on it, or counts an Int down under a condition that keeps it at 0 or more (`if n > 0 then ... f(n - 1)`, or `if n <= 0 then ... else ... f(n - 1)`; `n == 0` doesn't, since `n` could start below 0), or counts one up to a bound it passes on unchanged: `check` then works the measure out, and it is the same program as the measure written out (rule S19 in `semantics/SEMANTICS.md`). So the measure `check` works out is not written: `check` warns about one, and `fmt` leaves it out.
- A pure function with no parameters is a constant, so it must be written `const`. A zero-parameter `fn` must use an effect (`fn main() -> Unit uses console`).
- `example` lines are checked by `intent test`. They document the function with real calls, like doctests, and they are not part of the function's logic hash.
- An extern binds code that is not written in Intent, in one of two ways. A symbol `"intent_<module>_<name>"` is one of the runtime's primitives: the small layer the standard modules are built on (bytes of text, list buffers, files, sockets, clocks, threads). Its arity and effects must match the runtime's, and it may have any types. Any other symbol is a C function: it says `uses ffi`, and its parameters and result are `Int`, `Bool` or `Text`. Contracts on a C extern are checked on every call, so the C side is guarded at the boundary.
- A parameter of function type says which effects the function passed in may use, and the argument may use no others: `fn retry(attempt: (fn() -> Bool uses net), n: Int)` takes a function that uses at most `net`, and `list.filter(xs, keep)` takes a pure `keep`.
- A `test` is a pure `Bool` expression. With `forall`, it is a property: the runner generates inputs for each parameter by type, skips inputs that fail the test's `requires`, and shrinks a failing input before reporting it. Bounds that the `requires` states directly on an `Int` parameter (`n >= 0 and n <= 500`) are used to generate inputs inside them, so few inputs are wasted.
- A `law` says that its right side means its left side, for every value of its parameters. It belongs to its module, like a function, and it has three readers. `intent test` on the module checks it on generated inputs, like a `forall` test: a type parameter gets `Int`, a function parameter gets small pure functions (`x + 1`, `x > 0` and the like), and an input on which both sides fail is skipped. The hash reads code shaped like the right side as the left side (section 11). When the right side is a `for` loop and the left side calls the module's own function, a loop of that shape is an error whose fix is the left side (rule 14). For example, from `lib/list.intent`:

  ```
  law filter_loop[T](xs: List[T], keep: fn(T) -> Bool)
  = filter(xs, keep) == (for x in xs fold kept = [] do
      if keep(x) then kept ++ [x] else kept
    end)
  ```

- How a right side matches code: each parameter matches any expression, the same one each time it appears; a name the right side binds (`x` and `kept` above) matches any name bound in the same place; `+`, `*`, `==` and `!=` match in either order, and the cases of a `match` in any order. A function parameter applied to names the right side binds, like `keep(x)`, matches any pure expression that uses no other name the right side binds (here, not `kept`), and stands for `fn (x: ...) -> Bool = that expression`. Laws are tried in the order their modules were loaded and the order they are written.
- A law is pure, has no `fn` inside it, and every parameter on its left side also appears on its right side, so the right side always says what the left side is. A module's laws apply in every program that loads the module, and not inside the module itself, where its functions are defined by the very code the laws name.
- Contracts are part of the meaning, checked the same way by every command: a call checks the callee's `requires` before the body and its `ensures` on the result, except a call between functions of one recursion group (a function calling itself, or functions that call each other directly), because checking `ensures is_sorted(result)` on every step of a recursion makes the program quadratic. A broken contract, or one that fails while it is worked out, fails the call; checking can change nothing else. A call in last position stays a last step when its function has an `ensures`: the check waits for the final result. A chain of last-step calls checks a function's contracts only when it first enters it, so recursion through a function value (`spin` passing itself to `bounce`) is checked once, like a recursion group (rule S16 in `semantics/SEMANTICS.md`).
- No overloading, no default arguments, no named arguments, no variadic functions.

## 5. Expressions

Lowest to highest precedence. Each level lists everything it allows.

```
expr       = if_expr | match_expr | for_expr | do_block | lambda | logic ;

if_expr    = "if" expr "then" expr "else" expr ;            (* else is required *)
match_expr = "match" expr NL { "case" pattern "then" expr NL } "end" ;
for_expr   = "for" lower_ident "in" expr [ "fold" lower_ident "=" expr ] "do" block "end" ;
do_block   = "do" block "end" ;
block      = NL { stmt NL } expr NL ;
stmt       = "let" ( lower_ident | "_" ) "=" [ "try" ] expr
           | expr ;                                          (* must have type Unit *)
lambda     = "fn" "(" [ params ] ")" "->" type [ "uses" effects ] "=" expr ;

logic      = compare { "and" compare } | compare { "or" compare } ;   (* never mixed *)
compare    = concat [ ( cmp_op | range_op ) concat ]                 (* never chained *)
           | concat "is" [ lower_ident "." ] upper_ident ;           (* constructor test *)
cmp_op     = "==" | "!=" | "<" | "<=" | ">" | ">=" ;
range_op   = "..<" | "..=" ;                                          (* exclusive, inclusive *)
concat     = sum { "++" sum } ;
sum        = product { ( "+" | "-" ) product } ;
product    = unary { "*" unary } ;
unary      = "-" unary | "not" postfix | postfix ;
postfix    = primary { call | field | update } ;
call       = "(" [ expr { "," expr } [ "," ] ] ")" ;   (* same line as what it calls *)
field      = "." lower_ident ;                         (* same line *)
update     = "with" "{" field_init { "," field_init } [ "," ] "}" ;
primary    = int_lit | text_lit | "true" | "false" | "(" ")" | "(" expr ")"
           | "[" [ expr { "," expr } [ "," ] ] "]"
           | lower_ident | lower_ident "." lower_ident          (* local, or module.member *)
           | [ lower_ident "." ] upper_ident [ "(" expr { "," expr } [ "," ] ")" ]  (* constructor *)
           | [ lower_ident "." ] upper_ident "{" field_init { "," field_init } [ "," ] "}"   (* record *)
           | "result" ;
field_init = lower_ident ":" expr ;
```

Rules that keep each form to one reading:

1. `if` always has `else`, so there is no dangling `else`. Conditions are `Bool`; `if count then` is rejected with the fix `if count != 0 then`.
2. `and` and `or` never mix without parentheses: write `(a and b) or c`. Their order is kept, because the left side guards the right.
3. Comparisons never chain: `0 < x < 10` is rejected with the fix `0 < x and x < 10`.
4. `not` takes a single atom (a name, call, field or parenthesized expression). `not a == b` is rejected; write `a != b` or `not (a == b)`.
5. `++` (concatenation of `Text` or `List`) never mixes with arithmetic without parentheses: `"n=" ++ n + 1` is rejected.
6. There is no `/` and no `%`. On negative numbers they mean different things in different languages. Use `int.floor_div`, `int.trunc_div`, `int.floor_mod` or `int.trunc_rem`.
7. A range says whether its end is included: `0 ..< n` or `1 ..= n`. A bare `..` is not a range.
8. There is no indexing operator. `list.get(xs, i)` returns an `Option`, so an out-of-range index is a case you handle, not a crash.
9. `try` appears only as `let x = try f(...)`. If the `Result` is `Err`, the function returns that `Err` right there; otherwise `x` is the `Ok` value. `try` works the same way on an `Option` in a function that returns `Option`: `None` returns `None`, and `Some(v)` gives `v`. A `try` on a `Result` needs a function that returns `Result`, and on an `Option` one that returns `Option`. That makes every early exit visible at the start of a line. There is no `return`, `break` or `continue`.
10. A statement whose value is not `Unit` is an error, so a `Result` can't be dropped by accident. To drop a value on purpose, write `let _ = e`.
11. No shadowing. A name can't be reused while the outer one is in scope, including parameter, pattern and loop names, and a parameter or local can't take the name of a top-level function or constant in the same module: with `fn width(...)` in the file, a parameter is `column_width`, not `width`.
12. No method calls, no pipes, no operator overloading: `text.split(line, " ")` is the only way to write that call.
13. Text is not iterable by itself, because "each character" could mean bytes, code points or lines. Write `text.bytes(t)`, `text.chars(t)` or `text.split(t, "\n")`.
14. A loop that a law names is written as the law's call. When a loaded module states a law whose right side is a `for` loop and whose left side calls the module's own function (section 4), a loop of that shape is rejected with the left side as the fix. The `list` module states five (section 9), so appending a pure expression is `list.map`, appending under a condition is `list.filter`, adding is `list.sum` (or `list.sum(list.map(...))`) and counting is `list.count`. A module of your own can state its own. Effectful loops never match, and a module's own laws don't apply inside it.
15. Interpolation holes take `Int`, `Bool` or `Text` and nothing else, and `"a{b}"` means exactly `"a" ++ b`. A hole may contain text literals (`"{text.join(xs, ", ")}"`), but not holes inside those.
16. `e is Ctor` is the one way to ask which constructor built a value: `p.state is Running`. A `match` whose cases only answer `true` for one constructor and `false` for the rest (or the reverse) is rejected with `e is Ctor` (or `not (e is Ctor)`) as the fix. `is` takes a bare constructor name; to read fields, use `match`.
17. In a program (a module with `main`), a function returns `Result` only if something reads its error. When every use of the result matches `Err(_)`, tests it with `is`, compares it with `== Ok(...)`, or passes it on (with `try`, as an argument, or through a `let`) to places where the error is also never read, the error text is dead data, so the function is rejected with `Option` as the fix. A use that binds the error (`case Err(why) then ...`), prints it, or compares it with `== Err(...)` in an example counts as reading it.
18. At most one part of an expression has effects: of an operator's operands, a call's arguments, a constructor's or record's fields, a list's items, a text's holes, a `with`'s updates, a range's ends, or a loop's source and starting value, only one may call something with effects. `console.write_line("{tick()} {tock()}")` is rejected with the fix `let x = tick()` on its own line. The pure parts are computed first, in written order, then the one with effects, and lines run in written order, so the order of effects is always the order of lines.
19. `let x = e` computes `e` where it stands, whether or not `x` is used later. To compute something only on one path, write it on that path: `if c then a * a else 0`.

## 6. Patterns

```
pattern  = "_" | lower_ident | ["-"] int_lit | text_lit | "true" | "false"
         | [ lower_ident "." ] upper_ident [ "(" pattern { "," pattern } ")" ]   (* text.Less *)
         | "[" [ pattern { "," pattern } [ "," ".." ( lower_ident | "_" ) ] ] "]" ;
```

- `match` dispatches on shape and constants; `if` tests conditions. There are no guards.
- Matching on a variant type lists every constructor, and a top-level `_` is not allowed there, so adding a constructor later makes every unhandled `match` an error instead of a silent fallthrough.
- Matching on `Int`, `Text` or lists ends with a catch-all (`_` or a name), or for lists covers both `[]` and `[x, ..rest]`.
- Nested cases count: `case Ok(Some(x))` and `case Ok(None)` together handle `Ok`, and `[]`, `[Some(x), ..rest]` and `[None, ..rest]` cover a list. `check` rejects any `match` that some value gets through and names one such value (rule S14 in `semantics/SEMANTICS.md`).
- A case can't repeat an earlier case, and `_` must be last.

## 7. Effects

```
effects = lower_ident { "," lower_ident } ;
```

A function lists every effect it can perform. An effect is declared by the module of that name, with `effect` under its module line, so `uses console` means "may call what the `console` module performs" and a program can add its own (`module db` with `effect`, then `uses db`). A module named in `uses` is loaded even without a `use` line, because using an effect is not the same as calling its module's functions. The standard modules declare `console`, `fs`, `env`, `clock`, `net`, `task`, `ffi` and `forever` (section 4). Calling a function means having all of its effects. Contracts, constants and tests are pure, and so is any function passed where the parameter's type has no `uses`. A pure function's result depends only on its inputs, so the runtime may share, cache or parallelize it.

## 8. Concurrency

The core has no concurrency of its own: values are immutable, so nothing can be shared and changed. The `task` module declares the `task` effect and runs effectful work on threads (`task.spawn`, `task.join`), and `list.par_map` runs pure work on every core with the same result as `list.map`, failures included: if several items fail, the one reported is the first, as `list.map` would report it. Tasks not joined when `main` returns are joined then, so their effects all happen, and a failure in any task is the program's failure. Tasks take turns at effects: main is task 0, each spawn gives the next id, and the task whose turn it is does its next effect, spawn, join or finish before the turn passes to the next task in id order that can go. A task waiting in `task.join`, or for input from the world (`console.read_line`, `net.accept`, `net.read`), is passed over until it can go. Pure work runs in parallel. So the order of every task's effects is fixed by the program and its inputs.

## 9. The standard modules

The members, their types, what each one means and examples of each are in the module files in the library directory, and `intent-ref test lib/text.intent` checks those examples and laws. This section only records what the core relies on and what is still built in.

- Written in Intent: `int.max`, `int.min`, `int.abs`, `bool.to_text`, `option.unwrap_or`, `option.map`, `option.and_then`, `option.ok_or`, `outcome.map`, `outcome.map_err`, `list.first`, `list.last`, `list.filter`, `list.count`, `list.any`, `list.all`, `list.find`, `list.contains`, `list.sum`, `list.concat`, `text.is_whitespace`, `text.starts_with`, `text.ends_with`, `text.strip_prefix`, `text.contains`, `text.trim`, `text.repeat`, `text.pad_left`. The rest are primitives, because they are loops over bytes or buffers that the reference interpreter runs far faster in C. Which is which can change without changing any program.
- Whitespace is defined once, by `text.is_whitespace`: space, tab, `\n`, `\v`, `\f` and `\r`. `text.trim` uses it, and the primitive `text.words` splits on the same six bytes.
- `==` and `!=` compare any two values of the same type by structure (records, variants, lists, dicts, `Option`, `Result`). That is core. Functions and handles have no equality or order that doesn't depend on memory, so comparing or sorting them, or using them as dict keys, is a runtime error.
- Laws of the standard modules, each in its module's file and checked by its tests: `list` states that a fold appending `f(x)` is `map(xs, f)`, one appending `x` under `keep(x)` is `filter(xs, keep)`, one counting under `matches(x)` is `count(xs, matches)`, one adding `x` is `sum(xs)`, one adding `f(x)` is `sum(map(xs, f))`, and that `par_map(xs, f)` is `map(xs, f)`. `option` states that `match o case Some(v) then v case None then fallback end` is `unwrap_or(o, fallback)`, that one giving `Some(f(x))` for `Some(x)` and `None` for `None` is `map(o, f)`, one giving `f(x)` for `Some(x)` and `None` for `None` is `and_then(o, f)`, and one giving `Ok(x)` for `Some(x)` and `Err(error)` for `None` is `ok_or(o, error)`. `outcome` states that a match giving `Ok(f(x))` for `Ok(x)` and `Err(e)` for `Err(e)` is `map(r, f)`, and one giving `Ok(x)` for `Ok(x)` and `Err(f(e))` for `Err(e)` is `map_err(r, f)`. The helpers for `Result` are in a module called `outcome` because `result` already names the return value inside `ensures`, so `result.map` would have two readings there. `int` and `bool` state that `to_text(n)` is `"{n}"`. The checker and the hash know none of these by name.
- Types the standard modules declare: `dict.Dict[K, V]`, `net.Listener`, `net.Conn` and `task.Task[T]` are opaque (section 3); `text.Order` and `text.Split` are a variant and a record, declared in `lib/text.intent` beside `compare` and `split_once`, which return them. Nothing is built in but the core types and the prelude.

A program starts at `fn main() -> Int` or `fn main() -> Unit`, with the effects it needs; the `Int` is the exit code, 0 to 255 (anything else is an error, since systems keep only the low byte), and `Unit` exits 0.

Loops and recursion: `for` walks a list; without `fold` its value is `()`. A loop that runs until something happens, like a server's accept loop, is a function that calls itself as its last step, with a `decreases`, or `uses forever` if nothing bounds it (section 4); a call by name in that position does not grow the stack (checked at 5 million calls). A last-step call through a function value nests like any other call, except in `forever` code, so a loop through closures can't run on unseen. Other calls nest, and nesting is limited to 4,000,000 levels on every machine, thread and build, so a deep recursion fails at the same point everywhere: a level is one expression inside another, plus 1 for each call and 1 for each 8, or part of 8, of its parameters and locals. `if n <= 0 then 0 else 1 + depth(n - 1)` takes 5 levels a call, so it can recurse about 800,000 deep. The last step is the body itself, the `then` or `else` branch of an `if` that is the last step, a case of a `match` that is the last step, or the last line of a `do` block that is the last step. A call inside `and`, `or`, `++` or another call's arguments is not a last step. An effect that happens only sometimes is an `if` with `()` as its other branch: `if verbose then console.error_line(msg) else ()`. A value is freed as soon as nothing holds it, so a loop that never ends doesn't grow, and a dict or text built up in a loop is changed in place. A program may hold 2 GB of values at once, all its tasks together, counted the same on every machine, and fails at the same step everywhere if it would hold more (rule S17 in `semantics/SEMANTICS.md`). A task may take at most 1,000,000,000 steps between two effects, where a step is a call or a turn of a `for`, and fails at the same step everywhere past that, so a computation can't run on unseen, in `forever` code too (rule S20). A `for ... fold` whose body has effects (reading each file, say) is allowed; rule 14 only applies to pure bodies.

Conventions every program follows, so that two programs that do the same thing look the same:

- Errors and usage messages go to standard error with `console.error_line`, and the program then exits with a non-zero code from `fn main() -> Int`. Normal output goes to standard output with `console.write_line` or `console.write`.
- A law's left side is the spelling to write. `"{n}"` is the left side of `int`'s law, so a number as text is always a hole, `"{n}"` or `"{n} bytes"`, also as an argument (`text.pad_left("{n}", width, " ")`), and `int.to_text` is only for passing as a function value, `list.map(counts, int.to_text)`. Likewise `list.filter(xs, keep)`, not the loop it stands for, and `option.map(o, fn (x: T) -> U = ...)`, `option.and_then`, `option.ok_or`, `outcome.map` and `outcome.map_err`, not the two-case `match` each stands for. A `match` whose cases do more than one of these is still a `match`. `check` doesn't ask for these spellings yet; the hash already makes each of them one program with the `match`, also when the case calls its own function back.
- The width of a number, for lining up a column, is `int.digit_count(n)` (it does not count a `-`), not `text.byte_length("{n}")`.
- Searching a buffer that grows, like a socket read, is `text.find_from(buffer, "\r\n\r\n", start)`, with `start` where the last search stopped, so each read searches only the new bytes. `text.find(t, part)` is the search from the beginning.

The standard modules follow one naming rule, and a module of your own should too: names say exactly what they count, so `text.byte_length` and `text.char_count`, never a bare `length` on text.

## 10. The tool

`intent-ref check | test | run | call | hash FILE`. Tool options come after the command and before the file: `--strict` adds warnings (for now, a function with no `ensures`), `--stats` prints timing for `call`, `--record=FILE` writes every effect of a `run` or `call` and its result to FILE, and `--replay=FILE` runs it again with every input taken from FILE, touching nothing outside and stopping with exit code 3 at the first effect that differs. `--steps=N` sets the step budget of a `run`, `call` or `test` (rule S20); a recording keeps it, and a replay uses the recorded one. Everything after the file goes to the program, so a program's own `--lines` never reaches the tool. `hash` lists only the file's own functions; the modules it uses are hashed into the functions that call them.

## 11. What the hash ignores

Each function gets a logic hash over its body, computed after these rewrites, so these spellings are one program:

- names of functions, parameters and locals; layout; parentheses; comments;
- names of record types, variant types, constructors, fields and consts. A constructor is hashed by its position in its type (with the type's number of constructors and its own number of fields), a field by its position in its record, and a const by its value, so `type Head = { method: Text, target: Text }` and `type RequestLine = { verb: Text, path: Text }` build the same program. Positions count, so `p.x` and `p.y` still differ, and so does declaring the same fields in another order. Type names are still checked: a `Head` can't be passed where a `RequestLine` is expected. This holds for a field name that two records share too, since `check` finds the record each read and each `with` is from (rule S13). Names never reach a program's output (they appear only in failure reports), so the same hash still means the same behaviour. This is for the program's own types and those of its own modules; the prelude's and the standard modules' (`Some`, `text.Less`, `text.Split`, `net.Conn`) are hashed by their full names, because every program means the same thing by them;
- the order of parameters of different types: `f(s: Show, c: Counts)` and `f(c: Counts, s: Show)` are one function, and each call is hashed with its arguments in the same canonical order. Parameters of the same type keep their written order, because swapping them can change the meaning (`a - b` against `b - a`);
- operand order of `+`, `*`, `==`, `!=`; `a > b` and `b < a`; `not` pushed into comparisons and through `and`/`or`; `not not x`; `x == true`; `x + 0`, `x * 1`, `-(-x)`, `x - -3`;
- `if not c then a else b` and `if c then b else a`; `match b case true ... case false ...` and `if`;
- a pure `let` whose expression can't fail (names, literals, field reads, comparisons, constructors of such parts) and writing it inline. A `let` that could fail (arithmetic, a call) is a step, because it runs even when its value isn't used (section 5, rule 19);
- `"a{b}"` and `"a" ++ b`, and how a `++` chain is grouped;
- the order of record fields and of cases over distinct constructors;
- a text literal inside a hole and the same literal bound with `let` first;
- `fn (x: T) -> U = f(x)` and `f`;
- code shaped like the right side of a law of a loaded module (section 4) and the law's left side, when that is the same program: a law's left side computes every argument, so a parameter that the right side uses only on some paths must be bound to code that can't fail, and none may have effects. With the standard modules, that makes one program of `option.unwrap_or(o, d)`, `option.map`, `option.and_then`, `option.ok_or`, `outcome.map` and `outcome.map_err` and the `match` each stands for, `list.par_map` and `list.map`, and `int.to_text(n)` or `bool.to_text(b)` and `"{n}"`, also inside a longer text. A law whose sides are two calls with the same parameters in the same places (`par_map(xs, f)` is `map(xs, f)`) also makes the two functions one when they are passed as values.

A call to a function from another module is hashed by that function's body, like a call inside the file, so renaming a module or a library function doesn't change a caller's hash. A call to a primitive is hashed by its module and name. A law needs its module loaded: a program that never uses `list` writes its loop as a loop, and that is hashed as one. `option` and `outcome` are the exception: they are loaded for their laws in every program, so a two-case `match` over an `Option` or a `Result` hashes as the helper's call whether or not the program has a `use` line for them (it still needs one to call them).

Contracts and examples get a separate spec hash, so adding a test or tightening a contract doesn't invalidate cached results of the logic.

## 12. Rules people get wrong first

Each of these has tripped up several people writing their first Intent program. The checker's message names the fix in every case, but it is quicker to write it right.

**A `match` over a variant lists every constructor, even after a constant case.** A `_` is never a case of an `Option`, `Result` or any other variant, also when an earlier case is narrower, like `Some(0)`. Cover the rest of that constructor with `_` inside it, then the other constructors (section 6):

```
-- wrong: '_' stands for Some(n) and for None
= match limit
    case Some(0) then "no limit"
    case _ then "a limit or none"
  end

-- right
= match limit
    case Some(0) then "no limit"
    case Some(_) then "a limit"
    case None then "none"
  end
```

On `Int`, `Text` and lists it is the other way round: those have no constructors to list, so the last case is `_` or a name.

**A parameter or local can't take the name of a top-level function or constant of the same module** (rule 11). If the file has `fn start(...)`, a parameter that is a position is `start_at`, `offset` or `from`, not `start`. Check the file's own function names before naming locals; `count`, `total`, `start`, `width`, `line` and `name` are the usual clashes.

```
fn line_end(buffer: Text, from: Int) -> Option[Int]   -- not 'start' when fn start exists
= text.find_from(buffer, "\n", from)
```

**Every `use` line is used, and lists only modules whose members the file names** (section 2). A `use` line is for writing `module.name`. Writing `"{n}"` names nothing from `int`, so it needs no `use int`; naming an effect in `uses` loads its module, so a function that only passes `console` on needs no `use console`. Add the line when you write the first `module.name` from that module, and remove it with the last.

```
module app
use console           -- console.write_line below
use list              -- list.sum below

fn main() -> Unit
  uses console
= console.write_line("total {list.sum([1, 2])}")   -- no 'use int' for the hole
```

**Another module's types and constructors carry its name** (section 2): `net.Conn`, `dict.Dict[Text, Int]`, `case text.Less`, `text.Split { before: a, after: b }`. Only `Option`, `Some`, `None`, `Result`, `Ok` and `Err` are bare everywhere.

**Every statement but the last in a block is `Unit`** (rule 10). To call a function for its effect and drop a result, write `let _ = f(x)`; an unused `Result` is an error, not a warning.
