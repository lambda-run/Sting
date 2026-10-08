import unittest

from textkit import slugify


class SlugifyTest(unittest.TestCase):
    def test_simple(self):
        self.assertEqual(slugify("Hello World"), "hello-world")

    def test_repeated_separators_collapse(self):
        self.assertEqual(slugify("a  --  b"), "a-b")
        self.assertEqual(slugify("one, two & three"), "one-two-three")

    def test_unicode_letters_kept(self):
        self.assertEqual(slugify("Café Crème"), "café-crème")
        self.assertEqual(slugify("Straße 9"), "straße-9")

    def test_custom_separator(self):
        self.assertEqual(slugify("Hello  World", sep="_"), "hello_world")


if __name__ == "__main__":
    unittest.main()
