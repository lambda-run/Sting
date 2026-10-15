#!/usr/bin/env bash
# Recreate the C-design reference library from manifest.tsv (idempotent).
# Usage: ./fetch.sh [-j JOBS]   (run from anywhere)
# Columns: id kind name canonical_url local_path pinned mentioned_in status note
#  repo : canonical_url = clone URL; pinned = commit sha (fetched exactly when set);
#         note keys: ref=<tag/branch> (used when pinned is empty), sparse=a,b,c (cone sparse
#         checkout with --filter=blob:none), files=... (informational).
#  paper: downloads note key fetch=<url> if present, else canonical_url -> local_path (.pdf)
#         then pdftotext -layout -> .txt. HTML (non-PDF) responses are kept as .html + pandoc .md.
#  doc/spec: downloads canonical_url -> local_path (.html) and pandoc gfm -> .md.
# Rows with empty local_path or status not-found are skipped.
set -u
cd "$(dirname "$0")"
JOBS=8
[ "${1:-}" = "-j" ] && JOBS="$2"
UA='Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/126.0 Safari/537.36'
export UA

kv() { # kv <note> <key>
  printf '%s\n' "$1" | tr ';' '\n' | sed -n "s/^ *$2=\([^ ]*\).*/\1/p" | head -n1
}
export -f kv

fetch_repo() {
  local url="$1" dir="$2" pin="$3" note="$4" ref sparse want
  ref=$(kv "$note" ref); sparse=$(kv "$note" sparse)
  if [ -d "$dir/.git" ] && git -C "$dir" rev-parse -q --verify HEAD >/dev/null 2>&1; then
    if [ -z "$pin" ] || [ "$(git -C "$dir" rev-parse HEAD)" = "$pin" ]; then
      echo "skip  $dir"; return 0
    fi
  fi
  rm -rf "$dir.tmp"; mkdir -p "$(dirname "$dir")"
  git init -q "$dir.tmp" && git -C "$dir.tmp" remote add origin "$url" || return 1
  local filt=()
  if [ -n "$sparse" ]; then
    filt=(--filter=blob:none)
    git -C "$dir.tmp" config remote.origin.promisor true
    git -C "$dir.tmp" config remote.origin.partialclonefilter blob:none
    git -C "$dir.tmp" sparse-checkout init --cone || return 1
    git -C "$dir.tmp" sparse-checkout set $(printf '%s' "$sparse" | tr ',' ' ') || return 1
  fi
  want="${pin:-${ref:-HEAD}}"
  if ! git -C "$dir.tmp" fetch -q --depth 1 "${filt[@]}" origin "$want"; then
    echo "FAIL  $dir (fetch $want)"; rm -rf "$dir.tmp"; return 1
  fi
  git -C "$dir.tmp" -c advice.detachedHead=false checkout -q FETCH_HEAD || { echo "FAIL  $dir (checkout)"; return 1; }
  rm -rf "$dir"; mv "$dir.tmp" "$dir"
  echo "ok    $dir $(git -C "$dir" rev-parse HEAD)"
}
export -f fetch_repo

download() { # download <url> <out> [ua]; succeeds only on HTTP 2xx and non-empty body
  local code
  code=$(curl -sSL --compressed --retry 2 --max-time 120 -A "${3:-$UA}" -o "$2.part" -w '%{http_code}' "$1") || code=000
  if [ "${code#2}" != "$code" ] && [ -s "$2.part" ]; then mv "$2.part" "$2"; return 0; fi
  rm -f "$2.part"; echo "FAIL  $2 (HTTP $code from $1)"; return 1
}
export -f download

to_md() { pandoc -f html -t gfm --wrap=none "$1" -o "${1%.html}.md" 2>/dev/null || true; }
export -f to_md

fetch_file() {
  local kind="$1" url="$2" out="$3" note="$4" src base ua
  src=$(kv "$note" fetch); [ -n "$src" ] || src="$url"
  ua=$(kv "$note" ua)   # e.g. ua=curl/8.5 for hosts whose bot wall only challenges browser UAs (HAL)
  base="${out%.*}"
  mkdir -p "$(dirname "$out")"
  if [ "$kind" = paper ]; then
    if [ -s "$base.pdf" ] || [ -s "$base.html" ]; then echo "skip  $out"; return 0; fi
    download "$src" "$base.dl" "$ua" || return 1
    if gzip -t "$base.dl" 2>/dev/null; then gzip -dc "$base.dl" >"$base.dl.u" && mv "$base.dl.u" "$base.dl"; fi
    if head -c 5 "$base.dl" | grep -q '%PDF'; then
      mv "$base.dl" "$base.pdf"; pdftotext -layout "$base.pdf" "$base.txt" 2>/dev/null || true
    else
      mv "$base.dl" "$base.html"; to_md "$base.html"
    fi
  else
    if [ -s "$out" ]; then echo "skip  $out"; return 0; fi
    download "$src" "$out" "$ua" || return 1
    to_md "$out"
  fi
  echo "ok    $out"
}
export -f fetch_file

one() {
  IFS=$'\x1f' read -r id kind name url path pin _m status note <<<"$(printf '%s' "$1" | tr '\t' '\037')"
  [ -n "$path" ] && [ "$status" != not-found ] || return 0
  case "$kind" in
    repo) fetch_repo "$url" "$path" "$pin" "$note" ;;
    paper|doc|spec) fetch_file "$kind" "$url" "$path" "$note" ;;
  esac
}
export -f one

tail -n +2 manifest.tsv | tr '\n' '\0' | xargs -0 -P "$JOBS" -I{} bash -c 'one "$1"' _ {}
echo "done; size: $(du -sh . | cut -f1)"
