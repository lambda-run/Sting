#!/usr/bin/env python3
"""Fetch the pinned external suites required by the full C tests."""
import csv
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parent.parent
REQUIRED = {'repos/alpine__apk-tools', 'repos/facebook__zstd',
            'repos/tukaani-project__xz', 'repos/bzip2'}


def main():
    manifest = ROOT / 'reference/ram-env/manifest.tsv'
    found = set()
    with manifest.open() as stream:
        for row in csv.reader(stream, delimiter='\t'):
            if len(row) < 6 or row[4] not in REQUIRED:
                continue
            destination = ROOT / 'reference/ram-env' / row[4]
            pin = row[5]
            found.add(row[4])
            if not (destination / '.git').exists():
                destination.mkdir(parents=True, exist_ok=True)
                subprocess.run(['git', 'init', '-q', str(destination)], check=True)
                subprocess.run(['git', '-C', str(destination), 'remote', 'add',
                                'origin', row[3]], check=True)
            subprocess.run(['git', '-C', str(destination), 'fetch', '--depth=1',
                            'origin', pin], check=True)
            subprocess.run(['git', '-C', str(destination), 'checkout', '--detach',
                            pin], check=True)
    if found != REQUIRED:
        raise SystemExit(f'Missing manifest entries: {REQUIRED - found}')


if __name__ == '__main__':
    main()
