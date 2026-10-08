import unittest

from textkit import slugify


class HiddenSlugifyTest(unittest.TestCase):
    def test_leading_trailing(self):
        self.assertEqual(slugify("  --Hello--  "), "hello")
        self.assertEqual(slugify("...dots..."), "dots")

    def test_no_alnum(self):
        self.assertEqual(slugify("!!! ---"), "")
        self.assertEqual(slugify(""), "")

    def test_unicode_scripts(self):
        self.assertEqual(slugify("Привет, мир!"), "привет-мир")
        self.assertEqual(slugify("Ünïcödé--Tëst"), "ünïcödé-tëst")

    def test_max_len_word_boundary(self):
        self.assertEqual(slugify("hello wonderful world", max_len=12), "hello")
        self.assertEqual(slugify("hello wonderful world", max_len=15), "hello-wonderful")
        self.assertEqual(slugify("hello wonderful world", max_len=16), "hello-wonderful")
        self.assertEqual(slugify("hello wonderful world", max_len=21), "hello-wonderful-world")
        self.assertEqual(slugify("hello wonderful world", max_len=100), "hello-wonderful-world")

    def test_max_len_long_first_word(self):
        self.assertEqual(slugify("supercalifragilistic word", max_len=5), "super")

    def test_max_len_with_separator_runs(self):
        self.assertEqual(slugify("ab -- cd -- ef", max_len=6), "ab-cd")
        self.assertEqual(slugify("ab -- cd -- ef", sep="_", max_len=7), "ab_cd")


if __name__ == "__main__":
    unittest.main()
