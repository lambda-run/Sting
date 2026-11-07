#ifndef STING_SHELL_PLATFORM_H
#define STING_SHELL_PLATFORM_H

#include "sting/shell.h"
#include "platform.h"

#if defined(__APPLE__)
#define ST_SHELL_RC_PATH "/dev/fd/5"
#define ST_SHELL_FD_PATH "/dev/fd"
pid_t st_darwin_host_spawn(void *ud, char *const argv[], char *const envp[], const char *dir,
			 const int *fds, int n_fds, bool setsid_, bool setctty);
#else
#define ST_SHELL_RC_PATH "/proc/self/fd/5"
#define ST_SHELL_FD_PATH "/proc/self/fd"
#endif

int st_shell_ptsname(int fd, char *name, size_t size);
/* Owned absolute executable path, resolved in envp and the child's cwd. */
char *st_shell_program(const char *program, char *const envp[], const char *dir);

#endif
