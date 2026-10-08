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


class WcTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.a = os.path.join(self.tmp.name, "a.txt")
        with open(self.a, "w", encoding="utf-8") as f:
            f.write("one two\nthree\n")

    def tearDown(self):
        self.tmp.cleanup()

    def test_text_output(self):
        r = run([self.a])
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout, f"2 3 14 {self.a}\n")

    def test_json_single_file(self):
        r = run(["--json", self.a])
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(json.loads(r.stdout), {
            "files": [{"name": self.a, "lines": 2, "words": 3, "chars": 14}],
            "total": {"lines": 2, "words": 3, "chars": 14},
        })

    def test_dash_reads_stdin(self):
        r = run(["-"], stdin="héllo wörld\n")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(r.stdout, "1 2 12 -\n")


if __name__ == "__main__":
    unittest.main()
