#!/usr/bin/env bash
# Runs every configuration case in this directory against a sting binary
# (spec/config.md "Conformance").
#
#   spec/vectors/config/run.sh /abs/path/to/sting
#
# A case is a directory with optional system.toml, user.toml, env (NAME=VALUE
# lines) and args (one argument per line, put before `config show --json`),
# and the expected stdout, stderr and status (default 0). In env and args,
# @CASE@ is the case directory (so a case can carry more configuration
# files) and, in env, @TMP@ the run's temporary directory (system files live
# in @TMP@/system, the user file in @TMP@/user). In stderr, @SYSTEM@ and @USER@ stand
# for the system and user file paths of the run and @CASE@ for the case
# directory.
set -u
bin=${1:?usage: run.sh /abs/path/to/sting}
here=$(cd "$(dirname "$0")" && pwd)
fails=0 runs=0
for dir in "$here"/*/; do
	dir=${dir%/}
	name=$(basename "$dir")
	tmp=$(mktemp -d)
	mkdir -p "$tmp/home" "$tmp/user/sting" "$tmp/system/sting"
	sys="$tmp/system/sting/config.toml" usr="$tmp/user/sting/config.toml"
	[[ -f $dir/system.toml ]] && cp "$dir/system.toml" "$sys"
	[[ -f $dir/user.toml ]] && cp "$dir/user.toml" "$usr"
	env=(HOME="$tmp/home" PATH="$PATH" XDG_CONFIG_HOME="$tmp/user" XDG_CONFIG_DIRS="$tmp/system")
	if [[ -f $dir/env ]]; then
		while IFS= read -r line; do [[ -n $line ]] && env+=("${line//@TMP@/$tmp}"); done <"$dir/env"
		env=("${env[@]//@CASE@/$dir}")
	fi
	args=()
	if [[ -f $dir/args ]]; then
		while IFS= read -r line; do args+=("${line//@CASE@/$dir}"); done <"$dir/args"
	fi
	(cd "$tmp/home" && env -i "${env[@]}" "$bin" "${args[@]}" config show --json) >"$tmp/stdout" 2>"$tmp/stderr"
	status=$?
	want_status=0
	[[ -f $dir/status ]] && want_status=$(<"$dir/status")
	: >"$tmp/want_stdout" >"$tmp/want_stderr"
	[[ -f $dir/stdout ]] && cp "$dir/stdout" "$tmp/want_stdout"
	if [[ -f $dir/stderr ]]; then
		sed -e "s|@SYSTEM@|$sys|g" -e "s|@USER@|$usr|g" -e "s|@CASE@|$dir|g" "$dir/stderr" >"$tmp/want_stderr"
	fi
	runs=$((runs + 1))
	if [[ $status != "$want_status" ]] || ! cmp -s "$tmp/stdout" "$tmp/want_stdout" || ! cmp -s "$tmp/stderr" "$tmp/want_stderr"; then
		fails=$((fails + 1))
		echo "FAIL $name (status $status, want $want_status)"
		diff "$tmp/want_stdout" "$tmp/stdout" | sed 's/^/  stdout /' | head -n 20
		diff "$tmp/want_stderr" "$tmp/stderr" | sed 's/^/  stderr /' | head -n 20
	fi
	rm -rf "$tmp"
done
echo "config vectors: $((runs - fails)) of $runs passed"
[[ $fails == 0 ]]
