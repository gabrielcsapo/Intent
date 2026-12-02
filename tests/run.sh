#!/bin/sh
# Small end-to-end tests. Usage: sh tests/run.sh path/to/intent
# Run from the intent folder. Native tests need clang and write to a temp folder.
I=${1:-./intent}
pass=0; fail=0
t() { # name, expected output, command...
  name=$1; want=$2; shift 2
  got=$("$@" 2>&1)
  if printf '%s' "$got" | grep -qF -- "$want"; then pass=$((pass+1)); else fail=$((fail+1)); printf 'FAIL %s\n  want: %s\n  got:  %s\n' "$name" "$want" "$got"; fi
}
tmpfiles=""
src() { f=$(mktemp); tmpfiles="$tmpfiles $f"; printf '%s\n' "$1" > "$f"; echo "$f"; }

t "fib(30) shares work"     "31 body evaluations" "$I" run examples/fib.intent fib 30
t "fib(30) value"           "832040"               "$I" run examples/fib.intent fib 30
t "naive fib is exponential" "2692537 body"        "$I" run examples/fib.intent fib 30 --no-memo
t "overflow is caught"      "does not fit in Int"  "$I" run examples/fib.intent fib 93
t "requires blames caller"  "blame:   the top-level call" "$I" run examples/fib.intent fib -1
t "abs bug found"           "counterexample: abs(-1)" "$I" check examples/bugs.intent
t "division by zero found"  "average(0, 0)"        "$I" check examples/bugs.intent
t "boundary at 100 checked" "held for all 17"      "$I" check examples/shop.intent
t "missing ensures warned"  "has no \`ensures\`"   "$I" fmt examples/bugs.intent
t "slash rejected"          "write \`floor_div(a, b)\`" "$I" fmt "$(src 'fn f(x: Int) -> Int = x / 2')"
t "percent rejected"        "can be read two ways" "$I" fmt "$(src 'fn f(x: Int) -> Int = x % 2')"
t "chained cmp rejected"    "chained comparisons"  "$I" fmt "$(src 'fn f(x: Int) -> Bool = 0 < x < 9')"
t "and/or mix rejected"     "\`and\` mixed with \`or\`" "$I" fmt "$(src 'fn f(a: Bool, b: Bool) -> Bool = a or a and b')"
t "parenthesised and/or ok" "= a or (a and b)"     "$I" fmt "$(src 'fn f(a: Bool, b: Bool) -> Bool = a or (a and b)')"
t "no Int as Bool"          "no implicit conversions" "$I" fmt "$(src 'fn f(x: Int) -> Bool = if x then true else false')"
t "undeclared effect"       "Add \`uses console\`" "$I" fmt "$(src 'fn f(x: Int) -> Int = print(x)')"
t "mutual recursion"        "recursion"            "$I" fmt "$(src 'fn a(x: Int) -> Int = b(x)
fn b(x: Int) -> Int = a(x)')"
t "not pushed into compare" "= 0 < x"              "$I" fmt "$(src 'fn f(x: Int) -> Bool = not (0 >= x)')"
t "written order kept"      "= 1 + x"              "$I" fmt "$(src 'fn f(x: Int) -> Int = 1 + x')"
t "comparison order kept"   "requires lo <= hi"    "$I" fmt "$(src 'fn f(lo: Int, hi: Int) -> Int requires lo <= hi = lo')"
t "first spelling wins"     "= (b + a) * (b + a)"  "$I" fmt "$(src 'fn f(a: Int, b: Int) -> Int = (b + a) * (a + b)')"
same=$(src 'fn f(x: Int) -> Int = 1 + x
fn g(x: Int) -> Int = x + 1')
t "same hash either order"  "$("$I" graph "$same" f | tail -1 | cut -c3-11)" "$I" graph "$same" g
t "each fn keeps its order" "= x + 1"              "$I" fmt "$same"
t "canonical subtraction"   "= x + 3"              "$I" fmt "$(src 'fn f(x: Int) -> Int = x - -3')"
t "floor_div semantics"     "-4"                   "$I" run "$(src 'fn f(x: Int) -> Int = floor_div(x, 2)')" f -7
t "trunc_div semantics"     "-3"                   "$I" run "$(src 'fn f(x: Int) -> Int = trunc_div(x, 2)')" f -7
t "floor_mod semantics"     "1"                    "$I" run "$(src 'fn f(x: Int) -> Int = floor_mod(x, 2)')" f -7
t "trunc_rem semantics"     "-1"                   "$I" run "$(src 'fn f(x: Int) -> Int = trunc_rem(x, 2)')" f -7

if command -v clang >/dev/null 2>&1; then
  d=$(mktemp -d)
  "$I" build examples/fib.intent fib -o "$d/fib" >/dev/null 2>&1
  "$I" build examples/fib.intent fib -o "$d/naive" --no-memo >/dev/null 2>&1
  "$I" build examples/shop.intent total -o "$d/total" >/dev/null 2>&1
  t "native fib(30)"         "832040"              "$d/fib" 30
  t "native shares work"     "31 body evaluations" "$d/fib" 30
  t "native naive"           "2692537 body"        "$d/naive" 30
  t "native overflow"        "does not fit in Int" "$d/fib" 93
  t "native requires"        "requires failed"     "$d/fib" -1
  t "native shop total"      "1350"                "$d/total" 150
  for f in floor_div trunc_div floor_mod trunc_rem; do
    s=$(src "fn f(x: Int, y: Int) -> Int = $f(x, y)")
    "$I" build "$s" f -o "$d/$f" >/dev/null 2>&1
    for a in "-7 2" "7 -2" "-7 -2" "7 2"; do
      t "native $f($a) matches interpreter" "$("$I" run "$s" f $a 2>/dev/null)" "$d/$f" $a
    done
  done
  rm -rf "$d"
else
  echo "clang not found: skipping native tests"
fi

rm -f $tmpfiles
echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ]
