# Persistent shell protocol (normative)

Sting runs the user's commands in one long-lived bash so `cd`, variables, aliases, functions and jobs persist exactly as in a terminal. Agents get their own instances of the same shell inside their sandboxes. Both implementations embed `spec/sting.bash` verbatim.

## Process setup

| | Interactive shell (user) | Agent shell |
| --- | --- | --- |
| argv | `bash --rcfile /proc/self/fd/5 -i` | `bash --rcfile /proc/self/fd/5 -i` |
| stdin/stdout/stderr | PTY slave (controlling tty, `setsid`) | `/dev/null` / one pipe for stdout+stderr |
| env added | `STING=1`, `STING_NONCE=<16 hex>` | same plus `STING_NO_USER_RC=1`, `TERM=dumb` |
| fd 3 | read end of the command pipe | same |
| fd 4 | write end of the state pipe | same |
| fd 5 | the rcfile (read-only), closed by the rc | same |

The rcfile is the embedded `sting.bash` in a memfd (or a 0600 unlinked temp file where `memfd_create` is unavailable), passed as fd 5 and named `/proc/self/fd/5`; bash reads the whole file before the rc's first lines close fds 3, 4 and 5, so nothing leaks into user commands. This works unchanged inside RAM sandboxes, where `/proc/<sting pid>` and the host `/tmp` are unreachable. The PTY slave starts with the user's terminal modes (`tcgetattr` on Sting's stdin when it is a tty, else cooked defaults) and the current window size. `SIGWINCH` on Sting updates the PTY size with `TIOCSWINSZ`.

## Records

- **Command** (Sting → fd 3): the command text followed by one NUL byte. Text containing NUL is rejected before sending.
- **Barrier** (bash → PTY or stdout pipe): `ESC ] 6973 ; <nonce> ; <status> BEL` written after every command and once at startup. Sting strips it from the output stream; everything before it belongs to the finished command.
- **State** (bash → fd 4): `<status> US <cwd> US <PATH> US <functions> US <aliases> NUL`, where US is 0x1f and the two lists are joined by RS (0x1e). One per barrier, emitted right after it.

A command is **done** when both its barrier and its state record have arrived. Sting then emits `ShellDone{status, cwd}` and refreshes the classifier environment (functions, aliases, PATH, cwd). Bash's exit or EOF on fd 4 ends the shell; for the interactive shell it ends the Sting session (exit status = bash's).

Output bytes are forwarded as they arrive (`PTYOutput`); the barrier may be split across reads, so the scanner keeps a small tail between reads and never forwards a partial barrier prefix.

## Passthrough

While a command runs, the UI forwards every byte typed on the real terminal to the PTY master unchanged (Ctrl-C, Ctrl-Z, arrow keys, bracketed paste) and writes every PTY byte straight to the real terminal. The real terminal stays in raw mode throughout; the PTY's own line discipline gives the child normal tty semantics, so full-screen programs and job control work. Passthrough ends at the barrier.

## Agent shells

Agent tool calls send one command record and collect the merged output until the barrier, bounded by the tool's timeout and output cap (`spec/protocol.md`). On timeout the agent shell is killed (process group SIGTERM, then SIGKILL after 2 s), the result is `cancelled`, and a fresh shell replaces it.
