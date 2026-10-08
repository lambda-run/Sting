#!/bin/sh
# decode-compare.sh - byte-identity check of `sting __decode FORMAT` between
# the C and Go builds (env design, "Decoder contract"): stdout, stderr and
# exit status must match on every conformance file (zstd golden
# decompression, xz tests/files, bzip2 samples), on seed files made with the
# system tools, and on N random mutations per format (bit flips, byte
# overwrites, truncations, deletions, insertions, duplications; seeded, so
# runs are reproducible).
#
# usage: tools/decode-compare.sh [C_STING [GO_STING [N [FORMATS]]]]
#   N        mutations per format (default 1000)
#   FORMATS  space-separated subset of "gzip zstd xz bzip2" (default all)
# Differing inputs are copied to $DECODE_KEEP/diff-N.FORMAT when set.
set -u
root=$(cd "$(dirname "$0")/../../.." && pwd)
c=${1:-$root/worktrees/c/bin/sting}
go=${2:-$root/worktrees/go/bin/sting}
n=${3:-1000}
formats=${4:-gzip zstd xz bzip2}
repos=$root/reference/ram-env/repos
tmp=$(mktemp -d) || exit 2
trap 'rm -rf "$tmp"' EXIT
total=0 diff=0

# Plain inputs for the seeds: text, a binary prefix, runs, empty.
mkdir "$tmp/plain" "$tmp/seed"
head -c 40000 "$repos/bzip2/sample1.ref" >"$tmp/plain/text"
head -c 30000 /bin/sh >"$tmp/plain/bin"
awk 'BEGIN { for (i = 0; i < 3000; i++) printf "aaaaaaaaaaaaaaaa%d\n", i % 7 }' >"$tmp/plain/runs"
: >"$tmp/plain/empty"

seeds() { # FORMAT: seed files, one path per line
	case $1 in
	gzip)
		for p in text bin runs empty; do
			gzip -1 -c "$tmp/plain/$p" >"$tmp/seed/$p.1.gz"
			gzip -9 -n -c "$tmp/plain/$p" >"$tmp/seed/$p.9.gz"
		done
		cat "$tmp/seed/text.1.gz" "$tmp/seed/runs.9.gz" >"$tmp/seed/multi.gz"
		ls "$tmp"/seed/*.gz
		;;
	zstd)
		for p in text bin runs empty; do
			zstd -q -1 -c "$tmp/plain/$p" >"$tmp/seed/$p.1.zst"
			zstd -q -19 --check -c "$tmp/plain/$p" >"$tmp/seed/$p.19.zst"
		done
		cat "$tmp/seed/text.1.zst" "$tmp/seed/bin.19.zst" >"$tmp/seed/multi.zst"
		ls "$tmp"/seed/*.zst "$repos"/facebook__zstd/tests/golden-decompression/* \
			"$repos"/facebook__zstd/tests/golden-decompression-errors/*
		;;
	xz)
		for p in text bin runs empty; do
			xz -q -6 -c "$tmp/plain/$p" >"$tmp/seed/$p.xz"
		done
		xz -q --x86 --lzma2 -c "$tmp/plain/bin" >"$tmp/seed/bin.x86.xz"
		xz -q --delta=dist=4 --lzma2 --check=sha256 -c "$tmp/plain/text" >"$tmp/seed/text.delta.xz"
		xz -q --check=crc32 --block-size=8000 -c "$tmp/plain/text" >"$tmp/seed/text.blocks.xz"
		xz -q --sparc --lzma2 --check=none -c "$tmp/plain/bin" >"$tmp/seed/bin.sparc.xz"
		xz -q --powerpc --delta=dist=2 --lzma2 --check=crc64 -c "$tmp/plain/bin" >"$tmp/seed/bin.ppc.xz"
		ls "$tmp"/seed/*.xz "$repos"/tukaani-project__xz/tests/files/*
		;;
	bzip2)
		for p in text bin runs empty; do
			bzip2 -1 -c "$tmp/plain/$p" >"$tmp/seed/$p.bz2"
		done
		cat "$tmp/seed/text.bz2" "$tmp/seed/runs.bz2" >"$tmp/seed/multi.bz2"
		ls "$tmp"/seed/*.bz2 "$repos"/bzip2/sample1.bz2 "$repos"/bzip2/sample2.bz2 "$repos"/bzip2/sample3.bz2
		;;
	esac
}

# compare FORMAT FILE LABEL
compare() {
	total=$((total + 1))
	"$c" __decode "$1" <"$2" >"$tmp/c.out" 2>"$tmp/c.err"
	echo $? >>"$tmp/c.err"
	"$go" __decode "$1" <"$2" >"$tmp/g.out" 2>"$tmp/g.err"
	echo $? >>"$tmp/g.err"
	if ! cmp -s "$tmp/c.out" "$tmp/g.out" || ! cmp -s "$tmp/c.err" "$tmp/g.err"; then
		diff=$((diff + 1))
		echo "DIFF $1 $3"
		echo "  c:  $(tr '\n' '|' <"$tmp/c.err") $(wc -c <"$tmp/c.out") bytes"
		echo "  go: $(tr '\n' '|' <"$tmp/g.err") $(wc -c <"$tmp/g.out") bytes"
		[ -n "${DECODE_KEEP:-}" ] && cp "$2" "$DECODE_KEEP/diff-$diff.$1"
	fi
}

# mutate SRC DST SEED: one deterministic random mutation of SRC.
mutate() {
	python3 - "$1" "$2" "$3" <<'EOF'
import random, sys
src, dst, seed = sys.argv[1], sys.argv[2], int(sys.argv[3])
r = random.Random(seed)
d = bytearray(open(src, 'rb').read())
for _ in range(r.choice((1, 1, 1, 2, 3))):
    k = r.randrange(7)
    n = len(d)
    if n == 0:
        d += bytes(r.randrange(256) for _ in range(r.randrange(1, 8)))
    elif k == 0:  # flip one bit
        i = r.randrange(n); d[i] ^= 1 << r.randrange(8)
    elif k == 1:  # overwrite a byte
        d[r.randrange(n)] = r.randrange(256)
    elif k == 2:  # truncate
        del d[r.randrange(n):]
    elif k == 3:  # delete a range
        i = r.randrange(n); del d[i:i + r.randrange(1, 9)]
    elif k == 4:  # insert random bytes
        i = r.randrange(n + 1); d[i:i] = bytes(r.randrange(256) for _ in range(r.randrange(1, 5)))
    elif k == 5:  # duplicate a range
        i = r.randrange(n); d[i:i] = d[i:i + r.randrange(1, 17)]
    else:  # overwrite a byte near the end (checksums, trailers)
        d[max(0, n - 1 - r.randrange(min(n, 24)))] = r.randrange(256)
open(dst, 'wb').write(d)
EOF
}

for f in $formats; do
	seeds "$f" >"$tmp/list"
	while IFS= read -r s; do
		compare "$f" "$s" "$s"
	done <"$tmp/list"
	cnt=$(wc -l <"$tmp/list")
	i=0
	while [ "$i" -lt "$n" ]; do
		s=$(sed -n "$((i % cnt + 1))p" "$tmp/list")
		mutate "$s" "$tmp/m" "$i"
		compare "$f" "$tmp/m" "mutation $i of $s"
		i=$((i + 1))
	done
done
echo "$total inputs, $diff differ"
[ "$diff" -eq 0 ]
