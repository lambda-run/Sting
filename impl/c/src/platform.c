#include "platform.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <string.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <libproc.h>
#endif

int st_executable_path(char *out, size_t capacity)
{
	if (!out || !capacity) {
		errno = EINVAL;
		return -1;
	}
#if defined(__APPLE__)
	char path[PROC_PIDPATHINFO_MAXSIZE];
	if (proc_pidpath(getpid(), path, sizeof path) <= 0)
		return -1;
	size_t n = strnlen(path, sizeof path);
	if (n == sizeof path) {
		errno = ENAMETOOLONG;
		return -1;
	}
#else
	char path[PATH_MAX];
	ssize_t result = readlink("/proc/self/exe", path, sizeof path);
	if (result < 0)
		return -1;
	size_t n = (size_t)result;
	if (n == sizeof path) {
		errno = ENAMETOOLONG;
		return -1;
	}
#endif
	if (!n || path[0] != '/') {
		errno = EIO;
		return -1;
	}
	if (n >= capacity) {
		errno = ENAMETOOLONG;
		return -1;
	}
	memcpy(out, path, n);
	out[n] = '\0';
	return 0;
}

#if defined(__APPLE__)
static int socket_flags(int fd, bool nonblock)
{
	if (fd < 0)
		return -1;
	int flags = fcntl(fd, F_GETFL);
	if (flags < 0 || fcntl(fd, F_SETFD, FD_CLOEXEC) < 0 ||
	    (nonblock && fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0)) {
		int saved = errno;
		close(fd);
		errno = saved;
		return -1;
	}
	return fd;
}
#endif

int st_socket_cloexec(int domain, int type, int protocol, bool nonblock)
{
#if defined(__APPLE__)
	return socket_flags(socket(domain, type, protocol), nonblock);
#else
	return socket(domain, type | SOCK_CLOEXEC | (nonblock ? SOCK_NONBLOCK : 0), protocol);
#endif
}

int st_accept_cloexec(int listener, bool nonblock)
{
#if defined(__APPLE__)
	return socket_flags(accept(listener, NULL, NULL), nonblock);
#else
	return accept4(listener, NULL, NULL, SOCK_CLOEXEC | (nonblock ? SOCK_NONBLOCK : 0));
#endif
}

int st_pipe_cloexec(int fds[2])
{
#if defined(__APPLE__)
	if (pipe(fds) < 0)
		return -1;
	if (fcntl(fds[0], F_SETFD, FD_CLOEXEC) < 0 || fcntl(fds[1], F_SETFD, FD_CLOEXEC) < 0) {
		int saved = errno;
		close(fds[0]);
		close(fds[1]);
		fds[0] = fds[1] = -1;
		errno = saved;
		return -1;
	}
	return 0;
#else
	return pipe2(fds, O_CLOEXEC);
#endif
}

int st_random_bytes(void *buffer, size_t size)
{
	unsigned char *out = buffer;
	while (size) {
#if defined(__APPLE__)
		size_t n = size > 256 ? 256 : size;
		if (getentropy(out, n) < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
#else
		ssize_t result = getrandom(out, size, 0);
		if (result < 0 && errno == EINTR)
			continue;
		if (result <= 0) {
			if (result == 0)
				errno = EIO;
			return -1;
		}
		size_t n = (size_t)result;
#endif
		out += n;
		size -= n;
	}
	return 0;
}
