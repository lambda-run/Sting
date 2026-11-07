#ifndef STING_SIGNALS_H
#define STING_SIGNALS_H

#include <stdbool.h>
#include <signal.h>

typedef struct st_signals st_signals;

/* One process-local, exclusive frontend signal source for INT/TERM/HUP/WINCH.
 * Linux uses signalfd; Darwin uses kqueue and consumes blocked pending signals
 * with sigwait, without installing/changing any signal handler. Notifications
 * coalesce; they are not an exact count of kill() calls.
 *
 * Create on the owning loop thread BEFORE starting worker threads, so they
 * inherit the blocked set. Existing other threads must already block the set.
 * Do not change watched dispositions/masks or consume the same signals elsewhere
 * while owned. Other signals/mask bits remain the caller's. No use after fork;
 * exec closes the descriptor, and child launch must reset its signal mask.
 * Unsupported/empty sets fail without acquiring ownership. A second live
 * source returns EBUSY. Sources must be closed by their creating thread. */
st_signals *st_signals_new(const sigset_t *set);
int st_signals_fd(const st_signals *source); /* borrowed; do not close directly */
/* Nonblocking: 1 signal, 0 drained, -1 error. Drain until 0 on loop readiness.
 * A source can wake spuriously (e.g. a note for an already-consumed signal). */
int st_signals_next(st_signals *source, int *signal_number);
/* Unregister from the loop first. Discard queued notifications and consume
 * watched pending signals before optionally restoring ONLY mask bits this
 * source added. Unrelated mask changes and all dispositions are preserved.
 * restore=false intentionally keeps the set blocked for shutdown cleanup.
 * Frees on the owner thread, including reported teardown errors. Wrong-thread/
 * post-fork use fails with EPERM and retains ownership for the original owner. */
int st_signals_close(st_signals *source, bool restore);

#endif
