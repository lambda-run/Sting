#include "platform.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s (errno=%d)\n", __FILE__, __LINE__, #c, errno); failures++; } } while (0)

static void executable(void)
{
	char path[8192], again[8192];
	memset(path, 0x5a, sizeof path);
	CHECK(st_executable_path(path, sizeof path) == 0 && path[0] == '/');
	if (path[0] != '/') return;
	struct stat st;
	CHECK(stat(path, &st) == 0 && S_ISREG(st.st_mode) && access(path, X_OK) == 0);
	size_t n = strlen(path);
	memset(again, 0x5a, sizeof again);
	CHECK(st_executable_path(NULL, sizeof again) == -1 && errno == EINVAL);
	CHECK(st_executable_path(again, 0) == -1 && errno == EINVAL);
	CHECK(st_executable_path(again, n) == -1 && errno == ENAMETOOLONG);
	for (size_t i = 0; i < sizeof again; i++) CHECK(again[i] == 0x5a);
	CHECK(st_executable_path(again, n + 1) == 0 && !strcmp(path, again) && again[n + 1] == 0x5a);
	int cwd = open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	CHECK(cwd >= 0);
	CHECK(chdir("/") == 0);
	CHECK(setenv("PATH", "/nonexistent", 1) == 0);
	CHECK(st_executable_path(again, sizeof again) == 0 && !strcmp(path, again));
	if (cwd >= 0) { CHECK(fchdir(cwd) == 0); close(cwd); }
}

static void sockets(void)
{
	for (int nonblock = 0; nonblock <= 1; nonblock++) {
		int fd = st_socket_cloexec(AF_UNIX, SOCK_STREAM, 0, nonblock != 0);
		CHECK(fd >= 0);
		if (fd < 0) continue;
		CHECK(fcntl(fd, F_GETFD) & FD_CLOEXEC);
		int flags = fcntl(fd, F_GETFL);
		CHECK(flags >= 0 && !!(flags & O_NONBLOCK) == nonblock);
		close(fd);
	}
	CHECK(st_socket_cloexec(-1, SOCK_STREAM, 0, false) == -1);
}

int main(int argc, char **argv)
{
	if (argc == 2 && !strcmp(argv[1], "--child")) {
		CHECK(!strcmp(argv[0], "not-the-executable"));
		executable();
		return failures ? 1 : 0;
	}
	executable(); sockets();
	char path[8192];
	if (st_executable_path(path, sizeof path) == 0) {
		pid_t pid = fork(); CHECK(pid >= 0);
		if (!pid) {
			char *args[] = {"not-the-executable", "--child", NULL};
			execv(path, args);
			_exit(99);
		}
		if (pid > 0) {
			int status;
			CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
		}
	}
	if (!failures) puts("test_platform: ok (executable path, truncation, cwd/PATH/argv independence, socket flags)");
	return failures ? 1 : 0;
}
