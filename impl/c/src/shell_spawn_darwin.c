#if defined(__APPLE__)
#include "shell_platform.h"
#include "sting/base.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

pid_t st_darwin_host_spawn(void *ud, char *const argv[], char *const envp[], const char *dir,
			 const int *fds, int n_fds, bool setsid_, bool setctty)
{
	const char *program = ud ? ud : argv[0][0] == '-' ? argv[0] + 1 : argv[0];
	char *path = st_shell_program(program, envp, dir);
	if (!path) {
		st_seterr("exec %s: %s", program, strerror(errno));
		return -1;
	}
	posix_spawn_file_actions_t actions;
	posix_spawnattr_t attr;
	int error = posix_spawn_file_actions_init(&actions);
	if (error) {
		free(path);
		st_seterr("spawn actions: %s", strerror(error));
		return -1;
	}
	error = posix_spawnattr_init(&attr);
	if (error) {
		posix_spawn_file_actions_destroy(&actions);
		free(path);
		st_seterr("spawn attributes: %s", strerror(error));
		return -1;
	}
	int moved[16];
	for (int i = 0; i < 16; i++)
		moved[i] = -1;
	pid_t pid = -1;
	if (n_fds < 0 || n_fds > 16) {
		error = EINVAL;
		goto done;
	}
	for (int i = 0; i < n_fds; i++) {
		if (fds[i] >= 0) {
			moved[i] = fcntl(fds[i], F_DUPFD_CLOEXEC, n_fds);
			if (moved[i] < 0) {
				error = errno;
				goto done;
			}
		}
	}
	if (dir && (error = posix_spawn_file_actions_addchdir_np(&actions, dir)) != 0)
		goto done;
	for (int i = 0; i < n_fds; i++) {
		if (i == 0 && setctty) {
			char name[PATH_MAX];
			error = ttyname_r(fds[0], name, sizeof name);
			if (error)
				goto done;
			/* SETSID runs before file actions. Opening the slave without
			 * O_NOCTTY acquires it as the new session's controlling tty. */
			error = posix_spawn_file_actions_addopen(&actions, 0, name, O_RDWR, 0);
		} else if (moved[i] >= 0) {
			error = posix_spawn_file_actions_adddup2(&actions, moved[i], i);
		} else {
			/* CLOEXEC_DEFAULT already excludes descriptors not mapped. */
			continue;
		}
		if (error)
			goto done;
	}
	for (int i = 0; i < n_fds; i++) {
		if (moved[i] >= 0 && (error = posix_spawn_file_actions_addclose(&actions, moved[i])) != 0)
			goto done;
	}
	sigset_t none, defaults;
	sigemptyset(&none);
	sigfillset(&defaults);
	if ((error = posix_spawnattr_setsigmask(&attr, &none)) != 0 ||
	    (error = posix_spawnattr_setsigdefault(&attr, &defaults)) != 0 ||
	    (error = posix_spawnattr_setflags(&attr, POSIX_SPAWN_CLOEXEC_DEFAULT | POSIX_SPAWN_SETSIGMASK |
						  POSIX_SPAWN_SETSIGDEF | (setsid_ ? POSIX_SPAWN_SETSID : 0))) != 0)
		goto done;
	error = posix_spawn(&pid, path, &actions, &attr, argv, envp);
done:
	for (int i = 0; i < 16; i++)
		if (moved[i] >= 0)
			close(moved[i]);
	posix_spawnattr_destroy(&attr);
	posix_spawn_file_actions_destroy(&actions);
	free(path);
	if (error) {
		st_seterr("spawn %s: %s", program, strerror(error));
		return -1;
	}
	return pid;
}
#endif
