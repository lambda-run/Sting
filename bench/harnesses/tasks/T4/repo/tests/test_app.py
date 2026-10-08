import datetime
import io
import unittest
from contextlib import redirect_stdout

import app
from app import billing, cli, report


class AppTest(unittest.TestCase):
    def test_dates_module(self):
        from app.dates import parse_iso_date
        self.assertEqual(parse_iso_date("2024-02-29"), datetime.date(2024, 2, 29))
        with self.assertRaises(ValueError):
            parse_iso_date("2024/02/29")

    def test_util_no_longer_has_parse_date(self):
        from app import util
        self.assertFalse(hasattr(util, "parse_date"))

    def test_package_exports(self):
        self.assertIs(app.parse_date, app.parse_iso_date)

    def test_report(self):
        self.assertEqual(report.days_between("2024-01-01", "2024-03-01"), 60)
        self.assertEqual(report.weekly_pages(["2024-01-03", "2024-01-01", "2024-01-02"], 2),
                         [["2024-01-01", "2024-01-02"], ["2024-01-03"]])

    def test_billing(self):
        self.assertEqual(billing.invoice_line("Tea", 1250, "2024-05-06"), "Tea: 12.50 due 2024-05-06 (Monday)")
        self.assertTrue(billing.overdue("2024-05-06", "2024-05-07"))

    def test_cli(self):
        buf = io.StringIO()
        with redirect_stdout(buf):
            self.assertEqual(cli.main(["2024-05-06", "2024-05-07"]), 0)
        self.assertEqual(buf.getvalue(), "Monday Tuesday\n")


if __name__ == "__main__":
    unittest.main()
