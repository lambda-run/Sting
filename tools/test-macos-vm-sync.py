#!/usr/bin/env python3
"""Offline snapshot regression tests; no Lima instance or host mounts needed."""

import hashlib
import importlib.util
import io
import os
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile
import unittest


spec = importlib.util.spec_from_file_location("vm_sync", Path(__file__).with_name("macos-vm-sync.py"))
sync = importlib.util.module_from_spec(spec)
spec.loader.exec_module(sync)


class SnapshotTests(unittest.TestCase):
    def test_source_filter_preserves_working_files_and_symlinks(self):
        with tempfile.TemporaryDirectory(prefix="sting snapshot ") as directory:
            root = Path(directory)
            subprocess.run(["git", "init", "-q", directory], check=True)
            for name in ["tracked", "deleted", ".claude/secret", ".deps/cache"]:
                path = root / name
                path.parent.mkdir(exist_ok=True)
                path.write_text("fixture")
            subprocess.run(["git", "add", "."], cwd=root, check=True)
            (root / "deleted").unlink()
            (root / "tracked").write_text("working changes")
            (root / ".gitignore").write_text("ignored\n")
            (root / "ignored").write_text("excluded")
            (root / "space ü").write_text("untracked")
            (root / "link").symlink_to("missing-target")
            self.assertEqual(sync.source_paths(root), [".gitignore", "link", "space ü", "tracked"])

    def extract(self, root, digest):
        return subprocess.run(
            [sys.executable, "-c", sync.EXTRACT_SOURCE, str(root), digest],
            env=dict(os.environ, HOME=str(root.parent)), text=True, capture_output=True,
        )

    def archive(self, root, name="source.txt", link=None):
        root.mkdir()
        archive = root / "source.tar.gz"
        with tarfile.open(archive, "w:gz") as package:
            entry = tarfile.TarInfo(name)
            if link is None:
                entry.size = 7
                package.addfile(entry, io.BytesIO(b"fixture"))
            else:
                entry.type = tarfile.SYMTYPE
                entry.linkname = link
                package.addfile(entry)
        return hashlib.sha256(archive.read_bytes()).hexdigest()

    @unittest.skipUnless(hasattr(tarfile, "data_filter"), "guest extraction requires Python with tarfile.data_filter (3.12+)")
    def test_valid_archive_and_checksum_failure(self):
        with tempfile.TemporaryDirectory() as home:
            root = Path(home) / "sting-src-valid"
            digest = self.archive(root)
            failed = self.extract(root, "0" * 64)
            self.assertNotEqual(failed.returncode, 0)
            self.assertIn("checksum mismatch", failed.stderr)
            self.assertFalse((root / "source.txt").exists())
            self.assertTrue((root / "source.tar.gz").exists())
            result = self.extract(root, digest)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual((root / "source.txt").read_text(), "fixture")
            self.assertFalse((root / "source.tar.gz").exists())

    @unittest.skipUnless(hasattr(tarfile, "data_filter"), "guest extraction requires Python with tarfile.data_filter (3.12+)")
    def test_reject_traversal_and_external_symlink(self):
        with tempfile.TemporaryDirectory() as home:
            for index, (name, link) in enumerate([("../escaped", None), ("link", "../../escaped")]):
                root = Path(home) / f"sting-src-{index}"
                digest = self.archive(root, name, link)
                result = self.extract(root, digest)
                self.assertNotEqual(result.returncode, 0)
                self.assertFalse((Path(home) / "escaped").exists())

    def test_reject_unexpected_or_symlink_destination(self):
        with tempfile.TemporaryDirectory() as home:
            root = Path(home) / "wrong-name"
            digest = self.archive(root)
            self.assertNotEqual(self.extract(root, digest).returncode, 0)
            alias = Path(home) / "sting-src-link"
            alias.symlink_to(root, target_is_directory=True)
            self.assertNotEqual(self.extract(alias, digest).returncode, 0)
            self.assertFalse((root / "source.txt").exists())


if __name__ == "__main__":
    unittest.main()
