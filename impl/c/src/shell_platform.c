#include "shell_platform.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <sys/ioctl.h>
#endif

char *st_shell_program(const char *program, char *const envp[], const char *dir)
{
	if (program[0] == '/')
		return st_xstrndup(program, strlen(program));
	char *base = realpath(dir ? dir : ".", NULL);
	if (!base)
		return NULL;
	if (strchr(program, '/')) {
		st_buf candidate = {0};
		st_buf_printf(&candidate, "%s/%s", base, program);
		free(base);
		return candidate.p;
	}
	const char *path = getenv("PATH");
	if (!path)
		path = "/usr/bin:/bin";
	for (char *const *e = envp; *e; e++)
		if (!strncmp(*e, "PATH=", 5))
			path = *e + 5;
	int saved = ENOENT;
	for (const char *p = path;;) {
		const char *end = strchr(p, ':');
		size_t n = end ? (size_t)(end - p) : strlen(p);
		st_buf candidate = {0};
		if (*p != '/' || n == 0)
			st_buf_printf(&candidate, "%s/", base);
		if (n) {
			st_buf_put(&candidate, p, n);
			st_buf_putc(&candidate, '/');
		}
		st_buf_puts(&candidate, program);
		struct stat st;
		if (access(candidate.p, X_OK) == 0 && stat(candidate.p, &st) == 0 && S_ISREG(st.st_mode)) {
			free(base);
			return candidate.p;
		}
		if (errno == EACCES)
			saved = EACCES;
		st_buf_free(&candidate);
		if (!end)
			break;
		p = end + 1;
	}
	free(base);
	errno = saved;
	return NULL;
}

int st_shell_ptsname(int fd, char *name, size_t size)
{
#if defined(__APPLE__)
	if (size < 128) {
		errno = ERANGE;
		return -1;
	}
	return ioctl(fd, TIOCPTYGNAME, name);
#else
	int error = ptsname_r(fd, name, size);
	if (error) {
		errno = error;
		return -1;
	}
	return 0;
#endif
}
