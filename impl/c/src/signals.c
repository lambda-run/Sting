#include "sting/signals.h"
#include "sting/base.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <sys/event.h>
#else
#include <sys/signalfd.h>
#endif

struct st_signals {
	int fd;
	pid_t pid;
	pthread_t owner;
	sigset_t set, unblock;
#if defined(__APPLE__)
	bool note_only[NSIG];
	sigset_t queued;
#endif
};

static pthread_mutex_t ownership = PTHREAD_MUTEX_INITIALIZER;
static bool active;

static int error(int e, const char *message)
{
	st_seterr("signals: %s", message); errno = e; return -1;
}

static bool owner(const st_signals *s)
{
	return s && s->pid == getpid() && pthread_equal(s->owner, pthread_self());
}

static bool allowed(int sig)
{
	return sig == SIGINT || sig == SIGTERM || sig == SIGHUP || sig == SIGWINCH;
}

/* Only an exclusive owner with the set blocked on every thread may do this:
 * another consumer could otherwise remove pending between the query and wait. */
static int consume(int sig)
{
	sigset_t one; sigemptyset(&one); sigaddset(&one, sig);
	int got = 0, e = sigwait(&one, &got);
	if (e || got != sig) return error(e ? e : EIO, "cannot consume pending signal");
	return 0;
}

#if defined(__APPLE__)
static int wake(st_signals *s)
{
	struct kevent change;
	EV_SET(&change, 0, EVFILT_USER, 0, NOTE_TRIGGER, 0, NULL);
	if (kevent(s->fd, &change, 1, NULL, 0, NULL) < 0) return error(errno, "cannot wake signal source");
	return 0;
}

static bool any(const st_signals *s, const sigset_t *pending)
{
	for (int sig = 1; sig < NSIG; sig++)
		if (sigismember(&s->set, sig) == 1 && (sigismember(pending, sig) == 1 || sigismember(&s->queued, sig) == 1)) return true;
	return false;
}
#endif

st_signals *st_signals_new(const sigset_t *set)
{
	bool nonempty = false;
	if (!set) { error(EINVAL, "a signal set is required"); return NULL; }
	for (int sig = 1; sig < NSIG; sig++) if (sigismember(set, sig) == 1) {
		if (!allowed(sig)) { error(ENOTSUP, "unsupported frontend signal"); return NULL; }
		nonempty = true;
	}
	if (!nonempty) { error(EINVAL, "an empty signal set is unsupported"); return NULL; }
	pthread_mutex_lock(&ownership);
	if (active) { pthread_mutex_unlock(&ownership); error(EBUSY, "a frontend signal source is already active"); return NULL; }
	st_signals *s = st_xcalloc(1, sizeof *s);
	s->fd = -1; s->set = *set; s->owner = pthread_self(); s->pid = getpid();
	sigemptyset(&s->unblock);
	sigset_t old;
	int e = pthread_sigmask(SIG_BLOCK, set, &old);
	if (e) { free(s); pthread_mutex_unlock(&ownership); error(e, "cannot block frontend signals"); return NULL; }
	for (int sig = 1; sig < NSIG; sig++)
		if (sigismember(set, sig) == 1 && sigismember(&old, sig) != 1) sigaddset(&s->unblock, sig);
#if defined(__APPLE__)
	sigemptyset(&s->queued);
	s->fd = kqueue();
	if (s->fd < 0) goto bad;
	/* Setup is serialized before worker/fork creation. No handler writes to fd. */
	if (fcntl(s->fd, F_SETFD, FD_CLOEXEC) < 0) goto bad;
	struct kevent changes[5]; int count = 0;
	EV_SET(&changes[count++], 0, EVFILT_USER, EV_ADD | EV_CLEAR, 0, 0, NULL);
	for (int sig = 1; sig < NSIG; sig++) if (sigismember(set, sig) == 1) {
		struct sigaction action;
		if (sigaction(sig, NULL, &action) < 0) goto bad;
		/* Darwin discards ignored/default-WINCH pending state, but kqueue
		 * observes posts. Other blocked signals must actually be consumed. */
		s->note_only[sig] = action.sa_handler == SIG_IGN || (sig == SIGWINCH && action.sa_handler == SIG_DFL);
		EV_SET(&changes[count++], (uintptr_t)sig, EVFILT_SIGNAL, EV_ADD | EV_CLEAR, 0, 0, NULL);
	}
	if (kevent(s->fd, changes, count, NULL, 0, NULL) < 0) goto bad;
	sigset_t pending;
	if (sigpending(&pending) < 0 || (any(s, &pending) && wake(s) < 0)) goto bad;
#else
	s->fd = signalfd(-1, set, SFD_CLOEXEC | SFD_NONBLOCK);
	if (s->fd < 0) goto bad;
#endif
	active = true; pthread_mutex_unlock(&ownership);
	return s;
bad:
	e = errno;
	if (s->fd >= 0) close(s->fd);
	pthread_sigmask(SIG_UNBLOCK, &s->unblock, NULL);
	free(s); pthread_mutex_unlock(&ownership);
	error(e, "cannot create frontend signal source");
	return NULL;
}

