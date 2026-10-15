#!/usr/bin/env bash
set -euo pipefail
root="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
probe="$root/.deps/proof-home"
bun_executable="${STING_BUN:-${BUN_INSTALL:-$HOME/.bun}/bin/bun}"
if [[ ! -x "$bun_executable" ]]; then
  printf '%s\n' "Actual Bun binary unavailable at $bun_executable; set STING_BUN to the Bun 1.4 executable, not a version-manager shim." >&2
  exit 1
fi
mkdir -p "$probe/config" "$probe/cache" "$probe/state" "$probe/tmp"
# Integration probes must not discover/import/print any real user's credentials.
exec env -i PATH="$PATH" LANG=C.UTF-8 HOME="$probe" \
  XDG_CONFIG_HOME="$probe/config" XDG_CACHE_HOME="$probe/cache" XDG_STATE_HOME="$probe/state" \
  TMPDIR="$probe/tmp" STING_AUTH_STORE="$probe/config/sting-auth.db" \
  STING_AUTH_HELPER="${STING_AUTH_HELPER:-$root/.deps/sting-auth}" STING_BROWSER_PORT="${STING_BROWSER_PORT:-8788}" \
  "$bun_executable" "$root/serve.mjs"
