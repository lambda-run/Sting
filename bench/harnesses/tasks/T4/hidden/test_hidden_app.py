import ast
import datetime
import io
import os
import unittest
from contextlib import redirect_stderr, redirect_stdout

import app
from app import billing, cli, dates, report, util

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def source_tree(module):
    with open(os.path.join(ROOT, "app", module + ".py"), encoding="utf-8") as f:
        return ast.parse(f.read())


def identifiers(tree):
    names = set()
    for node in ast.walk(tree):
        if isinstance(node, ast.Name):
            names.add(node.id)
        elif isinstance(node, ast.Attribute):
            names.add(node.attr)
        elif isinstance(node, (ast.ImportFrom, ast.Import)):
            for alias in node.names:
                names.add(alias.name.split(".")[-1])
                if alias.asname:
                    names.add(alias.asname)
        elif isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef)):
            names.add(node.name)
    return names


def imports_dates(tree):
    for node in ast.walk(tree):
        if isinstance(node, ast.ImportFrom):
            mod = node.module or ""
            if mod in ("app.dates", "dates") and any(a.name == "parse_iso_date" for a in node.names):
                return True
            if mod in ("app", "") and any(a.name == "dates" for a in node.names):
                return True
        if isinstance(node, ast.Import) and any(a.name == "app.dates" for a in node.names):
            return True
    return False


class HiddenRefactorTest(unittest.TestCase):
    def test_call_sites_use_dates_module(self):
        for module in ("report", "billing", "cli"):
            tree = source_tree(module)
            names = identifiers(tree)
            self.assertTrue(imports_dates(tree), f"app/{module}.py does not import from app.dates")
            self.assertIn("parse_iso_date", names, module)
            self.assertNotIn("parse_date", names, f"app/{module}.py still uses parse_date")

    def test_util_does_not_define_or_import(self):
        names = identifiers(source_tree("util"))
        self.assertNotIn("parse_date", names)
        self.assertNotIn("parse_iso_date", names)
        self.assertFalse(hasattr(util, "parse_date"))
        self.assertFalse(hasattr(util, "parse_iso_date"))

    def test_dates_defines_function(self):
        tree = source_tree("dates")
        defs = [n.name for n in tree.body if isinstance(n, ast.FunctionDef)]
        self.assertIn("parse_iso_date", defs)
        self.assertEqual(dates.parse_iso_date.__module__, "app.dates")

    def test_package_exports(self):
        self.assertIs(app.parse_iso_date, dates.parse_iso_date)
        self.assertIs(app.parse_date, dates.parse_iso_date)
        self.assertIn("parse_iso_date", app.__all__)
        self.assertIn("parse_date", app.__all__)
        self.assertIn("chunked", app.__all__)
        self.assertIn("money", app.__all__)

    def test_behaviour_preserved(self):
        p = dates.parse_iso_date
        self.assertEqual(p("  1999-12-31\n"), datetime.date(1999, 12, 31))
        for bad in ("1999-12-3", "99-12-31", "1999-13-01", "1999-02-30", "abcd-ef-gh", "", "1999-12-31-01"):
            with self.assertRaises(ValueError, msg=bad):
                p(bad)

    def test_other_helpers_untouched(self):
        self.assertEqual(util.chunked([1, 2, 3], 2), [[1, 2], [3]])
        self.assertEqual(util.money(-5), "-0.05")
        self.assertEqual(app.money(123456), "1234.56")

    def test_call_sites_behaviour(self):
        self.assertEqual(report.days_between("2023-12-31", "2024-01-01"), 1)
        self.assertFalse(billing.overdue("2024-05-06", "2024-05-06"))
        err = io.StringIO()
        with redirect_stdout(io.StringIO()), redirect_stderr(err):
            self.assertEqual(cli.main(["2024-05-06", "nope"]), 2)
        self.assertIn("error:", err.getvalue())


if __name__ == "__main__":
    unittest.main()
