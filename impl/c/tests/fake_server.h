/* fake_server.h - scripted loopback HTTP server for client tests.
 *
 * A helper thread accepts one connection per scripted response, records the
 * request (head + Content-Length body), then writes the response in chunks
 * of `chunk` bytes with `pause_us` between them so the client sees
 * fragmented reads. `hold` keeps the connection open after writing until the
 * client closes it. Included by tests/test_http.c and tests/test_llm.c.
 */
#ifndef STING_TEST_FAKE_SERVER_H
#define STING_TEST_FAKE_SERVER_H
#include "platform.h"

#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

#define FS_MAX 8
/* FS(data, chunk, pause_us, hold[, eager]) */
#define FS(...) FS_(__VA_ARGS__, false)
#define FS_(d, c, p, h, e, ...) ((fs_resp){.data = (d), .chunk = (c), .pause_us = (p), .hold = (h), .eager = (e)})

typedef struct {
	const char *data;
	size_t chunk;
	int pause_us;
	bool hold;
	bool eager; /* answer after the first read (non-HTTP peers, e.g. TLS) */
} fs_resp;

typedef struct {
	int lfd, port;
	pthread_t th;
	fs_resp resp[FS_MAX];
	int nresp;
	int served; /* connections accepted */
	char *req[FS_MAX];
	size_t req_n[FS_MAX];
} fake_server;

static size_t fs_content_length(const char *head)
{
	const char *p = head;
	while ((p = strchr(p, '\n'))) {
		p++;
		if (!strncasecmp(p, "content-length:", 15))
			return (size_t)strtoul(p + 15, NULL, 10);
	}
	return 0;
}

static void *fs_thread(void *ud)
{
	fake_server *s = ud;
	for (int i = 0; i < s->nresp; i++) {
		struct pollfd pfd = {s->lfd, POLLIN, 0};
		if (poll(&pfd, 1, 15000) <= 0)
			return NULL;
		int fd = accept(s->lfd, NULL, NULL);
		if (fd < 0)
			return NULL;
		/* counted on accept: a client that got its response has been counted */
		__atomic_store_n(&s->served, i + 1, __ATOMIC_SEQ_CST);
		int one = 1;
		setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
		size_t cap = 1 << 16, n = 0;
		char *buf = malloc(cap + 1);
		size_t need = 0;
		for (;;) {
			if (n == cap) {
				cap *= 2;
				buf = realloc(buf, cap + 1);
			}
			ssize_t r = read(fd, buf + n, cap - n);
			if (r <= 0)
				break;
			n += (size_t)r;
			buf[n] = '\0';
			char *e = strstr(buf, "\r\n\r\n");
			if (e && !need)
				need = (size_t)(e - buf) + 4 + fs_content_length(buf);
			if ((need && n >= need) || s->resp[i].eager)
				break;
		}
		buf[n] = '\0';
		s->req[i] = buf;
		s->req_n[i] = n;
		const fs_resp *rp = &s->resp[i];
		size_t len = rp->data ? strlen(rp->data) : 0, off = 0;
		while (off < len) {
			size_t k = rp->chunk && rp->chunk < len - off ? rp->chunk : len - off;
			ssize_t w = send(fd, rp->data + off, k, MSG_NOSIGNAL);
			if (w <= 0)
				break;
			off += (size_t)w;
			if (rp->pause_us && off < len)
				usleep((useconds_t)rp->pause_us);
		}
		if (rp->hold) {
			char tmp[256];
			while (read(fd, tmp, sizeof tmp) > 0)
				;
		}
		close(fd);
	}
	return NULL;
}

/* Bind 127.0.0.1:0 (no thread yet: safe to fork afterwards). */
static int fs_listen(fake_server *s)
{
	s->lfd = st_socket_cloexec(AF_INET, SOCK_STREAM, 0, false);
	struct sockaddr_in sa = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
	socklen_t sl = sizeof sa;
	if (bind(s->lfd, (struct sockaddr *)&sa, sizeof sa) < 0 || listen(s->lfd, 8) < 0 ||
	    getsockname(s->lfd, (struct sockaddr *)&sa, &sl) < 0)
		return -1;
	s->port = ntohs(sa.sin_port);
	return 0;
}

/* Serve s->resp[0..nresp) on the helper thread. */
static int fs_run(fake_server *s)
{
	return pthread_create(&s->th, NULL, fs_thread, s) ? -1 : 0;
}

static int fs_start(fake_server *s)
{
	return fs_listen(s) < 0 ? -1 : fs_run(s);
}

static void fs_stop(fake_server *s)
{
	shutdown(s->lfd, SHUT_RDWR);
	pthread_join(s->th, NULL);
	close(s->lfd);
	for (int i = 0; i < FS_MAX; i++)
		free(s->req[i]);
	memset(s, 0, sizeof *s);
}

#endif
