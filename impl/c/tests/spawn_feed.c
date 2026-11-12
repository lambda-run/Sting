/* spawn_feed: live regression for spawn_shell's cmdR feed. The guest
 * broker grants ch1 send credit one window (~64 KiB) at a time, so a feed
 * larger than that has to pause on zero credit — and the only way credit
 * refills is the exec poll receiving a re-grant. The old loop `continue`d
 * past that poll whenever cmdR stayed readable, livelocking on
 * level-triggered POLLIN with send_credit permanently 0. This drives
 * FEED_TOTAL through st_sandbox_spawn's fds[3] pipe: on the old code it
 * stalls until the alarm; on the fix the guest `cat` drains it and the
 * FEEDOK marker comes back. Needs the deployed vmvz broker and identity
 * (like hammer_conn); exits 77 to skip when the sandbox cannot be made. */
#include "sting/sandbox.h"
#include "sting/loop.h"
#include "sting/base.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define FEED_TOTAL (256 * 1024)
#define FEED_CHUNK 8192
#define TIMEOUT_SEC 120

static void expire(int sig)
{
	(void)sig;
	fprintf(stderr, "spawn_feed: timed out (feed livelocked)\n");
	_exit(2);
}

int main(void)
{
	signal(SIGALRM, expire);
	alarm(TIMEOUT_SEC);

	char dir[] = "/tmp/spawn-feed-XXXXXX";
	if (!mkdtemp(dir)) {
		perror("mkdtemp");
		return 1;
	}
	st_sandbox *sb = st_sandbox_new(dir, NULL);
	if (!sb) {
		fprintf(stderr, "spawn_feed: skip: %s\n", st_errmsg());
		return 77;
	}
	int cmd[2], out[2];
	if (pipe(cmd) < 0 || pipe(out) < 0) {
		perror("pipe");
		return 1;
	}
	fcntl(cmd[1], F_SETFL, O_NONBLOCK);
	fcntl(out[0], F_SETFL, O_NONBLOCK);

	char *argv[] = {"sh", "-c", "cat >/dev/null; echo FEEDOK", NULL};
	int fds[4] = {-1, out[1], -1, cmd[0]};
	pid_t pid = st_sandbox_spawn(sb, argv, NULL, NULL, fds, 4, false, false);
	close(out[1]);
	close(cmd[0]);
	if (pid < 0) {
		fprintf(stderr, "spawn_feed: spawn: %s\n", st_errmsg());
		return 1;
	}

	/* Feed FEED_TOTAL through cmdW while draining guest stdout. */
	char chunk[FEED_CHUNK], obuf[8192];
	memset(chunk, 'x', sizeof chunk);
	size_t sent = 0, got = 0;
	bool eof = false, saw = false;
	while (!eof || out[0] >= 0) {
		struct pollfd pf[2] = {
			{cmd[1], !eof ? POLLOUT : 0, 0},
			{out[0], POLLIN, 0},
		};
		if (poll(pf, 2, -1) < 0 && errno != EINTR)
			break;
		if (!eof && (pf[0].revents & POLLOUT)) {
			size_t n = FEED_TOTAL - sent < sizeof chunk ? FEED_TOTAL - sent : sizeof chunk;
			ssize_t w = write(cmd[1], chunk, n);
			if (w > 0) {
				sent += (size_t)w;
				if (sent == FEED_TOTAL) {
					close(cmd[1]);
					eof = true;
				}
			} else if (w < 0 && errno != EAGAIN && errno != EINTR) {
				break;
			}
		}
		if (pf[0].revents & (POLLERR | POLLHUP))
			eof = true;
		if (out[0] >= 0 && (pf[1].revents & (POLLIN | POLLHUP))) {
			ssize_t r = read(out[0], obuf, sizeof obuf);
			if (r > 0) {
				got += (size_t)r;
				if (memmem(obuf, (size_t)r, "FEEDOK", 6))
					saw = true;
			} else if (r == 0 || (r < 0 && errno != EAGAIN && errno != EINTR)) {
				close(out[0]);
				out[0] = -1;
			}
		}
	}
	if (cmd[1] >= 0)
		close(cmd[1]);
	if (out[0] >= 0)
		close(out[0]);

	int ws = 0;
	while (st_wait_child(pid, &ws, 0) < 0 && errno == EINTR) {
	}
	st_sandbox_free(sb);

	fprintf(stderr, "spawn_feed: sent=%zu got=%zu saw=%d status=%d\n", sent, got, saw,
		WIFEXITED(ws) ? WEXITSTATUS(ws) : -1);
	if (sent != FEED_TOTAL || !saw || !WIFEXITED(ws) || WEXITSTATUS(ws) != 0) {
		fprintf(stderr, "spawn_feed: FAIL\n");
		return 1;
	}
	printf("spawn_feed: ok\n");
	return 0;
}
