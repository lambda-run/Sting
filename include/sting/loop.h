/* loop.h - the single-threaded event loop every Sting C subsystem runs on.
 * Implemented in src/loop.c (epoll + timerfd-free timer heap + eventfd wake).
 *
 * All callbacks run on the loop thread. Blocking work (DNS) may run on a
 * helper thread and hand results back with st_loop_post(), the only call that
 * is safe from another thread.
 */
#ifndef STING_LOOP_H
#define STING_LOOP_H

#include <stdint.h>

typedef struct st_loop st_loop;

/* Event bits for st_loop_add_fd / callbacks (same values as EPOLLIN etc). */
#define ST_EV_READ 0x001u
#define ST_EV_WRITE 0x004u
#define ST_EV_ERROR 0x008u
#define ST_EV_HUP 0x010u

typedef void (*st_fd_cb)(st_loop *l, int fd, uint32_t events, void *ud);
typedef void (*st_timer_cb)(st_loop *l, void *ud);
typedef void (*st_task_cb)(st_loop *l, void *ud);

st_loop *st_loop_new(void);
void st_loop_free(st_loop *l);

/* Watch fd for events (level-triggered). One registration per fd. */
int st_loop_add_fd(st_loop *l, int fd, uint32_t events, st_fd_cb cb, void *ud);
int st_loop_mod_fd(st_loop *l, int fd, uint32_t events);
void st_loop_del_fd(st_loop *l, int fd);

/* One-shot timer; returns an id > 0 for st_loop_cancel_timer. */
uint64_t st_loop_timer(st_loop *l, int64_t after_ns, st_timer_cb cb, void *ud);
void st_loop_cancel_timer(st_loop *l, uint64_t id);

/* Run cb on the next iteration (loop thread). */
void st_loop_defer(st_loop *l, st_task_cb cb, void *ud);
/* Thread-safe: queue cb for the loop thread and wake it. */
void st_loop_post(st_loop *l, st_task_cb cb, void *ud);

/* Child-process exit notifications (pidfd-based). status is shell-style
 * (128+signal when killed). */
typedef void (*st_child_cb)(st_loop *l, int pid, int status, void *ud);
int st_loop_watch_child(st_loop *l, int pid, st_child_cb cb, void *ud);

/* Run until st_loop_stop; returns 0, or -1 with st_err on failure. */
int st_loop_run(st_loop *l);
void st_loop_stop(st_loop *l);

#endif
