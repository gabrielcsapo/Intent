from dataclasses import dataclass
from typing import Optional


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
    key, sep, value = line.partition("=")
    if not sep:
        return None
    key = key.strip(" ")
    if not key:
        return None
    return Pair(key=key, value=value.strip(" "))


def total_due(items: list[Item]) -> int:
    return sum(item.price * item.qty for item in items if not item.paid)
