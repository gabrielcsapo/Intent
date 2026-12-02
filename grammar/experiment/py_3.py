from dataclasses import dataclass
from typing import List, Optional


@dataclass
class Pair:
    key: str
    value: str


@dataclass
class Item:
    price: int
    qty: int
    paid: bool


def clamp(x: int, lo: int, hi: int) -> int:
    assert lo <= hi, "precondition: lo <= hi"
    if x < lo:
        return lo
    if x > hi:
        return hi
    return x


def count_vowels(t: str) -> int:
    return sum(1 for c in t if c in "aeiouAEIOU")


def parse_kv(line: str) -> Optional[Pair]:
    if "=" not in line:
        return None
    key, value = line.split("=", 1)
    key = key.strip(" ")
    value = value.strip(" ")
    if key == "":
        return None
    return Pair(key=key, value=value)


def total_due(items: List[Item]) -> int:
    return sum(item.price * item.qty for item in items if not item.paid)
