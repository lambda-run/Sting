import unittest

from cfg import ParseError, parse

SAMPLE = """\
# service configuration
[server]
host = example.org   ; production host
port: 8080
url = http://example.org/docs/#intro

[paths]
search = /usr/lib
    /opt/lib   # vendor libraries
    /home/me/lib
"""


class CfgTest(unittest.TestCase):
    def test_basic_sections(self):
        cfg = parse("[a]\nx = 1\n[b]\ny: 2\n")
        self.assertEqual(cfg, {"a": {"x": "1"}, "b": {"y": "2"}})

    def test_inline_comments(self):
        cfg = parse(SAMPLE)
        self.assertEqual(cfg["server"]["host"], "example.org")
        self.assertEqual(cfg["server"]["port"], "8080")

    def test_hash_inside_value(self):
        cfg = parse(SAMPLE)
        self.assertEqual(cfg["server"]["url"], "http://example.org/docs/#intro")

    def test_continuation_lines(self):
        cfg = parse(SAMPLE)
        self.assertEqual(cfg["paths"]["search"], "/usr/lib\n/opt/lib\n/home/me/lib")

    def test_error_line_number(self):
        with self.assertRaises(ParseError) as ctx:
            parse("[a]\nx = 1\nnot a setting\n")
        self.assertEqual(ctx.exception.lineno, 3)


if __name__ == "__main__":
    unittest.main()