int st_signals_fd(const st_signals *s)
{
	if (!owner(s)) return error(EPERM, "signal source belongs to another thread or process");
	return s->fd;
}

int st_signals_next(st_signals *s, int *out)
{
	if (!owner(s)) return error(EPERM, "signal source belongs to another thread or process");
	if (!out) return error(EINVAL, "a signal output is required");
#if defined(__APPLE__)
	struct kevent events[5]; struct timespec zero = {0}; int n;
	do n = kevent(s->fd, NULL, 0, events, 5, &zero); while (n < 0 && errno == EINTR);
	if (n < 0) return error(errno, "cannot read frontend signal source");
	for (int i = 0; i < n; i++) {
		struct kevent *ev = &events[i];
		if (ev->flags & EV_ERROR) return error(ev->data ? (int)ev->data : EIO, "signal notification failed");
		if (ev->filter == EVFILT_USER && ev->ident == 0) continue;
		if (ev->filter != EVFILT_SIGNAL || ev->ident >= NSIG || sigismember(&s->set, (int)ev->ident) != 1)
			return error(EIO, "invalid signal notification");
		if (s->note_only[ev->ident]) sigaddset(&s->queued, (int)ev->ident);
	}
	sigset_t pending;
	if (sigpending(&pending) < 0) return error(errno, "cannot inspect pending signals");
	for (int sig = 1; sig < NSIG; sig++) if (sigismember(&s->set, sig) == 1 &&
		(sigismember(&pending, sig) == 1 || sigismember(&s->queued, sig) == 1)) {
		if (sigismember(&pending, sig) == 1 && consume(sig) < 0) return -1;
		sigdelset(&s->queued, sig); sigdelset(&pending, sig);
		if (any(s, &pending) && wake(s) < 0) return -1;
		*out = sig; return 1;
	}
	return 0;
#else
	struct signalfd_siginfo info; ssize_t n;
	do n = read(s->fd, &info, sizeof info); while (n < 0 && errno == EINTR);
	if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return 0;
	if (n != sizeof info) return error(n < 0 ? errno : EIO, "cannot read frontend signal source");
	if (info.ssi_signo >= NSIG || sigismember(&s->set, (int)info.ssi_signo) != 1) return error(EIO, "invalid signal notification");
	*out = (int)info.ssi_signo; return 1;
#endif
}

int st_signals_close(st_signals *s, bool restore)
{
	if (!s) return 0;
	if (!owner(s)) return error(EPERM, "signal source belongs to another thread or process");
	pthread_mutex_lock(&ownership);
	int e = 0;
	/* Close the wakeup source before consuming its outstanding pending state. */
	if (close(s->fd) < 0) e = errno;
	sigset_t pending;
	if (sigpending(&pending) < 0) { if (!e) e = errno; }
	else for (int sig = 1; sig < NSIG; sig++)
		if (sigismember(&s->set, sig) == 1 && sigismember(&pending, sig) == 1 && consume(sig) < 0 && !e) e = errno;
	if (restore) { int rc = pthread_sigmask(SIG_UNBLOCK, &s->unblock, NULL); if (rc && !e) e = rc; }
	free(s); active = false; pthread_mutex_unlock(&ownership);
	return e ? error(e, "cannot close frontend signal source") : 0;
}
