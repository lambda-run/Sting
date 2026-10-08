from .util import money, parse_date


def invoice_line(item, cents, due):
    """Render "ITEM: AMOUNT due YYYY-MM-DD (weekday)"."""
    day = parse_date(due)
    return f"{item}: {money(cents)} due {day.isoformat()} ({day.strftime('%A')})"


def overdue(due, today):
    """True when ``today`` is after the ``due`` date (both ISO strings)."""
    return parse_date(today) > parse_date(due)
