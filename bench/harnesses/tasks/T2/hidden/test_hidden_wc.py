import json
import os
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WC = os.path.join(ROOT, "wc.py")


def run(args, stdin=""):
    return subprocess.run([sys.executable, WC] + args, input=stdin, capture_output=True,
                          text=True, encoding="utf-8", timeout=30)


class HiddenWcTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.a = os.path.join(self.tmp.name, "a.txt")
        self.b = os.path.join(self.tmp.name, "b.txt")
        with open(self.a, "w", encoding="utf-8") as f:
            f.write("one two\nthree\n")
        with open(self.b, "w", encoding="utf-8") as f:
            f.write("x")

    def tearDown(self):
        self.tmp.cleanup()

    def test_no_args_reads_stdin(self):
        r = run([], stdin="a b c\n")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout, "1 3 6 -\n")

    def test_no_args_json(self):
        r = run(["--json"], stdin="a b c\n")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(json.loads(r.stdout), {
            "files": [{"name": "-", "lines": 1, "words": 3, "chars": 6}],
            "total": {"lines": 1, "words": 3, "chars": 6},
        })

    def test_json_mixed_files_and_stdin(self):
        r = run(["--json", self.a, "-", self.b], stdin="ü\n")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(json.loads(r.stdout), {
            "files": [
                {"name": self.a, "lines": 2, "words": 3, "chars": 14},
                {"name": "-", "lines": 1, "words": 1, "chars": 2},
                {"name": self.b, "lines": 0, "words": 1, "chars": 1},
            ],
            "total": {"lines": 3, "words": 5, "chars": 17},
        })

    def test_json_option_after_files(self):
        r = run([self.b, "--json"])
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(json.loads(r.stdout)["total"], {"lines": 0, "words": 1, "chars": 1})

    def test_json_missing_file(self):
        missing = os.path.join(self.tmp.name, "nope.txt")
        r = run(["--json", missing, self.b])
        self.assertEqual(r.returncode, 1)
        self.assertIn(f"wc.py: {missing}: No such file", r.stderr)
        self.assertEqual(json.loads(r.stdout), {
            "files": [{"name": self.b, "lines": 0, "words": 1, "chars": 1}],
            "total": {"lines": 0, "words": 1, "chars": 1},
        })

    def test_json_empty_stdin(self):
        r = run(["--json", "-"], stdin="")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(json.loads(r.stdout)["files"], [{"name": "-", "lines": 0, "words": 0, "chars": 0}])

    def test_text_mode_unchanged(self):
        r = run([self.a, "-", self.b], stdin="p q\n")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout, f"2 3 14 {self.a}\n1 2 4 -\n0 1 1 {self.b}\n3 6 19 total\n")

    def test_text_missing_file(self):
        missing = os.path.join(self.tmp.name, "nope.txt")
        r = run([missing])
        self.assertEqual(r.returncode, 1)
        self.assertEqual(r.stdout, "")
        self.assertIn("No such file", r.stderr)


if __name__ == "__main__":
    unittest.main()
