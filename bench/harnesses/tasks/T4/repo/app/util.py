"""Miscellaneous helpers."""

import datetime


def parse_date(text):
    """Parse an ISO "YYYY-MM-DD" date (surrounding whitespace allowed).

    Raises ValueError for anything else.
    """
    text = text.strip()
    parts = text.split("-")
    if len(parts) != 3 or [len(p) for p in parts] != [4, 2, 2] or not all(p.isdigit() for p in parts):
        raise ValueError(f"not an ISO date: {text!r}")
    return datetime.date(int(parts[0]), int(parts[1]), int(parts[2]))


def chunked(items, size):
    """Split a list into lists of at most ``size`` items."""
    if size <= 0:
        raise ValueError("size must be positive")
    return [items[i:i + size] for i in range(0, len(items), size)]


def money(cents):
    """Format an integer number of cents as "12.34"."""
    sign = "-" if cents < 0 else ""
    cents = abs(cents)
    return f"{sign}{cents // 100}.{cents % 100:02d}"
