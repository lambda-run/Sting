/* shell.h - persistent bash per spec/shell.md, driven by the event loop.
 * Implemented in src/shell.c (embeds spec/sting.bash at build time).
 */
#ifndef STING_SHELL_H
#define STING_SHELL_H

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

#include "sting/base.h"
#include "sting/loop.h"

typedef struct st_shell st_shell;

/* Parsed state record. Strings and arrays stay valid until the next
 * state record or st_shell_free. */
typedef struct {
	int status;
	const char *cwd;
	const char *path;
	const char *const *functions;
	size_t n_functions;
	const char *const *aliases;
	size_t n_aliases;
} st_shell_state;

/* Starts a process somewhere (host or RAM sandbox). fds[i] becomes fd i in
 * the child (-1 = closed). Returns the child pid or -1 with st_err. */
typedef pid_t (*st_spawn_fn)(void *ud, char *const argv[], char *const envp[], const char *dir,
			     const int *fds, int n_fds, bool setsid, bool setctty);

/* Which startup files the interactive shell reads (spec/shell.md "Startup
 * files"). Pipe and no_user_rc shells ignore it (and rcfile); the login
 * and --norc modes need the host spawner (they exec "-bash"/--posix). */
typedef enum {
	ST_STARTUP_RC,               /* bash --rcfile: system bashrc, then rcfile or ~/.bashrc */
	ST_STARTUP_NORC,             /* --norc: none */
	ST_STARTUP_LOGIN,            /* -bash: /etc/profile, then the first ~/.bash_profile, ... */
	ST_STARTUP_LOGIN_NOPROFILE,  /* -bash --noprofile: none */
} st_shell_startup;

typedef struct {
	bool pty;               /* true: interactive PTY shell; false: agent pipe shell */
	const char *dir;        /* starting directory */
	uint16_t rows, cols;    /* PTY size */
	bool no_user_rc;        /* set STING_NO_USER_RC=1 */
	st_shell_startup startup;
	const char *rcfile;     /* ST_STARTUP_RC: --rcfile/--init-file FILE, NULL = ~/.bashrc */
	st_spawn_fn spawn;      /* NULL = fork/exec on the host */
	void *spawn_ud;
	/* The environment bash starts with, before the shell's own variables
	 * (NULL = environ); read only by st_shell_start. */
	char *const *env;
	/* The bash executed (NULL = "bash" looked up in PATH): an absolute
	 * path such as the env's /bin/bash (spec/env.md 8.2). */
	const char *bash;
	void *ud;
	/* Output bytes with barriers stripped. */
	void (*on_output)(void *ud, const char *data, size_t n);
	/* A command (or startup) finished: barrier and state both received. */
	void (*on_done)(void *ud, const st_shell_state *st);
	/* bash exited with status. */
	void (*on_exit)(void *ud, int status);
} st_shell_opts;

st_shell *st_shell_start(st_loop *loop, const st_shell_opts *opts);
int st_shell_run(st_shell *sh, const char *cmd);              /* -1 if busy or invalid */
int st_shell_write(st_shell *sh, const void *data, size_t n); /* PTY input (passthrough) */
int st_shell_resize(st_shell *sh, uint16_t rows, uint16_t cols);
int st_shell_interrupt(st_shell *sh);                         /* SIGINT foreground job */
bool st_shell_busy(const st_shell *sh);
/* Ends the command stream: bash reads end of input and runs `exit 0`, so a
 * login shell runs ~/.bash_logout. on_exit follows once bash has exited
 * (after the running command, if any). */
void st_shell_close_input(st_shell *sh);
/* Appends to out (and removes from the PTY) input that is queued on it but
 * was never read: keys typed during passthrough after the command stopped
 * reading, which would otherwise surface in the next program that reads
 * stdin. Call only between commands (bash then reads fd 3, not the tty).
 * The bytes have been through the PTY's input processing (Enter arrives
 * as "\n" with ICRNL). No-op for pipe shells; -1 with st_err on failure. */
int st_shell_take_typeahead(st_shell *sh, st_buf *out);
const st_shell_state *st_shell_last_state(const st_shell *sh);
pid_t st_shell_pid(const st_shell *sh);
/* Hands the shell to a new owner (a parked agent shell taken from the
 * pool): later output, barriers and the exit go to these. */
void st_shell_set_callbacks(st_shell *sh, void *ud, void (*on_output)(void *ud, const char *data, size_t n),
			    void (*on_done)(void *ud, const st_shell_state *st), void (*on_exit)(void *ud, int status));
void st_shell_free(st_shell *sh);                             /* SIGHUP, SIGKILL after 2 s */

#endif
