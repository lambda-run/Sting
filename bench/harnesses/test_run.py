import argparse
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

import run as driver


class DeploymentAccountingTests(unittest.TestCase):
    def fixture(self, root):
        values = {
            "memory.current": "100\n", "memory.peak": "160\n",
            "memory.swap.current": "0\n", "memory.swap.peak": "0\n",
            "memory.events": "low 0\nhigh 0\nmax 0\noom 2\noom_kill 1\n",
            "cpu.stat": "usage_usec 900\nuser_usec 600\nsystem_usec 300\nnr_throttled 2\nthrottled_usec 8\n",
        }
        for name, value in values.items():
            (root / name).write_text(value)

    def test_one_ancestor_not_sum_of_independent_child_peaks(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            self.fixture(root)
            for name, peak in (("sting-1.scope", 100), ("sting-2.scope", 150)):
                child = root / name
                child.mkdir()
                (child / "memory.peak").write_text(str(peak))
            accountant = driver.CgroupAccountant("/exclusive.slice")
            accountant.directory = root
            accountant.sample()
            result = accountant.result()
            self.assertEqual(result["deployment_memory_peak_bytes"], 160)
            self.assertEqual(result["cgroup_scope_memory_peak_bytes"], 160)
            self.assertEqual(result["deployment_cpu_usage_usec"], 900)
            self.assertEqual(result["deployment_memory_events_oom_kill"], 1)
            self.assertIsNone(result["cgroup_leaf_memory_peak_bytes"])
            (root / "memory.current").write_text("40\n")
            accountant.sample()
            self.assertEqual(accountant.result()["deployment_memory_current_peak_observed_bytes"], 100)
            self.assertEqual(accountant.result()["deployment_memory_current_bytes"], 40)

    def test_missing_kernel_peak_is_null_not_sampled_substitute(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            self.fixture(root)
            (root / "memory.peak").unlink()
            accountant = driver.CgroupAccountant("/exclusive.slice")
            accountant.directory = root
            accountant.sample()
            result = accountant.result()
            self.assertIsNone(result["deployment_memory_peak_bytes"])
            self.assertEqual(result["deployment_memory_current_peak_observed_bytes"], 100)
            self.assertTrue(any("memory.peak unavailable" in note for note in result["cgroup_scope_notes"]))

    def test_missing_required_counter_is_accounting_failure(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            self.fixture(root)
            (root / "cpu.stat").unlink()
            accountant = driver.CgroupAccountant("/exclusive.slice")
            accountant.directory = root
            accountant.sample()
            self.assertIn("required deployment counters unavailable", accountant.result()["cgroup_accounting_reason"])

    def test_escaped_descendant_invalidates_ancestry(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            self.fixture(root)
            accountant = driver.CgroupAccountant("/exclusive.slice")
            accountant.directory = root
            accountant.root = 10
            with patch.object(driver, "proc_tree", return_value={10, 11}), patch.object(
                    driver, "pid_cgroup", side_effect=lambda pid: {10: "/exclusive.slice/worker.scope", 11: "/app.slice/sting-11.scope"}[pid]):
                accountant.sample()
            self.assertFalse(accountant.result()["deployment_ancestry_verified"])
            self.assertIn("escaped", accountant.result()["cgroup_accounting_reason"])

    def test_observational_mode_has_no_deployment_totals(self):
        result = driver.partial_accounting("no exclusive ancestor")
        self.assertEqual(result["cgroup_accounting_reason"], "no exclusive ancestor")
        for field in driver.CGROUP_FIELDS:
            self.assertIsNone(result[field])
        for field in driver.DEPLOYMENT_COUNTERS:
            self.assertIsNone(result["deployment_" + field])

    def test_environment_does_not_inherit_provider_credentials_or_routes(self):
        with patch.dict(driver.os.environ, {"HOME": "/home/example", "ANTHROPIC_API_KEY": "secret",
                                          "OPENAI_API_KEY": "secret", "STING_BENCH_SLICE": "app.slice"}, clear=True):
            self.assertEqual(driver.manager_env(), {"HOME": "/home/example", "PATH": "/usr/bin:/bin", "LANG": "C.UTF-8"})

    def test_limits_must_be_finite_positive_numbers(self):
        for value in ("0", "-1"):
            with self.assertRaises(argparse.ArgumentTypeError):
                driver.positive_int(value)
        self.assertEqual(driver.positive_int("100"), 100)

    def test_missing_cpu_delegation_fails_before_creating_case_slice(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            manager = root / "manager"
            manager.mkdir()
            (manager / "cgroup.controllers").write_text("memory pids\n")
            response = driver.subprocess.CompletedProcess([], 0, stdout="/manager\n", stderr="")
            deployment = driver.Deployment()
            with patch.object(driver, "CGROUP_ROOT", root), patch.object(driver, "systemctl", return_value=response) as call:
                with self.assertRaisesRegex(RuntimeError, r"required controllers are not delegated.*cpu.*enable \+cpu parent-first.*cgroup.subtree_control"):
                    deployment.start()
                deployment.close()
                call.assert_called_once_with("show", "--property=ControlGroup", "--value", "--", "-.slice")
            self.assertFalse(deployment.started)

    def test_cpu_quota_is_really_enforced_in_owned_case_cgroup(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "cpu.max").write_text("max 100000\n")
            self.assertEqual(driver.enforce_cpu_quota(root, 400), (400000, 100000, "owned-cgroupfs"))
            self.assertEqual((root / "cpu.max").read_text(), "400000 100000\n")

    def test_enforced_systemd_cpu_quota_does_not_need_direct_write(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "cpu.max").write_text("400000 100000\n")
            with patch.object(driver.os, "write") as write:
                self.assertEqual(driver.enforce_cpu_quota(root, 400), (400000, 100000, "systemd"))
                write.assert_not_called()

    def test_unowned_cpu_control_is_never_written(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "cpu.max").write_text("max 100000\n")
            wrong_owner = SimpleNamespace(st_uid=driver.os.geteuid() + 1)
            with patch.object(driver.os, "fstat", return_value=wrong_owner), patch.object(driver.os, "write") as write:
                with self.assertRaisesRegex(RuntimeError, "cpu.max is not owned"):
                    driver.enforce_cpu_quota(root, 400)
                write.assert_not_called()
            self.assertEqual((root / "cpu.max").read_text(), "max 100000\n")

    def test_limit_loss_is_retained_even_if_later_restored(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            self.fixture(root)
            (root / "cpu.max").write_text("400000 100000\n")
            accountant = driver.CgroupAccountant("/exclusive.slice", {"cpu.max": "400000 100000"})
            accountant.directory = root
            accountant.sample()
            self.assertTrue(accountant.result()["deployment_limits_verified"])
            (root / "cpu.max").write_text("max 100000\n")
            accountant.sample()
            (root / "cpu.max").write_text("400000 100000\n")
            accountant.sample()
            result = accountant.result()
            self.assertFalse(result["deployment_limits_verified"])
            self.assertEqual(result["deployment_limit_failures"]["cpu.max"]["actual"], "max 100000")
            self.assertIn("limits changed", result["cgroup_accounting_reason"])


if __name__ == "__main__":
    unittest.main()
