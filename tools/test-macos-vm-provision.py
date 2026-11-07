#!/usr/bin/env python3
"""Offline Linux guest provisioning tests using tiny fake toolchain archives."""

import hashlib
import io
import os
from pathlib import Path
import signal
import shutil
import subprocess
import sys
import tarfile
import tempfile
import time
import unittest
import zipfile


SCRIPT = Path(__file__).with_name("macos-vm-provision.sh").resolve()


@unittest.skipUnless(sys.platform.startswith("linux"), "Linux guest provisioning is not a host macOS operation")
class ProvisionTests(unittest.TestCase):
    def setUp(self):
        for tool in ["bash", "flock", "sha256sum", "curl", "tar", "unzip"]:
            self.assertIsNotNone(shutil.which(tool), f"missing required guest tool: {tool}")
        self.temp = tempfile.TemporaryDirectory(prefix="sting provision ")
        self.addCleanup(self.temp.cleanup)
        self.base = Path(self.temp.name)
        self.root = self.base / "toolchains/go1.26.0"

    def archive(self, kind="go", complete=True, formatter_ok=True):
        archive = self.base / ("go.tgz" if kind == "go" else "bun.zip")
        if kind == "go":
            files = {
                "bin/go": "#!/bin/sh\necho 'go version go1.26.0 linux/arm64'\n",
                "bin/gofmt": "#!/bin/sh\n" + ("cat >/dev/null\n" if formatter_ok else "exit 1\n"),
            }
            if complete:
                files.update({"pkg/tool/linux_arm64/compile": "#!/bin/sh\nexit 0\n",
                              "src/runtime/runtime.go": "package runtime\n",
                              "pkg/include/textflag.h": "/* fixture */\n"})
            with tarfile.open(archive, "w:gz") as package:
                for path, text in files.items():
                    data = text.encode()
                    entry = tarfile.TarInfo("go/" + path)
                    entry.mode = 0o755 if text.startswith("#!") else 0o644
                    entry.size = len(data)
                    package.addfile(entry, io.BytesIO(data))
        else:
            with zipfile.ZipFile(archive, "w") as package:
                entry = zipfile.ZipInfo("bun-linux-aarch64/bun")
                entry.create_system = 3
                entry.external_attr = 0o100755 << 16
                package.writestr(entry, "#!/bin/sh\necho 1.4.0\n")
        return archive, hashlib.sha256(archive.read_bytes()).hexdigest()

    def command(self, archive, digest, kind="go"):
        return ["bash", "-c", 'source "$1"; install_toolchain "$2" "$3" "$4" "$5"',
                "test-provision", str(SCRIPT), kind, str(self.root), archive.as_uri(), digest]

    def install(self, archive, digest, kind="go", success=True):
        result = subprocess.run(self.command(archive, digest, kind), text=True, capture_output=True)
        self.assertEqual(result.returncode == 0, success, result.stdout + result.stderr)
        return result

    def assert_no_staging(self):
        self.assertEqual(list(self.root.parent.glob(".install-*/root")), [])

    def test_complete_go_install_and_offline_noop(self):
        archive, digest = self.archive()
        self.install(archive, digest)
        marker = self.root / ".sting-install-complete"
        self.assertEqual(marker.read_text(), f"go {digest}\n")
        stamp = marker.stat().st_mtime_ns
        archive.unlink()  # A complete validated installation must need no network.
        self.install(archive, digest)
        self.assertEqual(marker.stat().st_mtime_ns, stamp)
        self.assert_no_staging()

    def test_bun_zip_install(self):
        archive, digest = self.archive(kind="bun")
        self.root = self.root.parent / "bun-1.4.0"
        self.install(archive, digest, kind="bun")
        self.assertTrue((self.root / "bun-linux-aarch64/bun").stat().st_mode & 0o111)

    def test_missing_marker_replaces_but_preserves_previous(self):
        archive, digest = self.archive()
        self.root.mkdir(parents=True)
        (self.root / "diagnostic").write_text("preserve me")
        self.install(archive, digest)
        previous = list(self.root.parent.glob(".previous-*/tree/diagnostic"))
        self.assertEqual(len(previous), 1)
        self.assertEqual(previous[0].read_text(), "preserve me")
        self.assertFalse((self.root / "diagnostic").exists())

    def test_corrupt_download_preserves_existing_install(self):
        archive, digest = self.archive()
        self.install(archive, digest)
        marker = (self.root / ".sting-install-complete").read_bytes()
        self.install(archive, "0" * 64, success=False)
        self.assertEqual((self.root / ".sting-install-complete").read_bytes(), marker)
        self.assert_no_staging()

    def test_failed_extraction_and_retry(self):
        archive = self.base / "bad.tgz"
        archive.write_bytes(b"not an archive")
        digest = hashlib.sha256(archive.read_bytes()).hexdigest()
        self.install(archive, digest, success=False)
        self.assertFalse(self.root.exists())
        self.assert_no_staging()
        archive, digest = self.archive()
        self.install(archive, digest)

    def test_failed_download_does_not_publish(self):
        self.install(self.base / "missing.tgz", "0" * 64, success=False)
        self.assertFalse(self.root.exists())
        self.assert_no_staging()

    def test_partial_sdk_and_failed_formatter_are_not_published(self):
        for complete, formatter_ok in [(False, True), (True, False)]:
            with self.subTest(complete=complete, formatter_ok=formatter_ok):
                archive, digest = self.archive(complete=complete, formatter_ok=formatter_ok)
                self.install(archive, digest, success=False)
                self.assertFalse(self.root.exists())
                self.assert_no_staging()

    def test_marker_does_not_hide_missing_sdk_files(self):
        archive, digest = self.archive()
        self.install(archive, digest)
        (self.root / "pkg/tool/linux_arm64/compile").unlink()
        self.install(archive, digest)
        self.assertTrue((self.root / "pkg/tool/linux_arm64/compile").exists())
        self.assertEqual(len(list(self.root.parent.glob(".previous-*/tree"))), 1)

    def test_concurrent_installers_publish_only_once(self):
        archive, digest = self.archive()
        processes = [subprocess.Popen(self.command(archive, digest), stdout=subprocess.PIPE,
                                      stderr=subprocess.PIPE, text=True) for _ in range(4)]
        for process in processes:
            stdout, stderr = process.communicate(timeout=20)
            self.assertEqual(process.returncode, 0, stdout + stderr)
        self.assertEqual(list(self.root.parent.glob(".previous-*")), [])
        self.assert_no_staging()

    def test_interrupted_download_preserves_install_and_can_retry(self):
        archive, digest = self.archive()
        self.install(archive, digest)
        marker = (self.root / ".sting-install-complete").read_bytes()
        commands = self.base / "commands"
        commands.mkdir()
        ready = self.base / "download-started"
        curl = commands / "curl"
        curl.write_text('#!/bin/sh\n: > "$STING_TEST_READY"\nexec sleep 30\n')
        curl.chmod(0o755)
        process = subprocess.Popen(
            self.command(archive, "0" * 64), stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            env=dict(os.environ, PATH=str(commands) + os.pathsep + os.environ["PATH"],
                     STING_TEST_READY=str(ready)), start_new_session=True,
        )
        try:
            deadline = time.monotonic() + 5
            while not ready.exists() and process.poll() is None and time.monotonic() < deadline:
                time.sleep(0.01)
            self.assertTrue(ready.exists(), "download did not start")
            os.killpg(process.pid, signal.SIGTERM)
            process.communicate(timeout=5)
            self.assertNotEqual(process.returncode, 0)
        finally:
            if process.poll() is None:
                os.killpg(process.pid, signal.SIGKILL)
                process.communicate()
        self.assertEqual((self.root / ".sting-install-complete").read_bytes(), marker)
        self.assert_no_staging()
        self.install(archive, digest)


if __name__ == "__main__":
    unittest.main()
