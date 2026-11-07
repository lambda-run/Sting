/* Compile the actual UI implementation with narrow call-boundary fault shims.
 * No production hooks, duplicate cleanup algorithm or replacement session/loop
 * implementation. The non-injected calls still run the real implementation. */
#include "sting/loop.h"
#include "sting/term.h"
#include "sting/signals.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

static int fixture_raw(int fd);
static st_signals *fixture_signals_new(const sigset_t *set);
static int fixture_add_fd(st_loop *loop, int fd, uint32_t events,
                         void (*callback)(st_loop *, int, uint32_t, void *), void *ud);
#define st_term_raw fixture_raw
#define st_signals_new fixture_signals_new
#define st_loop_add_fd fixture_add_fd
#include "../src/ui.c"
#undef st_loop_add_fd
#undef st_term_raw
#undef st_signals_new

static bool fault(const char *name)
{
	const char *selected = getenv("STING_ATTACH_TEST_FAULT");
	return selected && !strcmp(selected, name);
}

static int fixture_raw(int fd)
{
	if (fault("raw")) {
		st_seterr("attach fixture: raw setup failed");
		errno = EIO;
		return -1;
	}
	return st_term_raw(fd);
}

static st_signals *fixture_signals_new(const sigset_t *set)
{
	if (fault("signal-source")) {
		st_seterr("attach fixture: signal source failed");
		errno = EMFILE;
		return NULL;
	}
	return st_signals_new(set);
}

static int fixture_add_fd(st_loop *loop, int fd, uint32_t events,
                         void (*callback)(st_loop *, int, uint32_t, void *), void *ud)
{
	if ((callback == at_signal && fault("signal-watch")) ||
	    (callback == at_stdin && fault("stdin-watch"))) {
		st_seterr("attach fixture: watch registration failed");
		errno = ENOMEM;
		return -1;
	}
	return st_loop_add_fd(loop, fd, events, callback, ud);
}
