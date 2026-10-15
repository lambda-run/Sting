#!/usr/bin/env bash
set -euo pipefail
if (( $# > 1 )); then
  printf '%s\n' 'Usage: authengine/install.sh [BIN_DIRECTORY]' >&2
  exit 2
fi
root="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
prefix="${1:-${HOME}/.local/bin}"
mkdir -p -- "$prefix"
exec "$root/build.sh" --output "$prefix/sting-auth"
