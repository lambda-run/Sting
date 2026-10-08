#!/usr/bin/env bash
# Recreate the Sting reference library from manifest.tsv (idempotent).
#
#   ./reference/shell-config/fetch.sh            fetch everything missing (parallel)
#   JOBS=4 ./reference/shell-config/fetch.sh     limit parallelism (default 8)
#   ./reference/shell-config/fetch.sh --pin      print "id<TAB>pin" for every fetched item
#
# Rows with status not-found are skipped. Existing local paths are never refetched.
# Hints recognised in the `note` column (semicolon separated, anywhere in the note):
#   ref=<branch|tag>   clone that ref instead of the default branch
#   sparse=<d1,d2>     blobless sparse checkout of those directories (cone mode)
#   src=<url>          download this URL instead of canonical_url (e.g. the official
#                      markdown rendition of a JS-rendered docs page)
# Repos are pinned to the commit in the `pinned` column when the remote allows
# fetching by SHA; otherwise the ref tip is used and a warning is printed.
set -u
here=$(cd "$(dirname "$0")" && pwd)
manifest="$here/manifest.tsv"
UA='Mozilla/5.0 (X11; Linux x86_64; rv:128.0) Gecko/20100101 Firefox/128.0'
JOBS=${JOBS:-8}

hint() { # hint <key> <note>
	printf '%s\n' "$2" | tr ';' '\n' | sed -n "s/^[[:space:]]*$1=//p" | head -n1
}

fetch_repo() { # id url dest pin note
	local id=$1 url=$2 dest=$3 pin=$4 note=$5 ref sparse
	[ -d "$dest/.git" ] && { echo "skip $id"; return 0; }
	ref=$(hint ref "$note")
	sparse=$(hint sparse "$note")
	rm -rf "$dest.tmp"
	mkdir -p "$dest.tmp" && git -C "$dest.tmp" init -q && git -C "$dest.tmp" remote add origin "$url" || return 1
	local filter=()
	[ -n "$sparse" ] && filter=(--filter=blob:none)
	if [ -n "$pin" ] && git -C "$dest.tmp" fetch -q --depth 1 "${filter[@]}" origin "$pin" 2>/dev/null; then
		:
	else
		[ -n "$pin" ] && echo "warn $id: cannot fetch pinned $pin, using ${ref:-HEAD}" >&2
		git -C "$dest.tmp" fetch -q --depth 1 "${filter[@]}" origin "${ref:-HEAD}" || { echo "FAIL $id" >&2; return 1; }
	fi
	if [ -n "$sparse" ]; then
		git -C "$dest.tmp" sparse-checkout set --cone $(printf '%s' "$sparse" | tr ',' ' ') || return 1
	fi
	git -C "$dest.tmp" checkout -q FETCH_HEAD || { echo "FAIL $id checkout" >&2; return 1; }
	mv "$dest.tmp" "$dest" && echo "ok   $id $(git -C "$dest" rev-parse HEAD)"
}

fetch_paper() { # id url dest
	local id=$1 url=$2 dest=$3 pdf
	pdf=$(printf '%s' "$url" | sed 's#/abs/#/pdf/#')
	[ -s "$dest" ] && [ -s "${dest%.pdf}.txt" ] && { echo "skip $id"; return 0; }
	mkdir -p "$(dirname "$dest")"
	if [ ! -s "$dest" ]; then
		curl -fsSL -A "$UA" -o "$dest.tmp" "$pdf" && mv "$dest.tmp" "$dest" || { rm -f "$dest.tmp"; echo "FAIL $id" >&2; return 1; }
	fi
	[ -s "$dest" ] || { echo "FAIL $id" >&2; return 1; }
	pdftotext -layout "$dest" "${dest%.pdf}.txt" && echo "ok   $id"
}

fetch_doc() { # id url dest note
	local id=$1 url=$2 dest=$3 note=$4 src md=
	case $dest in *.html) md=${dest%.html}.md ;; esac
	[ -s "$dest" ] && { [ -z "$md" ] || [ -s "$md" ]; } && { echo "skip $id"; return 0; }
	src=$(hint src "$note")
	mkdir -p "$(dirname "$dest")"
	if [ ! -s "$dest" ]; then
		curl -fsSL --compressed -A "$UA" -H 'Accept: text/html,application/xhtml+xml,text/markdown;q=0.9,*/*;q=0.8' \
			-H 'Accept-Language: en' -o "$dest.tmp" "${src:-$url}" || { echo "FAIL $id" >&2; rm -f "$dest.tmp"; return 1; }
		mv "$dest.tmp" "$dest"
	fi
	if [ -n "$md" ]; then
		pandoc -f html -t gfm-raw_html --wrap=none -o "$md" "$dest" 2>/dev/null || echo "warn $id: pandoc conversion failed" >&2
	fi
	echo "ok   $id"
}

one() { # one <tsv row>
	local id kind name url path pin mentioned status note
	# Tabs are IFS whitespace (empty fields would collapse); split on US (\037) instead.
	IFS=$'\037' read -r id kind name url path pin mentioned status note <<<"$(printf '%s' "$1" | tr '\t' '\037')"
	[ "$status" = not-found ] && return 0
	[ -z "$path" ] && return 0
	case $kind in
	repo) fetch_repo "$id" "$url" "$here/${path#reference/}" "$pin" "$note" ;;
	paper) fetch_paper "$id" "$url" "$here/${path#reference/}" ;;
	doc | spec) fetch_doc "$id" "$url" "$here/${path#reference/}" "$note" ;;
	esac
}

pins() {
	tail -n +2 "$manifest" | tr '\t' '\037' | while IFS=$'\037' read -r id kind name url path pin rest; do
		[ -n "$path" ] || continue
		p="$here/${path#reference/}"
		case $kind in
		repo) [ -d "$p/.git" ] && printf '%s\t%s\n' "$id" "$(git -C "$p" rev-parse HEAD)" ;;
		*) [ -f "$p" ] && printf '%s\t%s\n' "$id" "sha256:$(sha256sum "$p" | cut -d' ' -f1)" ;;
		esac
	done
}

if [ "${1:-}" = --pin ]; then pins; exit 0; fi

export -f one hint fetch_repo fetch_paper fetch_doc
export here UA
tail -n +2 "$manifest" | tr '\n' '\0' | xargs -0 -P "$JOBS" -I{} bash -c 'one "$1"' _ {}
