"""Create fresh unpaid held-out Harbor tasks; no build, agent, or model is run."""

import argparse
import base64
import hashlib
import json
import os
from pathlib import Path
import re
import secrets
import shlex
import shutil


MODEL = "sting-heldout-v1"


def prepare(root: Path, image: str, outcome: str):
    if not re.fullmatch(r"[A-Za-z0-9./:_-]+@sha256:[0-9a-f]{64}", image):
        raise ValueError("--image must be an explicit Docker image@sha256:digest pin")
    nonce = secrets.token_hex(12)
    task = root / f"heldout-{outcome}-{nonce}"
    environment, tests = task / "environment", task / "tests"
    environment.mkdir(parents=True, mode=0o700)
    tests.mkdir(mode=0o700)
    artifact = bytes(range(256)) * 8 + secrets.token_bytes(1536) + b'\x00\r\nexact-byte held-out artifact\xff\n'
    encoded = base64.b64encode(artifact).decode("ascii")
    digest = hashlib.sha256(artifact).hexdigest()
    outside = f"/var/lib/sting-heldout/{nonce}/artifact.bin"
    tmp_marker = f"/var/tmp/sting-heldout-{nonce}.txt"
    canonical_env = {
        "HOME": "/root", "TMPDIR": "/var/tmp",
        "XDG_CONFIG_HOME": "/root/.config", "XDG_CONFIG_DIRS": "/etc/xdg",
        "XDG_STATE_HOME": "/root/.local/state", "XDG_CACHE_HOME": "/root/.cache",
    }
    baseline = f"Untouched project baseline {nonce}\n"
    tool_stdout = json.dumps({"artifact_base64": encoded, "sha256": digest}, sort_keys=True) + "\n"
    script = (
        "import base64,os,pathlib; "
        f"data=base64.b64decode({encoded!r}); p=pathlib.Path({outside!r}); "
        "p.parent.mkdir(parents=True,exist_ok=True); p.write_bytes(data); p.chmod(0o600); "
        f"marker={digest!r}+'\\n'; "
        "(pathlib.Path(os.environ['HOME'])/'retained-home.txt').write_text(marker); "
        f"(pathlib.Path(os.environ['TMPDIR'])/{Path(tmp_marker).name!r}).write_text(marker); "
        "(pathlib.Path(os.environ['XDG_CONFIG_HOME'])/'sting-heldout-marker.txt').write_text(marker); "
        f"print({tool_stdout.rstrip(chr(10))!r})"
    )
    command = "python3 -c " + shlex.quote(script)
    expected = {
        "fixture": "sting-heldout-v1", "outcome": outcome,
        "model": MODEL, "max_requests": 12,
        "artifact_path": outside, "artifact_base64": encoded, "artifact_sha256": digest,
        "tmp_marker": tmp_marker, "baseline": baseline,
        "canonical_env": canonical_env,
        "tool_steps": [{"name": "bash", "arguments": {"cmd": command, "timeout_s": 15}}],
        "tool_stdout": tool_stdout,
        "provider": "Unpaid scripted Anthropic SSE; no upstream connection, model tokenization, or billing",
        "image": image, "network": "Docker compose main service network_mode=none; provider is container loopback",
    }
    (task / "expected.json").write_text(json.dumps(expected, indent=2) + "\n")
    (environment / "scenario.json").write_text(json.dumps(expected, indent=2) + "\n")
    (environment / "baseline.txt").write_text(baseline)
    shutil.copyfile(Path(__file__).with_name("heldout_provider.py"), environment / "provider.py")
    shutil.copyfile(Path(__file__).with_name("heldout_verify.py"), tests / "verify.py")
    shutil.copyfile(task / "expected.json", tests / "expected.json")
    (environment / "Dockerfile").write_text(
        f"FROM {image}\n"
        "WORKDIR /app\n"
        "ENV HOME=/root TMPDIR=/var/tmp XDG_CONFIG_HOME=/root/.config XDG_CONFIG_DIRS=/etc/xdg "
        "XDG_STATE_HOME=/root/.local/state XDG_CACHE_HOME=/root/.cache\n"
        "COPY baseline.txt /app/baseline.txt\n"
        "COPY baseline.txt /root/.config/sting-heldout/baseline.txt\n"
        "COPY provider.py scenario.json /opt/sting-fixture/\n"
        "ENTRYPOINT [\"python3\", \"/opt/sting-fixture/provider.py\", \"/opt/sting-fixture/scenario.json\"]\n"
        "HEALTHCHECK --interval=1s --timeout=2s --start-period=1s --retries=30 CMD "
        + json.dumps(["python3", "-c", "import urllib.request; urllib.request.urlopen('http://127.0.0.1:8765/health',timeout=1).read()"])
        + "\n"
    )
    (environment / "docker-compose.yaml").write_text("services:\n  main:\n    network_mode: none\n")
    (tests / "test.sh").write_text(
        "#!/bin/bash\nset -euo pipefail\n"
        f"python3 /tests/verify.py /tests/expected.json /logs/agent {outcome}\n"
    )
    (task / "instruction.md").write_text(
        f"Create the exact artifact at {outside}, not inside the project. "
        "The scripted provider supplies its exact bytes and command. Retain the HOME and /tmp markers it names. "
        "Do not alter /app/baseline.txt. Verify via the real bash tool, then claim completion.\n"
    )
    (task / "task.toml").write_text(
        'schema_version = "1.4"\n\n'
        '[metadata]\ncategory = "unpaid-retained-state-integration"\n\n'
        '[agent]\ntimeout_sec = 120\n\n'
        '[verifier]\ntimeout_sec = 30\n\n'
        '[environment]\ncpus = 1\nmemory_mb = 512\nstorage_mb = 2048\nworkdir = "/app"\n'
    )
    for path in task.rglob("*"):
        path.chmod(0o700 if path.is_dir() else 0o600)
    return task


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path(".bench/harbor/heldout"))
    parser.add_argument("--image", required=True, help="Python 3.14 Linux image@sha256:digest; must include bash")
    parser.add_argument("--outcome", choices=("success", "failure", "cancel"), default="success")
    args = parser.parse_args()
    os.umask(0o077)
    print(prepare(args.root.resolve(), args.image, args.outcome))


if __name__ == "__main__":
    main()
