#!/usr/bin/env bash
# Runs the environment conformance families that need only a sting binary
# and the pinned apk-tools clone (spec/env.md sections 3.5 and 10):
#
#   spec/vectors/env/run.sh /abs/path/to/sting [/abs/path/to/alpine__apk-tools]
#
# The apk-tools clone defaults to reference/ram-env/repos/alpine__apk-tools
# of the checkout this script lives in (run reference/ram-env/fetch.sh to get
# it). Its GPL test data is read in place, never copied into spec/.
#
#   apk-version  `sting __apk-version < test/unit/version.data` prints nothing
#                and exits 0.
#   apk-solver   for every test/solver/*.test, `sting __apk-test FILE` prints
#                exactly the lines after @EXPECT.
set -u
bin=${1:?usage: run.sh /abs/path/to/sting [/abs/path/to/alpine__apk-tools]}
here=$(cd "$(dirname "$0")" && pwd)
apk=${2:-$here/../../../reference/ram-env/repos/alpine__apk-tools}
if [[ ! -f $apk/test/unit/version.data || ! -d $apk/test/solver ]]; then
	echo "run.sh: $apk is not the pinned apk-tools clone (run reference/ram-env/fetch.sh)" >&2
	exit 2
fi
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
fails=0 runs=0

runs=$((runs + 1))
"$bin" __apk-version <"$apk/test/unit/version.data" >"$tmp/stdout" 2>"$tmp/stderr"
status=$?
if [[ $status != 0 ]] || [[ -s $tmp/stdout ]] || [[ -s $tmp/stderr ]]; then
	fails=$((fails + 1))
	echo "FAIL apk-version (status $status)"
	head -n 20 "$tmp/stdout" "$tmp/stderr" | sed 's/^/  /'
fi

for test in "$apk"/test/solver/*.test; do
	name=$(basename "$test")
	# The expected output is everything after the @EXPECT line.
	sed -n '/^@EXPECT$/,$p' "$test" | sed '1d' >"$tmp/want"
	"$bin" __apk-test "$test" >"$tmp/stdout" 2>"$tmp/stderr"
	status=$?
	runs=$((runs + 1))
	if [[ $status == 2 ]] || [[ -s $tmp/stderr ]] || ! cmp -s "$tmp/stdout" "$tmp/want"; then
		fails=$((fails + 1))
		echo "FAIL apk-solver $name (status $status)"
		diff "$tmp/want" "$tmp/stdout" | sed 's/^/  stdout /' | head -n 20
		sed 's/^/  stderr /' "$tmp/stderr" | head -n 5
	fi
done
echo "env vectors: $((runs - fails)) of $runs passed"
[[ $fails == 0 ]]
