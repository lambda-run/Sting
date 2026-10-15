# Persistent shell protocol (normative)

Sting runs the user's commands in one long-lived bash so `cd`, variables, aliases, functions and jobs persist exactly as in a terminal. Agents get their own instances of the same shell inside their sandboxes. Both implementations embed `spec/sting.bash` verbatim.

## Process setup

| | Interactive shell (user) | Agent shell |
| --- | --- | --- |
| argv | `bash --rcfile /proc/self/fd/5 -i`; login sessions and `--norc` differ, see "Startup files" | `bash --rcfile /proc/self/fd/5 -i` |
| stdin/stdout/stderr | PTY slave (controlling tty, `setsid`) | `/dev/null` / one pipe for stdout+stderr |
| env added | `STING=1`, `STING_NONCE=<16 hex>` | same plus `STING_NO_USER_RC=1`, `TERM=dumb` |
| fd 3 | read end of the command pipe | same |
| fd 4 | write end of the state pipe | same |
| fd 5 | the rcfile (read-only), closed by the rc | same |

The rcfile is the embedded `sting.bash` in a memfd (or a 0600 unlinked temp file where `memfd_create` is unavailable), passed as fd 5 and named `/proc/self/fd/5`; bash reads the whole file before the rc's first lines close fds 3, 4 and 5, so nothing leaks into user commands. This works unchanged inside RAM sandboxes, where `/proc/<sting pid>` and the host `/tmp` are unreachable. The PTY slave starts with the user's terminal modes (`tcgetattr` on Sting's stdin when it is a tty, else cooked defaults) and the current window size. `SIGWINCH` on Sting updates the PTY size with `TIOCSWINSZ`.

## Startup files

The user's shell reads the startup files bash itself would read for the same invocation (bash `shell.c` `run_startup_files`), then the rest of `sting.bash`:

| Session | bash started as | Files read, in order |
| --- | --- | --- |
| interactive | argv[0] `bash`, `--rcfile /proc/self/fd/5 -i` | bash's system bashrc where bash was built with one (e.g. `/etc/bash.bashrc`), then `sting.bash`, which sources the `--rcfile`/`--init-file` FILE given to Sting (`STING_RCFILE`), else `~/.bashrc`, when it exists |
| interactive, `--norc` | argv[0] `bash`, `--posix -i`, `ENV=/proc/self/fd/5`, `STING_INJECT=norc` | none |
| login | argv[0] `-bash`, `--posix -i`, `ENV=/proc/self/fd/5`, `STING_INJECT=login` | `/etc/profile`, then the first of `~/.bash_profile`, `~/.bash_login`, `~/.profile` that exists |
| login, `--noprofile` | as login with `STING_INJECT=login-noprofile` | none |

A login bash never reads `--rcfile`, so login sessions use the injection kitty and Ghostty use: in posix mode an interactive bash reads only the file named by `ENV`. `sting.bash` then leaves posix mode (`set +o posix; shopt -u inherit_errexit`), restores `ENV` from `STING_ORIG_ENV` (or unsets it when there was none), unexports `HISTFILE` when Sting set it (`STING_UNEXPORT_HISTFILE=1`; Sting sets `HISTFILE=$HOME/.bash_history` when it is unset, since posix mode would default to `~/.sh_history`) and, for `login`, sources the profile files itself. A file that exists but cannot be read is still sourced so bash reports the error, and the profile chain stops there, as in bash. Sting unsets every `STING_INJECT`/`STING_RCFILE`/`STING_ORIG_ENV`/`STING_UNEXPORT_HISTFILE` variable before user code runs. Because bash really is a login shell (argv[0] `-bash`), `shopt login_shell` is on, `logout` works, and bash runs `~/.bash_logout` when the session ends through `exit`, `logout`, end of input or `/quit`.

Public `STING_*` configuration variables are ordinary inherited environment, not shell-bootstrap state. Removing the temporary injection variables must not erase settings such as the packaged authentication-helper path or the caller's model configuration.

## Running as the user's shell

`sting` can be the login shell (add `$(command -v sting)` to `/etc/shells`, then `chsh -s "$(command -v sting)"`), `$SHELL`, tmux's `default-shell` or a terminal emulator's command. It starts its terminal only for interactive sessions and is exactly bash for everything else, so `ssh host command`, `scp`, `rsync`, `$SHELL -c` from editors and tools, and scripts behave as with bash. Arguments are handled in this order:

1. Global options at the front, repeatable: `--config FILE`, `--set KEY=VALUE` (also `--config=FILE`, `--set=KEY=VALUE`; `spec/config.md`).
2. A subcommand name next (`ask`, `ast`, `attach`, `bench`, `classify`, `config`, `env`, `help`, `llm`, `login`, `proxy`, `sandbox`, `serve`, `shell`, `toml`, `version`) runs that command with the remaining arguments. A script with such a name runs by path (`./ask`). `-h` or `--help` as the only remaining argument prints Sting's usage and `-V` or `--version` its version, exactly as `help` and `version` do; anywhere else they are bash options and follow rule 4.
3. Otherwise the remaining arguments are terminal options: `--session NAME`, `--model M`, `--no-sandbox`, `--no-net`, `-l`, `--login`, `-i`, `--noprofile`, `--norc`, `--rcfile FILE`, `--init-file FILE`, or short-option clusters made of `l` and `i` (`-li`). Sting starts its terminal when every remaining argument is one of these, stdin and stdout are terminals, and stderr is a terminal or `-i` is given (bash's interactive test, plus stdout, where the terminal draws).
4. In every other case (`-c`, `-s`, a script operand, any other option, or no terminal) Sting replaces itself (`execve`) with the first `bash` on `PATH`, passing every argument after the global options unchanged, with argv[0] `-bash` when Sting's own argv[0] starts with `-` (a login shell, as `login`, `sshd` and tmux start it) and `bash` otherwise. The environment is passed unchanged and no configuration is read. Terminal-only options (`--session`, `--model`, `--no-sandbox`, `--no-net`) mixed with such arguments are a usage error (status 2). Without bash on `PATH`: `sting: bash not found in PATH`, status 127.
5. The terminal session is a login session when argv[0] starts with `-` or `-l`/`--login` is given; `--noprofile`, `--norc`, `--rcfile` and `--init-file` select the startup files as in the table above.
6. If the terminal cannot start (no PTY, raw mode refused, bash does not reach its first prompt), Sting prints the reason on stderr and continues as in rule 4 with the same arguments, so a broken setup never locks the user out.

`sting shell [terminal options]` always starts the terminal (no rule 4). To keep bash as the login shell and still open interactive terminals in Sting, end `~/.bashrc` with

    if [[ $- == *i* && -z $STING && -t 0 && -t 1 ]]; then exec sting; fi

`STING=1` is exported inside Sting's shell, which stops the recursion.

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
