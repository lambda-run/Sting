#!/usr/bin/env python3
"""Compare both binaries on shared Bash vectors and configuration defaults."""
import base64
import json
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent.parent
BINARIES = [ROOT / 'bin/sting-go', ROOT / 'bin/sting-c']


def run(binary, args, data=b'', env=None):
    result = subprocess.run([str(binary), *args], input=data, capture_output=True,
                            cwd=ROOT, env=env, timeout=30)
    return result.returncode, result.stdout, result.stderr


def main():
    count = 0
    for line in (ROOT / 'spec/vectors/bash/core.jsonl').read_text().splitlines():
        vector = json.loads(line)
        data = vector['src'].encode() if 'src' in vector else base64.b64decode(vector['src_base64'])
        results = [run(binary, ['ast', '--recover'], data) for binary in BINARIES]
        if results[0] != results[1]:
            raise SystemExit(f'Bash parity mismatch: {data!r}')
        expected_status = 0 if vector['ok'] else 1
        expected = {key: value for key, value in vector.items() if key not in ('src', 'src_base64')}
        if results[0][0] != expected_status or json.loads(results[0][1]) != expected:
            raise SystemExit(f'Bash contract mismatch: {data!r}')
        count += 1
    # Use an isolated configuration so developer credentials/settings cannot affect checks.
    with tempfile.TemporaryDirectory() as directory:
        env = {'HOME': directory, 'XDG_CONFIG_HOME': directory,
               'XDG_CONFIG_DIRS': directory, 'PATH': '/usr/bin:/bin'}
        results = [run(binary, ['config', 'show', '--json'], env=env)
                   for binary in BINARIES]
        if results[0] != results[1] or results[0][0] != 0:
            raise SystemExit('Default configuration parity mismatch')
    print(f'PASS: {count} shared Bash vectors and default configuration match')


if __name__ == '__main__':
    main()
