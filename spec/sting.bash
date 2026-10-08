# Sting shell bootstrap (spec/shell.md). Both implementations embed this file
# verbatim and start: bash --rcfile <this file> -i   (interactive, on a PTY)
#                or: bash --rcfile <this file> -i   with STING_NO_TTY=1 (agents, pipes)
# fd 3: commands from Sting, NUL-terminated. fd 4: state reports to Sting.
# fd 5: this file itself (--rcfile /proc/self/fd/5); bash has read it whole.

exec {__sting_in}<&3 {__sting_out}>&4
exec 3<&- 4>&- 5<&-

if [[ -z $STING_NO_USER_RC && -r ~/.bashrc ]]; then
	. ~/.bashrc
fi
shopt -s expand_aliases
PS1= PS2=

# One report per finished command: the PTY barrier first, then the state.
__sting_report() {
	local -a __sting_f __sting_a
	local IFS=$'\036'
	mapfile -t __sting_f < <(compgen -A function)
	mapfile -t __sting_a < <(compgen -a)
	printf '\033]6973;%s;%d\007' "$STING_NONCE" "$1"
	printf '%d\037%s\037%s\037%s\037%s\0' "$1" "$PWD" "$PATH" "${__sting_f[*]}" "${__sting_a[*]}" >&"$__sting_out"
}

# Sets $? to $1, so each command sees the previous command's status.
__sting_status() { return "$1"; }

__sting_loop() {
	local __sting_cmd __sting_last=${1:-0}
	__sting_report "$__sting_last"
	while IFS= read -r -d '' -u "$__sting_in" __sting_cmd; do
		__sting_status "$__sting_last"
		eval "$__sting_cmd" {__sting_in}<&- {__sting_out}>&-
		__sting_last=$?
		__sting_report "$__sting_last"
	done
	exit 0
}

# A user `return` leaves __sting_loop early: report its status, keep serving.
__sting_main() {
	local __sting_rc=$1
	while :; do
		__sting_loop "$__sting_rc"
		__sting_rc=$?
	done
}

# Bash runs PROMPT_COMMAND before it would read a line, so the loop starts
# once this file is done, and again after an interrupt: SIGINT in an
# interactive shell unwinds every function, loop and sourced file back to
# the top level (bash sig.c throw_to_top_level), which then reports $?=130.
PROMPT_COMMAND='__sting_main "$?"'
