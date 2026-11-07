/* loop.h - the single-threaded event loop every Sting C subsystem runs on.
 * Implemented in src/loop.c with Linux epoll/eventfd or Darwin kqueue/pipe,
 * and a shared timer heap (no timerfd dependency).
 *
 * All callbacks run on the loop thread. Blocking work (DNS) may run on a
 * helper thread and hand results back with st_loop_post(), the only call that
 * is safe from another thread.
 */
#ifndef STING_LOOP_H
#define STING_LOOP_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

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

/* Child-process exit notifications (Linux pidfd / Darwin NOTE_EXIT). status is shell-style
 * (128+signal when killed). Also for registered processes (below). */
typedef void (*st_child_cb)(st_loop *l, int pid, int status, void *ud);
int st_loop_watch_child(st_loop *l, int pid, st_child_cb cb, void *ud);

/* Processes that are not this process's children but are waited for as
 * if they were (those a sandbox init starts, spec/env.md 8.2): their raw
 * wait status arrives on status_fd (one int, written when they are
 * reaped; EOF without it means they died with their sandbox: SIGKILL).
 * The registry owns status_fd until the process is waited for. */
void st_child_register(pid_t pid, int status_fd);
/* waitpid(pid, ws, options) for children and registered processes alike
 * (options 0 or WNOHANG; EINTR retried): pid, 0 (WNOHANG, still running)
 * or -1 with errno. */
pid_t st_wait_child(pid_t pid, int *ws, int options);
/* Registered processes not waited for yet. */
size_t st_child_pending(void);

/* Run until st_loop_stop; returns 0, or -1 with st_err on failure. */
int st_loop_run(st_loop *l);
void st_loop_stop(st_loop *l);

#endif
