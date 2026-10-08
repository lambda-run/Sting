from app.util import chunked, parse_date


def days_between(start, end):
    """Number of days from ``start`` to ``end`` (ISO date strings)."""
    return (parse_date(end) - parse_date(start)).days


def weekly_pages(dates, per_page=7):
    """Sort ISO date strings chronologically and split them into pages."""
    return chunked(sorted(dates, key=parse_date), per_page)
