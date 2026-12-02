# Consistency experiment spec

Write these four functions, with exactly these names, parameter names and types.

1. `clamp(x: Int, lo: Int, hi: Int) -> Int`
   Precondition: lo <= hi. Returns lo if x is below lo, hi if x is above hi, else x.

2. `count_vowels(t: Text) -> Int`
   Number of ASCII vowels a, e, i, o, u in t, upper or lower case. Other characters don't count.

3. `parse_kv(line: Text) -> Option[Pair]` with `type Pair = { key: Text, value: Text }`
   Split line at the FIRST '='. Trim spaces from both sides of key and value.
   Return None if there is no '=' or the trimmed key is empty. Otherwise Some(Pair).
   Examples: "a = 1" -> Some(Pair{key "a", value "1"}); "x=y=z" -> Some(key "x", value "y=z");
   "=5" -> None; "novalue" -> None; "k=" -> Some(key "k", value "").

4. `total_due(items: List[Item]) -> Int` with `type Item = { price: Int, qty: Int, paid: Bool }`
   Sum of price * qty over the items that are not paid.
