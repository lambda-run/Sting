#if defined(__linux__)
#include "loop_backend.h"
#include "sting/base.h"

#include <errno.h>
#include <signal.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef P_PIDFD
#define P_PIDFD 3
#endif

int st_poll_new(void)
{
	return epoll_create1(EPOLL_CLOEXEC);
}

int st_poll_update(int poller, int fd, uint32_t old_events, uint32_t events, uint64_t data)
{
	struct epoll_event ev = {.events = events, .data.u64 = data};
	/* UINT32_MAX marks a new registration, including an empty event mask. */
	return epoll_ctl(poller, old_events == UINT32_MAX ? EPOLL_CTL_ADD : EPOLL_CTL_MOD, fd, &ev);
}

void st_poll_remove(int poller, int fd, uint32_t events)
{
	epoll_ctl(poller, EPOLL_CTL_DEL, fd, NULL);
}

int st_poll_wait(int poller, struct st_poll_event *events, int capacity, int timeout_ms)
{
	struct epoll_event native[64];
	if (capacity > (int)ST_ARRAY_LEN(native))
		capacity = (int)ST_ARRAY_LEN(native);
	int n = epoll_wait(poller, native, capacity, timeout_ms);
	for (int i = 0; i < n; i++)
		events[i] = (struct st_poll_event){native[i].data.u64, native[i].events};
	return n;
}

int st_wake_new(int *reader, int *writer)
{
	int fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	if (fd < 0)
		return -1;
	*reader = *writer = fd;
	return 0;
}

int st_child_event_fd(int pid)
{
	return (int)syscall(SYS_pidfd_open, pid, 0);
}

int st_child_event_status(int fd, int pid, int *status)
{
	siginfo_t si;
	memset(&si, 0, sizeof si);
	if (waitid((idtype_t)P_PIDFD, (id_t)fd, &si, WEXITED | WNOHANG) < 0) {
		if (errno == EINTR)
			return -1;
		*status = 255; /* Reaped elsewhere: unknown, reported once. */
		return 1;
	}
	if (si.si_pid == 0)
		return 0;
	*status = si.si_code == CLD_EXITED ? si.si_status : 128 + si.si_status;
	return 1;
}
#endif
