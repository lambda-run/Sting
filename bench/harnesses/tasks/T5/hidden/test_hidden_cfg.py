import unittest

from cfg import ParseError, parse


class HiddenCfgTest(unittest.TestCase):
    def test_keys_before_section(self):
        self.assertEqual(parse("Name = top\n[s]\n"), {"": {"name": "top"}, "s": {}})

    def test_empty_sections_present(self):
        self.assertEqual(parse("[ a ]\n[b]\n"), {"a": {}, "b": {}})

    def test_first_separator_wins(self):
        cfg = parse("[s]\ntime = 12:30\nmap: a=b\n")
        self.assertEqual(cfg["s"], {"time": "12:30", "map": "a=b"})

    def test_semicolon_and_hash_without_space_are_values(self):
        cfg = parse("[s]\nlist = a;b;c\ncolor=#fff\ntag = x#1 # comment\n")
        self.assertEqual(cfg["s"]["list"], "a;b;c")
        self.assertEqual(cfg["s"]["color"], "#fff")
        self.assertEqual(cfg["s"]["tag"], "x#1")

    def test_tab_before_comment(self):
        self.assertEqual(parse("[s]\nk = v\t; c\n")["s"]["k"], "v")

    def test_full_line_comments_indented(self):
        self.assertEqual(parse("[s]\n   # note\n\t; note\nk = v\n")["s"], {"k": "v"})

    def test_continuation_with_comment_only(self):
        cfg = parse("[s]\nk = a\n    ; just a comment\n    b\n")
        self.assertEqual(cfg["s"]["k"], "a\nb")

    def test_continuation_of_empty_value(self):
        cfg = parse("[s]\nk =\n  first\n  second\n")
        self.assertEqual(cfg["s"]["k"], "\nfirst\nsecond")

    def test_continuation_without_key_is_error(self):
        with self.assertRaises(ParseError) as ctx:
            parse("[s]\n  orphan\n")
        self.assertEqual(ctx.exception.lineno, 2)

    def test_continuation_does_not_cross_sections(self):
        with self.assertRaises(ParseError) as ctx:
            parse("[a]\nk = v\n[b]\n  more\n")
        self.assertEqual(ctx.exception.lineno, 4)

    def test_last_assignment_wins(self):
        self.assertEqual(parse("[s]\nK = 1\nk = 2\n")["s"], {"k": "2"})

    def test_blank_line_ends_nothing(self):
        cfg = parse("[s]\nk = a\n\n  b\n")
        self.assertEqual(cfg["s"]["k"], "a\nb")

    def test_error_lineno(self):
        with self.assertRaises(ParseError) as ctx:
            parse("\n\n[s]\nk = v\nbad line\n")
        self.assertEqual(ctx.exception.lineno, 5)


if __name__ == "__main__":
    unittest.main()
