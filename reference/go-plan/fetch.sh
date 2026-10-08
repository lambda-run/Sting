#!/usr/bin/env bash
# Recreate the Go-plan reference library from manifest.tsv (idempotent).
#
#   ./fetch.sh            fetch everything missing, then refresh pinned/status columns
#   JOBS=16 ./fetch.sh    parallelism (default 12)
#   REPIN=1 ./fetch.sh    ignore recorded commit SHAs and take the ref/HEAD tip
#
# Manifest note keys understood here:
#   ref=<branch|tag>        clone that ref instead of the default branch
#   sparse=<dir,dir,...>    blob:none partial clone + cone sparse-checkout of those dirs
#   dl=<url>                download URL when it differs from canonical_url
#   fallback=<path>         library file standing in when the URL refuses download (row becomes partial)
#   partial=<reason>        file downloads but is incomplete (e.g. JS-rendered shell); row stays partial
# Existing paths are skipped; clones are pinned to the recorded SHA when one is present.
set -u
ROOT="$(cd "$(dirname "$0")" && pwd)"
MANIFEST="$ROOT/manifest.tsv"
RESULTS="$ROOT/.fetch-results.tsv"
UA='Mozilla/5.0 (X11; Linux x86_64) sting-reference-fetch'

note_key() { # note key
  printf '%s\n' "$1" | tr ';' '\n' | sed -n "s/^ *$2=\(.*\)$/\1/p" | head -n1 | sed 's/ *$//; s/ .*//'
}

fetch_repo() { # id url local pinned note
  local id=$1 url=$2 dest="$ROOT/$3" pin=$4 note=$5 ref sparse status=ok
  ref=$(note_key "$note" ref); sparse=$(note_key "$note" sparse)
  [ -n "${REPIN:-}" ] && pin=
  if [ ! -d "$dest/.git" ]; then
    rm -rf "$dest"; mkdir -p "$(dirname "$dest")"
    local args=(--depth 1 --single-branch --no-tags)
    [ -n "$ref" ] && args+=(--branch "$ref")
    [ -n "$sparse" ] && args+=(--filter=blob:none --sparse)
    if ! GIT_TERMINAL_PROMPT=0 git clone -q "${args[@]}" "$url" "$dest" 2>"$dest.err"; then
      rm -rf "$dest"; echo "$id	-	failed	clone: $(tr '\n' ' ' <"$dest.err" | cut -c1-200)"; rm -f "$dest.err"; return
    fi
    rm -f "$dest.err"
    if [ -n "$sparse" ]; then
      git -C "$dest" sparse-checkout set --cone $(printf '%s' "$sparse" | tr ',' ' ') || status=failed
    fi
    if [ -n "$pin" ] && [ "$(git -C "$dest" rev-parse HEAD)" != "$pin" ]; then
      if git -C "$dest" fetch -q --depth 1 origin "$pin" 2>/dev/null && git -C "$dest" checkout -q --detach "$pin"; then :; else
        echo "$id	$(git -C "$dest" rev-parse HEAD)	partial	recorded pin $pin not fetchable; kept tip"; return
      fi
    fi
  fi
  [ -n "$sparse" ] && [ "$status" = ok ] && status=partial
  echo "$id	$(git -C "$dest" rev-parse HEAD)	$status	"
}

fetch_file() { # id kind url local note
  local id=$1 kind=$2 url=$3 dest="$ROOT/$4" note=$5 dl
  dl=$(note_key "$note" dl); [ -n "$dl" ] || dl=$url
  mkdir -p "$(dirname "$dest")"
  if [ ! -s "$dest" ]; then
    if ! curl -fsSL --retry 3 --max-time 180 -A "$UA" -o "$dest.part" "$dl" 2>"$dest.err"; then
      local why fb; why=$(tr '\n' ' ' <"$dest.err"); rm -f "$dest.part" "$dest.err"
      fb=$(note_key "$note" fallback)
      if [ -n "$fb" ] && [ -s "$ROOT/$fb" ]; then
        echo "$id	sha256:$(sha256sum "$ROOT/$fb" | cut -d' ' -f1)	partial	"; return
      fi
      echo "$id	-	failed	download failed ($why): $dl"; return
    fi
    rm -f "$dest.err"
    mv "$dest.part" "$dest"
  fi
  case "$dest" in
    *.pdf)
      if [ "$(head -c 4 "$dest")" != "%PDF" ]; then rm -f "$dest"; echo "$id	-	failed	not a PDF: $dl"; return; fi
      [ -s "${dest%.pdf}.txt" ] || pdftotext -layout "$dest" "${dest%.pdf}.txt" ;;
    *.html)
      local out="${dest%.html}.md"; [ "$kind" = paper ] && out="${dest%.html}.txt"
      [ -s "$out" ] || pandoc -f html -t gfm --wrap=none "$dest" -o "$out" 2>/dev/null || pandoc -f html -t plain "$dest" -o "$out" ;;
  esac
  local st=ok; [ -n "$(note_key "$note" partial)" ] && st=partial
  echo "$id	sha256:$(sha256sum "$dest" | cut -d' ' -f1)	$st	"
}

one() { # one manifest row (tab-separated) on $1; tabs mapped to \x1f so empty fields survive read
  IFS=$'\x1f' read -r id kind name url local pin mention status note <<<"${1//$'\t'/$'\x1f'}"
  [ -z "$local" ] && { echo "$id	-	$status	"; return; }
  case "$kind" in
    repo) fetch_repo "$id" "$url" "$local" "$pin" "$note" ;;
    *) fetch_file "$id" "$kind" "$url" "$local" "$note" ;;
  esac
}

if [ "${1:-}" = --one ]; then one "$2"; exit 0; fi

export ROOT UA REPIN
export -f note_key fetch_repo fetch_file one
# repos sharing a local_path are fetched once (first row), then every row is re-stamped
tail -n +2 "$MANIFEST" | awk -F'\t' '!seen[$5]++ || $5==""' |
  tr '\n' '\0' | xargs -0 -P "${JOBS:-12}" -I{} bash -c 'one "$1"' _ {} >"$RESULTS"
# rows that shared a path get the same result
python3 - "$MANIFEST" "$RESULTS" <<'PY'
import sys
man, res = sys.argv[1], sys.argv[2]
lines = open(man).read().splitlines()
hdr, rows = lines[0], [l.split('\t') for l in lines[1:]]
r = {}
for l in open(res).read().splitlines():
    p = l.split('\t')
    r[p[0]] = p
bypath = {}
for row in rows:
    if row[0] in r and row[4]:
        bypath.setdefault(row[4], r[row[0]])
for row in rows:
    got = r.get(row[0]) or bypath.get(row[4])
    if not got: continue
    _, pin, status, why = (got + ['', '', '', ''])[:4]
    if pin != '-': row[5] = pin
    row[7] = status
    if why and why not in row[8]:
        row[8] = (row[8] + '; ' if row[8] else '') + why
open(man, 'w').write('\n'.join([hdr] + ['\t'.join(x) for x in rows]) + '\n')
from collections import Counter
print(Counter((x[1], x[7]) for x in rows))
PY
rm -f "$RESULTS"
du -sh "$ROOT"
