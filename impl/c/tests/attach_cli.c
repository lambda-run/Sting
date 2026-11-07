/* Focused production attach entry point, not a replacement Sting frontend.
 * Linker dead stripping excludes host/agent operations unreachable from attach;
 * no implementations or unresolved-symbol stubs are substituted. */
#include "cmd.h"
#include "sting/signals.h"

#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>

static int status_flags_of(int fd)
{
	int flags = fcntl(fd, F_GETFL);
#if defined(__APPLE__)
	/* XNU bsd/sys/fcntl.h: FWASWRITTEN is kernel activity metadata exposed
	 * by F_GETFL, not a caller-settable status flag. Rendering necessarily
	 * changes it. Compare every other bit, including O_NONBLOCK, exactly. */
	if (flags >= 0) flags &= ~0x00010000;
#endif
	return flags;
}

int main(int argc, char **argv)
{
	sigset_t before, after;
	static const int signals[] = {SIGWINCH, SIGTERM, SIGHUP, SIGQUIT, SIGINT, SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT};
	struct sigaction actions[ST_ARRAY_LEN(signals)];
	int descriptors[256], status_flags[256];
	for (int i = 0; i < 256; i++) {
		descriptors[i] = fcntl(i, F_GETFD);
		status_flags[i] = status_flags_of(i);
	}
	pthread_sigmask(SIG_SETMASK, NULL, &before);
	for (size_t i = 0; i < ST_ARRAY_LEN(signals); i++) sigaction(signals[i], NULL, &actions[i]);
	int rc = cmd_attach(argc, argv);
	pthread_sigmask(SIG_SETMASK, NULL, &after);
	int bad = 0;
	int public_flags = SA_RESTART | SA_SIGINFO | SA_RESETHAND | SA_NODEFER | SA_ONSTACK;
	for (size_t i = 0; i < ST_ARRAY_LEN(signals); i++) {
		struct sigaction action;
		sigaction(signals[i], NULL, &action);
		bad |= action.sa_handler != actions[i].sa_handler || (action.sa_flags & public_flags) != (actions[i].sa_flags & public_flags);
		for (int sig = 1; sig < NSIG; sig++) bad |= sigismember(&action.sa_mask, sig) != sigismember(&actions[i].sa_mask, sig);
	}
	for (int sig = 1; sig < NSIG; sig++)
		bad |= sigismember(&before, sig) != sigismember(&after, sig);
	for (int i = 0; i < 256; i++) {
		int descriptor = fcntl(i, F_GETFD), flags = status_flags_of(i);
		if (descriptors[i] != descriptor || status_flags[i] != flags) {
			fprintf(stderr, "attach fixture: fd %d flags %x/%x -> %x/%x\n", i,
			        descriptors[i], status_flags[i], descriptor, flags);
			bad = 1;
		}
	}
	sigset_t set; sigemptyset(&set); sigaddset(&set, SIGWINCH);
	st_signals *source = st_signals_new(&set);
	if (!source || st_signals_close(source, true) < 0) bad = 1;
	if (bad) {
		fputs("attach fixture: leaked descriptors or signal ownership/mask/disposition\n", stderr);
		return 99;
	}
	return rc;
}
