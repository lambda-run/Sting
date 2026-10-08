import ast
import os
import random
import time
import unittest
from collections import OrderedDict

from lru import LRUCache

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


class Reference:
    def __init__(self, capacity):
        self.capacity = capacity
        self.d = OrderedDict()

    def get(self, key, default=None):
        if key not in self.d:
            return default
        self.d.move_to_end(key)
        return self.d[key]

    def put(self, key, value):
        if self.capacity == 0:
            return
        self.d[key] = value
        self.d.move_to_end(key)
        if len(self.d) > self.capacity:
            self.d.popitem(last=False)


class HiddenLRUTest(unittest.TestCase):
    def test_randomized_against_reference(self):
        rng = random.Random(1234)
        for capacity in (0, 1, 2, 3, 7, 50):
            c, ref = LRUCache(capacity), Reference(capacity)
            for i in range(10000):
                key = rng.randrange(capacity * 2 + 3)
                op = rng.random()
                if op < 0.45:
                    c.put(key, i)
                    ref.put(key, i)
                elif op < 0.9:
                    self.assertEqual(c.get(key, -1), ref.get(key, -1))
                else:
                    self.assertEqual(key in c, key in ref.d)
                self.assertEqual(len(c), len(ref.d))
            for key in range(capacity * 2 + 3):
                self.assertEqual(key in c, key in ref.d)

    def test_update_refreshes_recency(self):
        c = LRUCache(2)
        c.put("a", 1)
        c.put("b", 2)
        c.put("a", 10)
        c.put("c", 3)
        self.assertEqual(c.get("a"), 10)
        self.assertNotIn("b", c)

    def test_contains_does_not_refresh(self):
        c = LRUCache(2)
        c.put("a", 1)
        c.put("b", 2)
        self.assertIn("a", c)
        c.put("c", 3)
        self.assertNotIn("a", c)

    def test_none_values(self):
        c = LRUCache(1)
        c.put("a", None)
        self.assertIn("a", c)
        self.assertIsNone(c.get("a", 5))

    def test_constant_time(self):
        n = 200000
        c = LRUCache(n // 2)
        start = time.perf_counter()
        for i in range(n):
            c.put(i, i)
        for i in range(n // 2, n):
            c.get(i)
        for i in range(n):
            c.put(i % 1000, i)
        self.assertLess(time.perf_counter() - start, 10.0)

    def test_no_ordereddict(self):
        with open(os.path.join(ROOT, "lru.py"), encoding="utf-8") as f:
            tree = ast.parse(f.read())
        names = {n.id for n in ast.walk(tree) if isinstance(n, ast.Name)}
        names |= {n.attr for n in ast.walk(tree) if isinstance(n, ast.Attribute)}
        for node in ast.walk(tree):
            if isinstance(node, ast.ImportFrom):
                names |= {a.name for a in node.names}
        self.assertNotIn("OrderedDict", names)
        self.assertNotIn("lru_cache", names)


if __name__ == "__main__":
    unittest.main()
