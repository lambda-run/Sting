#!/usr/bin/env python3
"""Copy an isolated source snapshot to the dev VM; never mount host paths."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import tarfile
import tempfile


ROOT = Path(__file__).resolve().parents[1]

EXTRACT_SOURCE = """
import hashlib, pathlib, sys, tarfile
root = pathlib.Path(sys.argv[1])
if root.is_symlink() or root.parent != pathlib.Path.home() or not root.name.startswith('sting-src-'):
    raise RuntimeError('unsafe snapshot destination')
archive = root / 'source.tar.gz'
if hashlib.sha256(archive.read_bytes()).hexdigest() != sys.argv[2]:
    raise RuntimeError('snapshot archive checksum mismatch')
with tarfile.open(archive, 'r:gz') as package:
    package.extractall(root, filter='data')
archive.unlink()
print(root)
"""


def source_paths(root):
    result = subprocess.run(
        ["git", "ls-files", "-z", "--cached", "--others", "--exclude-standard"],
        cwd=root, check=True, stdout=subprocess.PIPE,
    )
    paths = sorted(set(os.fsdecode(p) for p in result.stdout.split(b"\0") if p))
    return [
        p for p in paths
        if Path(p).parts[0] not in {".claude", ".git", ".deps"}
        and ((root / p).is_file() or (root / p).is_symlink())
    ]


def run(argv, env):
    return subprocess.run(argv, env=env, check=True, text=True, stdout=subprocess.PIPE).stdout.strip()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--name", default="sting-dev")
    parser.add_argument("--lima-home", type=Path, default=Path.home() / ".local/share/sting/lima")
    args = parser.parse_args()
    if not re.fullmatch(r"[a-z][a-z0-9-]*", args.name):
        parser.error("invalid VM name")
    env = dict(os.environ, LIMA_HOME=str(args.lima_home.expanduser().resolve()))
    output = ROOT / ".deps/macos-vm"
    output.mkdir(parents=True, exist_ok=True)
    directory = Path(tempfile.mkdtemp(prefix="snapshot-", dir=output))
    archive = directory / "source.tar.gz"
    paths = source_paths(ROOT)
    with tarfile.open(archive, "w:gz", dereference=False) as package:
        for name in paths:
            package.add(ROOT / name, arcname=name, recursive=False)
    digest = hashlib.sha256(archive.read_bytes()).hexdigest()
    head = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip()
    guest_dir = run([
        "limactl", "shell", "--workdir=/", args.name, "python3", "-c",
        "import tempfile,os; print(tempfile.mkdtemp(prefix='sting-src-',dir=os.path.expanduser('~')))",
    ], env)
    if not guest_dir.startswith("/home/") or "/sting-src-" not in guest_dir or "\n" in guest_dir:
        raise RuntimeError("unexpected guest snapshot directory")
    run(["limactl", "copy", str(archive), f"{args.name}:{guest_dir}/source.tar.gz"], env)
    extracted = run([
        "limactl", "shell", "--workdir=/", args.name, "python3", "-c", EXTRACT_SOURCE, guest_dir, digest,
    ], env)
    if extracted != guest_dir:
        raise RuntimeError("unexpected extraction result")
    metadata = {
        "schema": 1, "instance": args.name, "lima_home": env["LIMA_HOME"],
        "guest_source": guest_dir, "host_head": head,
        "source_archive": str(archive.relative_to(ROOT)), "sha256": digest,
        "source_file_count": len(paths), "includes_working_changes": True,
        "excluded": ["git-ignored files", ".claude", ".git", ".deps"],
        "host_mounts": [],
    }
    evidence = directory / "snapshot.json"
    evidence.write_text(json.dumps(metadata, indent=2) + "\n")
    print(json.dumps({**metadata, "evidence": str(evidence.relative_to(ROOT))}, indent=2))


if __name__ == "__main__":
    main()
