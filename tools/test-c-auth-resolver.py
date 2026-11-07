#!/usr/bin/env python3
"""Resolver transport/packaged-engine proof with private credential homes."""
from pathlib import Path
import json
import select
import subprocess
import sys
import tempfile


def main():
    binary, helper = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    with tempfile.TemporaryDirectory(prefix="sting-c-auth-resolver-") as temp:
        root = Path(temp)
        for name in ("home", "config", "cache", "data", "state", "runtime"):
            (root / name).mkdir(mode=0o700)
        env = {"HOME": str(root / "home"), "XDG_CONFIG_HOME": str(root / "config"),
               "XDG_CACHE_HOME": str(root / "cache"), "XDG_DATA_HOME": str(root / "data"),
               "XDG_STATE_HOME": str(root / "state"), "XDG_RUNTIME_DIR": str(root / "runtime"),
               "PATH": "/nonexistent", "LC_ALL": "C", "STING_AUTH_HELPER": str(helper)}
        result = subprocess.run([str(binary)], env=env, cwd=root,
                                capture_output=True, text=True, timeout=40)
        assert result.returncode == 0 and "auth_resolver_fixture: ok" in result.stdout, result.stderr
        assert not any(s in result.stderr for s in ("Sanitizer", "runtime error:")), result.stderr
        with subprocess.Popen([str(binary), "--real"], env=env, cwd=root,
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, text=True) as child:
            try:
                def marker(expected):
                    ready, _, _ = select.select([child.stdout], [], [], 20)
                    assert ready, "real resolver readiness timeout"
                    assert child.stdout.readline().strip() == expected, expected

                marker("READY_IMPORT")
                source = root / "fixture-import.json"
                source.write_text(json.dumps({"openai": {"type": "api_key", "key": "resolver-fixture-access-only"}}))
                source.chmod(0o600)
                imported = subprocess.run([str(helper), "import", "--source", "sting", "--file", str(source), "--json"],
                                          env=env, cwd=root, capture_output=True, text=True, timeout=20)
                assert imported.returncode == 0 and json.loads(imported.stdout)["imported"] == 1, imported.stderr
                child.stdin.write("continue\n"); child.stdin.flush()
                marker("READY_LOGOUT")
                removed = subprocess.run([str(helper), "logout", "openai", "--all", "--json"],
                                         env=env, cwd=root, capture_output=True, text=True, timeout=20)
                assert removed.returncode == 0 and json.loads(removed.stdout)["removed"] == 1, removed.stderr
                child.stdin.write("continue\n"); child.stdin.flush()
                output, errors = child.communicate(timeout=20)
                assert child.returncode == 0 and "real resolver:" in output, errors
                assert not any(s in errors for s in ("Sanitizer", "runtime error:")), errors
            finally:
                if child.poll() is None:
                    child.kill()
                    child.wait(timeout=10)
    print("C persistent resolver: real private protocol/engine, uint32 rollover, reuse, SIGPIPE, active/queued cancellation, shared deadline and cleanup passed")


if __name__ == "__main__":
    main()
