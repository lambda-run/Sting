# Sting shell bootstrap (spec/shell.md). Both implementations embed this file
# verbatim and start bash with it as --rcfile (interactive and agent shells)
# or, for login sessions and --norc, as $ENV in posix mode with STING_INJECT
# set ("Startup files" in spec/shell.md).
# fd 3: commands from Sting, NUL-terminated. fd 4: state reports to Sting.
# fd 5: this file itself (/proc/self/fd/5); bash has read it whole.

exec {__sting_in}<&3 {__sting_out}>&4
exec 3<&- 4>&- 5<&-

# The user's startup files, as bash itself would read them (bash shell.c
# run_startup_files).
if [[ -n $STING_INJECT ]]; then
	# Posix mode read only this file: leave it, then do what a normal bash
	# would have done for this invocation (as kitty and Ghostty do).
	builtin set +o posix
	builtin shopt -u inherit_errexit 2>/dev/null
	if [[ -n $STING_UNEXPORT_HISTFILE ]]; then
		builtin export -n HISTFILE
	fi
	if [[ -n ${STING_ORIG_ENV+set} ]]; then
		builtin export ENV="$STING_ORIG_ENV"
	else
		builtin unset ENV
	fi
	__sting_inject=$STING_INJECT
	builtin unset STING_INJECT STING_UNEXPORT_HISTFILE STING_ORIG_ENV STING_RCFILE
	if [[ $__sting_inject == login ]]; then
		if [[ -e /etc/profile ]]; then . /etc/profile; fi
		if [[ -e ~/.bash_profile ]]; then
			. ~/.bash_profile
		elif [[ -e ~/.bash_login ]]; then
			. ~/.bash_login
		elif [[ -e ~/.profile ]]; then
			. ~/.profile
		fi
	fi
	builtin unset __sting_inject
elif [[ -z $STING_NO_USER_RC ]]; then
	__sting_rc=${STING_RCFILE:-~/.bashrc}
	builtin unset STING_RCFILE
	# bash reads --rcfile relative to the working directory; `.` would
	# search PATH first for a name without a slash.
	[[ $__sting_rc == */* ]] || __sting_rc=./$__sting_rc
	if [[ -e $__sting_rc ]]; then . "$__sting_rc"; fi
	builtin unset __sting_rc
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
