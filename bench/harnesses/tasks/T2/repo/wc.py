"""wc.py: count lines, words and characters of text files.

Usage: python3 wc.py FILE [FILE ...]

For every file one line "LINES WORDS CHARS NAME" is printed; with more than
one file a final "LINES WORDS CHARS total" line follows. Files are read as
UTF-8; CHARS counts characters (not bytes), WORDS counts whitespace-separated
words, LINES counts newline characters. A missing file is reported on stderr
as "wc.py: NAME: No such file", the remaining files are still counted, and the
exit status is 1.
"""

import argparse
import sys


def count(text):
    return text.count("\n"), len(text.split()), len(text)


def main(argv=None):
    parser = argparse.ArgumentParser(prog="wc.py", description="count lines, words and characters")
    parser.add_argument("files", nargs="+", metavar="FILE")
    args = parser.parse_args(argv)

    totals = [0, 0, 0]
    status = 0
    for name in args.files:
        try:
            with open(name, encoding="utf-8") as f:
                text = f.read()
        except FileNotFoundError:
            print(f"wc.py: {name}: No such file", file=sys.stderr)
            status = 1
            continue
        lines, words, chars = count(text)
        totals[0] += lines
        totals[1] += words
        totals[2] += chars
        print(f"{lines} {words} {chars} {name}")
    if len(args.files) > 1:
        print(f"{totals[0]} {totals[1]} {totals[2]} total")
    return status


if __name__ == "__main__":
    sys.exit(main())
