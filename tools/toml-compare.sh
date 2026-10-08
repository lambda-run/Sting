#!/bin/sh
# toml-compare.sh - byte-identity check of `sting toml` between the C and Go
# builds over every .toml file listed in toml-test's files-toml-1.1.0:
# stdout, stderr and exit status must all match.
#
# usage: tools/toml-compare.sh [C_STING [GO_STING [TOML_TEST_DIR]]]
set -u
root=$(cd "$(dirname "$0")/../../.." && pwd)
c=${1:-$root/worktrees/c/bin/sting}
go=${2:-$root/worktrees/go/bin/sting}
suite=${3:-$root/reference/shell-config/repos/toml-lang__toml-test/tests}
tmp=$(mktemp -d) || exit 2
trap 'rm -rf "$tmp"' EXIT
total=0 diff=0
while IFS= read -r f; do
	case $f in *.toml) ;; *) continue ;; esac
	total=$((total + 1))
	"$c" toml <"$suite/$f" >"$tmp/c.out" 2>"$tmp/c.err"; echo $? >>"$tmp/c.err"
	"$go" toml <"$suite/$f" >"$tmp/g.out" 2>"$tmp/g.err"; echo $? >>"$tmp/g.err"
	if ! cmp -s "$tmp/c.out" "$tmp/g.out" || ! cmp -s "$tmp/c.err" "$tmp/g.err"; then
		diff=$((diff + 1))
		echo "DIFF $f"
		echo "  c:  $(tr '\n' '|' <"$tmp/c.err")"
		echo "  go: $(tr '\n' '|' <"$tmp/g.err")"
		cmp -s "$tmp/c.out" "$tmp/g.out" || echo "  stdout differs"
	fi
done <"$suite/files-toml-1.1.0"
echo "$total files, $diff differ"
[ "$diff" -eq 0 ]
