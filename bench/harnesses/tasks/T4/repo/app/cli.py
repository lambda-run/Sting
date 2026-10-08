import sys

from app import util


def main(argv=None):
    """Print the weekday of each ISO date argument; exit 2 on a bad date."""
    argv = sys.argv[1:] if argv is None else argv
    out = []
    for arg in argv:
        try:
            out.append(util.parse_date(arg).strftime("%A"))
        except ValueError as e:
            print(f"error: {e}", file=sys.stderr)
            return 2
    print(" ".join(out))
    return 0


if __name__ == "__main__":
    sys.exit(main())
