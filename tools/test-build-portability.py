#!/usr/bin/env python3
"""Exercise the root auth producer using Make, without a real auth toolchain."""

import os
import json
import platform
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
PACKAGE = (
    "sting-auth",
    {
        ("Darwin", "arm64"): "pi_natives.darwin-arm64.node",
        ("Linux", "aarch64"): "pi_natives.linux-arm64.node",
        ("Linux", "x86_64"): "pi_natives.linux-x64-baseline.node",
    }[(platform.system(), platform.machine())],
    "sting-auth.provenance.json",
)


class AuthProducerTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="sting build ")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        shutil.copyfile(ROOT / "Makefile", self.root / "Makefile")
        auth = self.root / "authengine"
        auth.mkdir()
        shutil.copyfile(ROOT / "authengine/platform.mk", auth / "platform.mk")
        (auth / "bun.lock").write_text("fixture\n")
        build = auth / "build.sh"
        build.write_text(
            '#!/bin/sh\nset -eu\n'
            'printf "build\\n" >> invocations\n'
            'mkdir -p bin\n'
            + "".join(f'touch "bin/{name}"\n' for name in PACKAGE)
        )
        build.chmod(0o755)

    def make(self, *targets):
        subprocess.run(
            [os.environ.get("MAKE", "make"), "-j8", *targets],
            cwd=self.root,
            check=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )

    def builds(self):
        return (self.root / "invocations").read_text().splitlines()

    def test_initial_build_and_unchanged_package(self):
        self.make("auth-helper")
        self.make("auth-helper")
        self.assertEqual(self.builds(), ["build"])
        for name in PACKAGE:
            self.assertTrue((self.root / "bin" / name).is_file())

    def test_missing_package_member_rebuilds(self):
        self.make("auth-helper")
        for name in PACKAGE:
            (self.root / "bin" / name).unlink()
            self.make("auth-helper")
            self.assertTrue((self.root / "bin" / name).is_file())
        self.assertEqual(len(self.builds()), 4)

    def test_source_newer_than_any_member_rebuilds(self):
        self.make("auth-helper")
        source = self.root / "authengine" / "bun.lock"
        for name in PACKAGE:
            # Age one output rather than relying on clock resolution or sleeps.
            output = self.root / "bin" / name
            old = source.stat().st_mtime - 10
            os.utime(output, (old, old))
            self.make("auth-helper")
        self.assertEqual(len(self.builds()), 4)

    def test_parallel_consumers_share_one_producer(self):
        with (self.root / "Makefile").open("a") as makefile:
            makefile.write("\nconsumer-a consumer-b: auth-helper\n\t@true\n")
        self.make("consumer-a", "consumer-b")
        self.assertEqual(self.builds(), ["build"])


class FormatterFailureTest(unittest.TestCase):
    def test_formatter_must_run_successfully(self):
        with tempfile.TemporaryDirectory(prefix="sting formatter ") as directory:
            root = Path(directory)
            focused = root / "impl/go"
            focused.mkdir(parents=True)
            (root / "authengine").mkdir()
            shutil.copyfile(ROOT / "impl/go/Makefile", focused / "Makefile")
            shutil.copyfile(ROOT / "authengine/platform.mk", root / "authengine/platform.mk")
            for formatter, expected in [("true", 0), ("false", 2), ("sting-missing-gofmt", 2)]:
                with self.subTest(formatter=formatter):
                    result = subprocess.run(
                        [os.environ.get("MAKE", "make"), "fmt", "GO=true", f"GOFMT={formatter}"],
                        cwd=focused, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                    )
                    self.assertEqual(result.returncode, expected, result.stderr)


class OpenSSLConfigurationTest(unittest.TestCase):
    def test_prefix_change_rebuilds_but_unchanged_prefix_is_noop(self):
        with tempfile.TemporaryDirectory(prefix="sting crypto build ") as directory:
            root = Path(directory)
            focused = root / "impl/c"
            focused.mkdir(parents=True)
            (root / "authengine").mkdir()
            shutil.copyfile(ROOT / "impl/c/Makefile", focused / "Makefile")
            shutil.copyfile(ROOT / "authengine/platform.mk", root / "authengine/platform.mk")
            for name in ["tests/test_tls.c", "src/tls.c", "src/base.c", "src/openssl_platform.h"]:
                path = focused / name
                path.parent.mkdir(exist_ok=True)
                path.write_text("fixture\n")
            compiler = focused / "fakecc.py"
            compiler.write_text(
                "#!/usr/bin/env python3\nimport json, pathlib, sys\n"
                "with open('compiles.jsonl', 'a') as f: f.write(json.dumps(sys.argv[1:])+'\\n')\n"
                "pathlib.Path(sys.argv[sys.argv.index('-o')+1]).write_text('fixture binary')\n"
            )
            compiler.chmod(0o755)
            target = "build/platform-tests/test_tls"
            for prefix, count in [("OpenSSL one", 1), ("OpenSSL one", 1), ("OpenSSL two", 2), ("OpenSSL two", 2)]:
                value = str(root / prefix)
                result = subprocess.run(
                    [os.environ.get("MAKE", "make"), target, "AUTH_HOST_OS=Darwin", "CC=./fakecc.py", f"OPENSSL_PREFIX={value}"],
                    cwd=focused, text=True, capture_output=True,
                )
                self.assertEqual(result.returncode, 0, result.stderr)
                compiles = [json.loads(line) for line in (focused / "compiles.jsonl").read_text().splitlines()]
                self.assertEqual(len(compiles), count)
                self.assertIn(f"-I{value}/include", compiles[-1])
                self.assertIn(f'-DST_OPENSSL_PREFIX="{value}"', compiles[-1])


if __name__ == "__main__":
    unittest.main()
