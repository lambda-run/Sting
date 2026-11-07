#!/usr/bin/env python3
"""Real C launcher/peer and packaged-provider checks, with no host credentials."""
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def run(args, env, cwd, **kw):
    result = subprocess.run(args, env=env, cwd=cwd, capture_output=True,
                            text=True, timeout=25, **kw)
    assert not any(s in result.stderr for s in ("Sanitizer", "runtime error:")), result.stderr
    return result


def digest(path):
    h = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def main():
    binary, helper = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    with tempfile.TemporaryDirectory(prefix="sting-c-auth-helper-") as temp:
        root = Path(temp)
        for name in ("home", "config", "cache", "data", "state", "runtime"):
            (root / name).mkdir(mode=0o700)
        # Allowlist, rather than inherit provider keys or foreign credential
        # homes. The launcher's forced legacy import sees only this empty HOME.
        env = {"HOME": str(root / "home"), "XDG_CONFIG_HOME": str(root / "config"),
               "XDG_CACHE_HOME": str(root / "cache"), "XDG_DATA_HOME": str(root / "data"),
               "XDG_STATE_HOME": str(root / "state"), "XDG_RUNTIME_DIR": str(root / "runtime"),
               "PATH": "/nonexistent", "LC_ALL": "C"}
        baseline = run([str(binary), "--fixture-fd-baseline"], env, root)
        assert baseline.returncode == 0 and len(baseline.stdout.strip()) == 253, baseline.stderr
        env["STING_TEST_PEER_FDS"] = baseline.stdout.strip()
        result = run([str(binary)], env, root)
        assert result.returncode == 0 and "auth_helper_fixture: ok" in result.stdout, result.stderr
        stage = root / "package with spaces"
        stage.mkdir()
        front = stage / "native launcher"
        shutil.copy2(binary, front)
        sibling = stage / "sting-auth"
        shutil.copy2(binary, sibling)
        args = ["spoofed-not-a-path", "--json", "--fixture-child", "json-ok"]
        result = run(args, env, root / "home", executable=str(front))
        assert result.returncode == 0 and json.loads(result.stdout) == {"ok": True}, result.stderr
        sibling.unlink()
        result = run(args, env, root / "home", executable=str(front))
        assert result.returncode == 1 and result.stdout == "" and "auth helper" in result.stderr, result

        # Test the actual packaged helper, including its adjacent native addon;
        # do not replace its registry with a hand-written provider subset.
        expected = run([str(helper), "providers", "--json"], env, root)
        assert expected.returncode == 0, expected.stderr
        inventory = json.loads(expected.stdout)
        real_env = dict(env, STING_AUTH_HELPER=str(helper))
        for mode in ("--json", "--exec"):
            result = run([str(front), mode, "providers", "--json"], real_env, root / "home")
            assert result.returncode == 0 and json.loads(result.stdout) == inventory, result.stderr
        shutil.copy2(helper, sibling)
        provenance = helper.parent / "sting-auth.provenance.json"
        metadata = json.loads(provenance.read_text())
        native_name = metadata["native"]["filename"]
        assert metadata["schema"] == 2 and Path(native_name).name == native_name, metadata
        shutil.copy2(helper.parent / native_name, stage / native_name)
        shutil.copy2(provenance, stage / provenance.name)
        assert digest(sibling) == metadata["executable_sha256"]
        assert digest(stage / native_name) == metadata["native"]["shipped_sha256"]
        result = run(["spoofed", "--json", "providers", "--json"], env, root / "home", executable=str(front))
        assert result.returncode == 0 and json.loads(result.stdout) == inventory, result.stderr
    print("C auth helper: real spawn/JSON/exec, private lifecycle, sibling packaging and unchanged provider inventory passed")


if __name__ == "__main__":
    main()
