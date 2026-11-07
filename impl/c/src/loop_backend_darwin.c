#if defined(__APPLE__)
#include "loop_backend.h"
#include "sting/base.h"
#include "sting/loop.h"

#include <stdio.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sys/event.h>
#include <sys/wait.h>
#include <unistd.h>

_Static_assert(sizeof(uintptr_t) == sizeof(uint64_t), "Darwin event tokens require a 64-bit target");

static int cloexec(int fd)
{
	if (fd < 0)
		return -1;
	if (fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) {
		int saved = errno;
		close(fd);
		errno = saved;
		return -1;
	}
	return fd;
}

int st_poll_new(void)
{
	return cloexec(kqueue());
}

static int filter_update(int poller, int fd, int16_t filter, uint16_t flags, uint64_t data)
{
	struct kevent change;
	EV_SET(&change, (uintptr_t)fd, filter, flags, 0, 0, (void *)(uintptr_t)data);
	return kevent(poller, &change, 1, NULL, 0, NULL);
}

int st_poll_update(int poller, int fd, uint32_t old_events, uint32_t events, uint64_t data)
{
	if (events & ~(ST_EV_READ | ST_EV_WRITE | ST_EV_ERROR | ST_EV_HUP)) {
		errno = EINVAL;
		return -1;
	}
	if (fcntl(fd, F_GETFD) < 0)
		return -1;
	if (old_events == UINT32_MAX)
		old_events = 0;
	const uint32_t bits[] = {ST_EV_READ, ST_EV_WRITE};
	const int16_t filters[] = {EVFILT_READ, EVFILT_WRITE};
	for (int i = 0; i < 2; i++) {
		bool had = (old_events & bits[i]) != 0, want = (events & bits[i]) != 0;
		if (had == want)
			continue;
		if (filter_update(poller, fd, filters[i], want ? EV_ADD : EV_DELETE, data) < 0) {
			int saved = errno;
			/* Restore any preceding filter change if this update failed. */
			for (int j = 0; j < i; j++) {
				bool before = (old_events & bits[j]) != 0;
				if (before != ((events & bits[j]) != 0))
					filter_update(poller, fd, filters[j], before ? EV_ADD : EV_DELETE, data);
			}
			errno = saved;
			return -1;
		}
	}
	return 0;
}

void st_poll_remove(int poller, int fd, uint32_t events)
{
	if (events & ST_EV_READ)
		filter_update(poller, fd, EVFILT_READ, EV_DELETE, 0);
	if (events & ST_EV_WRITE)
		filter_update(poller, fd, EVFILT_WRITE, EV_DELETE, 0);
}

int st_poll_wait(int poller, struct st_poll_event *events, int capacity, int timeout_ms)
{
	struct kevent native[64];
	if (capacity > (int)ST_ARRAY_LEN(native))
		capacity = (int)ST_ARRAY_LEN(native);
	struct timespec timeout = {timeout_ms / 1000, (timeout_ms % 1000) * 1000000L};
	int n = kevent(poller, NULL, 0, native, capacity, timeout_ms < 0 ? NULL : &timeout);
	fprintf(stderr, "DBGpoll kevent n=%d tm=%d\n", n, timeout_ms);
	if (n < 0)
		return -1;
	int count = 0;
	for (int i = 0; i < n; i++) {
		uint64_t data = (uint64_t)(uintptr_t)native[i].udata;
		fprintf(stderr, "DBGpoll native fd=%ld data=%llx filter=%d\n",
			(long)native[i].ident, (unsigned long long)data, native[i].filter);
		uint32_t mask = native[i].filter == EVFILT_READ ? ST_EV_READ : ST_EV_WRITE;
		if (native[i].flags & EV_EOF)
			mask |= ST_EV_HUP;
		if ((native[i].flags & EV_ERROR) || ((native[i].flags & EV_EOF) && native[i].fflags != 0))
			mask |= ST_EV_ERROR;
		/* Read/write readiness for one fd is one combined callback. */
		int j;
		for (j = 0; j < count && events[j].data != data; j++)
			;
		if (j == count)
			events[count++] = (struct st_poll_event){data, mask};
		else
			events[j].events |= mask;
	}
	return count;
}

int st_wake_new(int *reader, int *writer)
{
	int pair[2];
	if (pipe(pair) < 0)
		return -1;
	for (int i = 0; i < 2; i++) {
		if (fcntl(pair[i], F_SETFD, FD_CLOEXEC) < 0 || fcntl(pair[i], F_SETFL, O_NONBLOCK) < 0) {
			int saved = errno;
			close(pair[0]);
			close(pair[1]);
			errno = saved;
			return -1;
		}
	}
	*reader = pair[0];
	*writer = pair[1];
	return 0;
}

int st_child_event_fd(int pid)
{
	int fd = st_poll_new();
	if (fd < 0)
		return -1;
	struct kevent change;
	EV_SET(&change, (uintptr_t)pid, EVFILT_PROC, EV_ADD | EV_ONESHOT, NOTE_EXIT, 0, NULL);
	if (kevent(fd, &change, 1, NULL, 0, NULL) < 0) {
		int saved = errno;
		/* Darwin rejects NOTE_EXIT registration once exit removes the
		 * live process, sometimes just before its wait status is ready.
		 * On ESRCH only, finish that exit transition without reaping.
		 * WNOHANG here would lose this race. Nonchildren fail ECHILD.
		 * A user event then schedules normal waitpid dispatch. */
		siginfo_t info;
		memset(&info, 0, sizeof info);
		int waited = -1;
		if (saved == ESRCH) {
			do
				waited = waitid(P_PID, (id_t)pid, &info, WEXITED | WNOWAIT);
			while (waited < 0 && errno == EINTR);
		}
		if (waited == 0 && info.si_pid == pid) {
			EV_SET(&change, 1, EVFILT_USER, EV_ADD | EV_ONESHOT, NOTE_TRIGGER, 0, NULL);
			if (kevent(fd, &change, 1, NULL, 0, NULL) == 0)
				return fd;
			saved = errno;
		}
		close(fd);
		errno = saved;
		return -1;
	}
	return fd;
}

int st_child_event_status(int fd, int pid, int *status)
{
	int ws;
	pid_t result = waitpid(pid, &ws, WNOHANG);
	if (result < 0 && errno == EINTR)
		return -1;
	if (result == 0)
		return 0;
	*status = result < 0 ? 255 : WIFEXITED(ws) ? WEXITSTATUS(ws) : 128 + WTERMSIG(ws);
	return 1;
}
#endif
