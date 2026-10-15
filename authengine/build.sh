#!/usr/bin/env bash
set -euo pipefail
root="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
if ! command -v bun >/dev/null 2>&1; then
  printf '%s\n' 'sting-auth build requires pinned Bun 1.4.0 (https://bun.sh); ship the compiled helper with its adjacent native addon and provenance; no runtime installation is needed.' >&2
  exit 1
fi
bun install --cwd "$root" --frozen-lockfile --ignore-scripts
exec bun "$root/build.ts" "$@"
