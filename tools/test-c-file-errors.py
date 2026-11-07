#!/usr/bin/env python3
"""Fault-inject actual C reader bodies without compiling Linux-only frontends.

The generated header contains verbatim production functions, not a model/copy
of their algorithms. Portable syscall shims let macOS and Linux exercise the
same metadata/read/cleanup paths. Real opener confinement and complete Linux
applications are verified separately. No production injection hooks are added.

--source-ref HEAD --expect-regression is a negative control: read historical
functions with git show, never reset or modify the working tree. Only a compiled
fixture's expected logical regression (not a compiler/sanitizer failure) counts.
"""

import argparse
import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def function(source, name):
    pattern = r"(?m)^(?:static\s+)?(?:const\s+char\s*\*|int)\s*" + re.escape(name) + r"\([^;]*?\)\s*\{"
    match = re.search(pattern, source)
    if not match:
        raise ValueError(f"production function not found: {name}")
    depth, i, quote = 1, match.end(), None
    while i < len(source):
        char = source[i]
        if quote:
            if char == "\\":
                i += 2
                continue
            if char == quote:
                quote = None
        elif source.startswith("//", i):
            end = source.find("\n", i)
            if end < 0:
                break
            i = end
            continue
        elif source.startswith("/*", i):
            end = source.find("*/", i + 2)
            if end < 0:
                break
            i = end + 2
            continue
        elif char in ("'", '"'):
            quote = char
        elif char == "{":
            depth += 1
        elif char == "}":
            depth -= 1
            if not depth:
                return source[match.start():i + 1]
        i += 1
    raise ValueError(f"unterminated production function: {name}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source-ref", help="read function bodies from this Git ref instead of the worktree")
    parser.add_argument("--expect-regression", action="store_true")
    args = parser.parse_args()
    if args.expect_regression and not args.source_ref:
        parser.error("--expect-regression requires --source-ref")

    bodies = []
    for path, name in [("impl/c/src/sandbox_util.c", "sb_errtext"),
                       ("impl/c/src/agent.c", "read_rel"), ("impl/c/src/rt.c", "open_regular"),
                       ("impl/c/src/sandbox_build.c", "open_file_at")]:
        if args.source_ref:
            source = subprocess.run(["git", "show", f"{args.source_ref}:{path}"], cwd=ROOT,
                                    check=True, capture_output=True, text=True, encoding="utf-8").stdout
        else:
            source = (ROOT / path).read_text(encoding="utf-8")
        bodies.append(function(source, name))

    scratch = ROOT / ".deps"
    scratch.mkdir(exist_ok=True)
    compiler = shlex.split(os.environ.get("CC", "cc"))
    if not compiler:
        parser.error("CC must name a compiler")
    with tempfile.TemporaryDirectory(prefix="c-file-errors-", dir=scratch) as temporary:
        temporary = Path(temporary)
        (temporary / "extracted_file_readers.h").write_text("\n\n".join(bodies) + "\n", encoding="utf-8")
        for variant, flags in [("ordinary", []), ("asan-ubsan", ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"])]:
            binary = temporary / ("fixture-" + variant)
            command = compiler + ["-std=c17", "-D_GNU_SOURCE", "-Wall", "-Wextra", "-Werror", "-O1", "-g"] + flags
            command += ["-I", str(ROOT / "impl/c/include"), "-I", str(temporary),
                        str(ROOT / "impl/c/tests/file_error_fixture.c"), str(ROOT / "impl/c/src/base.c"), "-o", str(binary)]
            subprocess.run(command, cwd=ROOT, check=True)
            fixture = temporary / ("files with spaces-" + variant)
            fixture.mkdir(mode=0o700)
            result = subprocess.run([str(binary), str(fixture)], cwd=ROOT, capture_output=True, text=True, timeout=15)
            diagnostics = result.stdout + result.stderr
            if any(marker in diagnostics for marker in ("AddressSanitizer", "runtime error:", "LeakSanitizer")):
                raise RuntimeError(f"{variant}: sanitizer failure:\n{diagnostics}")
            if args.expect_regression:
                if result.returncode != 1 or any(marker not in diagnostics for marker in
                                               ("agent metadata failure misclassified", "commit metadata failure misclassified diagnostic",
                                                "build metadata failure misclassified diagnostic")):
                    raise RuntimeError(f"{variant}: negative control did not detect all three metadata defects:\n{diagnostics}")
                print(f"{variant}: historical {args.source_ref} rejected by all three metadata fault checks")
            else:
                if result.returncode != 0:
                    raise RuntimeError(f"{variant}: reader fixture failed ({result.returncode}):\n{diagnostics}")
                print(f"{variant}: {result.stdout.strip()}")


if __name__ == "__main__":
    main()
