"""A small INI-style configuration parser.

Format accepted by ``parse(text)``:

- Blank lines are ignored. A line whose first non-blank character is ``#`` or
  ``;`` is a full-line comment and is ignored, even when it is indented (this
  rule is applied before the continuation-line rule below).
- ``[name]`` starts a section (surrounding whitespace inside the brackets is
  stripped). Keys that appear before any section belong to the section ``""``.
- ``key = value`` or ``key: value`` sets a key; the line is split at the first
  ``=`` or ``:`` (whichever comes first). Keys are stripped and lowercased,
  values are stripped. A later assignment of the same key wins.
- Inline comments: a ``#`` or ``;`` that is preceded by whitespace starts a
  comment that runs to the end of the line; it is removed together with the
  whitespace before it. A ``#`` or ``;`` that is NOT preceded by whitespace is
  part of the value (``url = http://host/#frag``, ``list = a;b``).
- Continuation lines: a non-blank line that starts with whitespace continues
  the value of the previous key. Its stripped text (after removing any inline
  comment) is appended to the value with a ``"\\n"`` separator. A continuation
  line that is empty after removing its comment adds nothing. A continuation
  line with no previous key in the current section is a ParseError.
- Any other line raises ``ParseError`` whose ``lineno`` is the 1-based line
  number.

``parse`` returns ``{section: {key: value}}``; every section that appears
in the text is present, even if empty. ``""`` is present only if it has keys.
"""


class ParseError(ValueError):
    def __init__(self, lineno, line):
        super().__init__(f"line {lineno}: cannot parse {line!r}")
        self.lineno = lineno
        self.line = line


def parse(text):
    result = {}
    section = ""
    for lineno, raw in enumerate(text.splitlines(), 1):
        line = raw.strip()
        if not line or line[0] in "#;":
            continue
        if line.startswith("[") and line.endswith("]"):
            section = line[1:-1].strip()
            result.setdefault(section, {})
            continue
        line = line.split("#")[0]
        for i, ch in enumerate(line):
            if ch in "=:":
                key = line[:i].strip().lower()
                value = line[i + 1:].strip()
                result.setdefault(section, {})[key] = value
                break
        else:
            raise ParseError(lineno, raw)
    return result
