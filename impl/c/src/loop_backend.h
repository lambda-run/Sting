#ifndef STING_LOOP_BACKEND_H
#define STING_LOOP_BACKEND_H

#include <stdint.h>

struct st_poll_event {
	uint64_t data;
	uint32_t events;
};

int st_poll_new(void);
int st_poll_update(int poller, int fd, uint32_t old_events, uint32_t events, uint64_t data);
void st_poll_remove(int poller, int fd, uint32_t events);
int st_poll_wait(int poller, struct st_poll_event *events, int capacity, int timeout_ms);
int st_wake_new(int *reader, int *writer);
int st_child_event_fd(int pid);
/* 1 = reaped/unknown status, 0 = spurious readiness, -1 = retry on EINTR. */
int st_child_event_status(int fd, int pid, int *status);

#endif
