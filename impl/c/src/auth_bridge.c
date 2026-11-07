/* Native public host-auth PTY client. No credential resolution or helper exec.
 * One CLI invocation owns its socket, DNS child, signal guards and raw terminal.
 * The host's complete registry remains the only provider membership authority. */
#include "sting/auth_helper.h"
#include "sting/json.h"
#include "sting/signals.h"
#include "sting/term.h"
#include "platform.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#define BRIDGE_MAX (1u << 20)
struct bridge {
	int fd, interrupted;
	bool resize, output_waiting, signal_error;
	int64_t deadline;
	st_tls *tls;
	st_signals *signals;
	st_loop *loop;
	st_out *output;
};

static int bridge_signals(struct bridge *b)
{
	int sig, rc;
	while ((rc = st_signals_next(b->signals, &sig)) == 1) {
		if (sig == SIGWINCH) b->resize = true;
		else if (!b->interrupted) b->interrupted = sig;
	}
	if (rc < 0) b->signal_error = true;
	return rc;
}

static int bridge_wait_until(struct bridge *b, int fd, short events, int64_t deadline)
{
	for (;;) {
		if (bridge_signals(b) < 0) return -1;
		if (b->interrupted) { errno = EINTR; return -1; }
		int timeout = -1;
		if (deadline) {
			int64_t remaining = deadline - st_mono_ns();
			if (remaining <= 0) { errno = ETIMEDOUT; return -1; }
			timeout = (int)((remaining + 999999) / 1000000);
		}
		struct pollfd p[2] = {{.fd = fd, .events = events}, {.fd = st_signals_fd(b->signals), .events = POLLIN}};
		int rc = poll(p, 2, timeout);
		if (rc < 0 && errno == EINTR) continue;
		if (rc < 0) return -1;
		if (p[1].revents) continue;
		if (p[0].revents & POLLNVAL) { errno = EBADF; return -1; }
		if (p[0].revents) return 0;
	}
}

static int bridge_wait(struct bridge *b, int fd, short events)
{
	return bridge_wait_until(b, fd, events, b->deadline);
}

static bool clean_text(const char *s)
{
	for (; *s; s++) if ((unsigned char)*s < 32 || (unsigned char)*s == 127) return false;
	return true;
}

static bool provider_argument(const char *s)
{
	size_t n = strlen(s);
	if (!n || n > 128) return false;
	for (size_t i = 0; i < n; i++) {
		unsigned char c = (unsigned char)s[i];
		bool alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
		if (!alnum && (!i || (c != '.' && c != '_' && c != '-'))) return false;
	}
	return true;
}

static int bridge_arguments(size_t count, const char *const args[])
{
	if (!count || count > 12) goto invalid;
	const char *cmd = args[0];
	bool login = !strcmp(cmd, "login"), logout = !strcmp(cmd, "logout");
	bool optional = !strcmp(cmd, "accounts") || !strcmp(cmd, "check");
	if (!login && !logout && !optional && strcmp(cmd, "providers") && strcmp(cmd, "usage")) goto invalid;
	unsigned seen = 0, positional = 0;
	for (size_t i = 1; i < count; i++) {
		const char *arg = args[i];
		if (!clean_text(arg)) goto invalid;
		unsigned bit = 0;
		if (!strcmp(arg, "--json")) bit = 1;
		else if (login && !strcmp(arg, "--headless")) bit = 2;
		else if (logout && !strcmp(arg, "--all")) bit = 4;
		else if (logout && !strcmp(arg, "--account")) {
			bit = 8;
			if (++i >= count) goto invalid;
			const char *account = args[i];
			if (!*account || *account == '-' || strlen(account) > 256 || !clean_text(account) || strpbrk(account, "/\\")) goto invalid;
		} else {
			if (!(login || logout || optional) || !provider_argument(arg) || ++positional > 1) goto invalid;
			continue;
		}
		if (seen & bit) goto invalid;
		seen |= bit;
	}
	if ((login || logout) && positional != 1) goto invalid;
	if ((seen & 12) == 12) goto invalid;
	return 0;
invalid:
	st_seterr("auth bridge: only semantic providers/accounts/login/logout/usage/check arguments are permitted");
	return -1;
}

static int random_bytes(unsigned char *p, size_t n)
{
	return st_random_bytes(p, n);
}

struct bridge_address { socklen_t n; struct sockaddr_storage address; };

/* DNS runs in a short-lived native child so a stuck platform resolver cannot
 * retain a connection owner after SIGINT/SIGTERM. No shell/package is launched.
 * This is a CLI-only API, before worker threads are started. */
static int bridge_connect(struct bridge *b, const st_url *url)
{
	/* Reserve the DNS child's PID until our own wait. An ignored/custom
	 * SIGCHLD or auto-reaping policy could let kill() target a reused PID. */
	struct sigaction child_action;
	if (sigaction(SIGCHLD, NULL, &child_action) < 0 || child_action.sa_handler != SIG_DFL || (child_action.sa_flags & SA_NOCLDWAIT)) {
		errno = EBUSY;
		st_seterr("auth bridge: exclusive waitable DNS child ownership required");
		return -1;
	}
	int pipefd[2];
	if (st_pipe_cloexec(pipefd) < 0) return -1;
	pid_t pid = fork();
	if (!pid) {
		close(pipefd[0]);
		close(st_signals_fd(b->signals));
		signal(SIGINT, SIG_DFL); signal(SIGTERM, SIG_DFL); signal(SIGPIPE, SIG_DFL);
		signal(SIGHUP, SIG_DFL); signal(SIGWINCH, SIG_DFL);
		sigset_t empty; sigemptyset(&empty); pthread_sigmask(SIG_SETMASK, &empty, NULL);
		struct addrinfo hints = {.ai_socktype = SOCK_STREAM, .ai_family = AF_UNSPEC}, *addresses = NULL;
		if (!getaddrinfo(url->host, url->port, &hints, &addresses)) {
			unsigned count = 0;
			for (struct addrinfo *a = addresses; a && count < 64; a = a->ai_next) {
				if (a->ai_addrlen > sizeof(struct sockaddr_storage)) continue;
				struct bridge_address record = {.n = a->ai_addrlen};
				memcpy(&record.address, a->ai_addr, a->ai_addrlen);
				const char *p = (const char *)&record; size_t left = sizeof record;
				while (left) { ssize_t n = write(pipefd[1], p, left); if (n < 0 && errno == EINTR) continue; if (n <= 0) _exit(1); p += n; left -= (size_t)n; }
				count++;
			}
			freeaddrinfo(addresses);
		}
		close(pipefd[1]); _exit(0);
	}
	close(pipefd[1]);
	if (pid < 0) { close(pipefd[0]); return -1; }
	struct bridge_address addresses[64]; size_t bytes = 0;
	while (bytes < sizeof addresses && !b->interrupted) {
		if (bridge_wait(b, pipefd[0], POLLIN) < 0) break;
		ssize_t n = read(pipefd[0], (char *)addresses + bytes, sizeof addresses - bytes);
		if (n < 0 && errno == EINTR) continue;
		if (n <= 0) break;
		bytes += (size_t)n;
	}
	close(pipefd[0]);
	/* SIGKILL is only for our resolver child, never the host engine. */
	kill(pid, SIGKILL);
	while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
	for (size_t i = 0; i < bytes / sizeof addresses[0] && !b->interrupted; i++) {
		if (st_mono_ns() >= b->deadline) break;
		struct bridge_address *a = &addresses[i];
		if (a->n > sizeof a->address) continue;
		int fd = st_socket_cloexec(a->address.ss_family, SOCK_STREAM, 0, true);
		if (fd < 0) continue;
		int rc = connect(fd, (struct sockaddr *)&a->address, a->n);
		if (!rc) return fd;
		if (errno == EINPROGRESS && !bridge_wait(b, fd, POLLOUT)) {
			int error = 0; socklen_t n = sizeof error;
			if (!getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &n) && !error) return fd;
		}
		close(fd);
	}
	st_seterr("auth bridge: DNS or TCP connection failed");
	return -1;
}

static short bridge_want(struct bridge *b, short plain)
{
	return b->tls ? (st_tls_want(b->tls) == ST_EV_WRITE ? POLLOUT : POLLIN) : plain;
}

static ssize_t bridge_read(struct bridge *b, void *p, size_t n)
{
	if (b->tls) return st_tls_read(b->tls, p, n);
	ssize_t rc = recv(b->fd, p, n, 0);
	if (rc < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return ST_IO_AGAIN;
	return rc;
}

static int bridge_send(struct bridge *b, const void *data, size_t n)
{
	const char *p = data;
	int64_t deadline = b->deadline ? b->deadline : st_mono_ns() + 5000000000LL;
	while (n && !b->interrupted) {
		ssize_t rc = b->tls ? st_tls_write(b->tls, p, n) : send(b->fd, p, n, MSG_NOSIGNAL);
		if (rc == ST_IO_AGAIN || (rc < 0 && !b->tls && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))) {
			if (bridge_wait_until(b, b->fd, bridge_want(b, POLLOUT), deadline) < 0) return -1;
			continue;
		}
		if (rc <= 0) return -1;
		p += rc; n -= (size_t)rc;
	}
	return n ? -1 : 0;
}

/* Consumes owned JSON/ping payload bytes: masking needs no scratch allocation. */
static int bridge_frame(struct bridge *b, unsigned op, void *data, size_t n)
{
	if (n > BRIDGE_MAX) return -1;
	unsigned char header[14] = {0x80 | op}; size_t hn = 2;
	if (n < 126) header[1] = 0x80 | n;
	else if (n <= 65535) { header[1] = 0xfe; header[2] = n >> 8; header[3] = n; hn = 4; }
	else { header[1] = 0xff; for (size_t i = 0; i < 8; i++) header[2+i] = (uint64_t)n >> (56 - i*8); hn = 10; }
	if (random_bytes(header + hn, 4) < 0) return -1;
	unsigned char *payload = data;
	for (size_t i = 0; i < n; i++) payload[i] ^= header[hn + i%4];
	int rc = bridge_send(b, header, hn + 4);
	return rc ? rc : bridge_send(b, payload, n);
}

static bool contains_token(char *value, const char *token)
{
	while (value) {
		char *comma = strchr(value, ','); if (comma) *comma = 0;
		while (*value == ' ' || *value == '\t') value++;
		char *end = value + strlen(value); while (end > value && (end[-1] == ' ' || end[-1] == '\t')) *--end = 0;
		if (!strcasecmp(value, token)) return true;
		value = comma ? comma + 1 : NULL;
	}
	return false;
}

static int bridge_upgrade(struct bridge *b, const st_url *url, const char *authority, const char *token)
{
	if (url->tls) {
		b->tls = st_tls_client(b->fd, url->host);
		if (!b->tls) return -1;
		int rc;
		while ((rc = st_tls_handshake(b->tls)) == ST_IO_AGAIN) if (bridge_wait(b, b->fd, bridge_want(b, POLLIN)) < 0) return -1;
		if (rc < 0) return -1;
	}
	unsigned char nonce[16], digest[20];
	if (random_bytes(nonce, sizeof nonce) < 0) return -1;
	st_buf key = {0}, accept_source = {0}, accept = {0}, request = {0};
	st_b64_encode(&key, nonce, sizeof nonce);
	st_buf_put(&accept_source, key.p, key.n);
	st_buf_puts(&accept_source, "258EAFA5-E914-47DA-95CA-C5AB0DC85B11");
	int rc = st_digest(ST_SHA1, accept_source.p, accept_source.n, digest);
	if (!rc) st_b64_encode(&accept, digest, sizeof digest);
	st_buf_printf(&request, "GET %s HTTP/1.1\r\nHost: %s\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: %s\r\nAuthorization: Bearer %s\r\n\r\n", url->path, authority, key.p, token);
	if (!rc) rc = bridge_send(b, request.p, request.n);
	st_secure_zero(request.p, request.n); st_buf_free(&request); st_buf_free(&key); st_buf_free(&accept_source);
	st_buf head = {0};
	while (!rc && head.n < 32768) {
		char c; ssize_t n = bridge_read(b, &c, 1);
		if (n == ST_IO_AGAIN) { rc = bridge_wait(b, b->fd, bridge_want(b, POLLIN)); continue; }
		if (n <= 0) { rc = -1; break; }
		st_buf_put(&head, &c, 1);
		if (head.n >= 4 && !memcmp(head.p + head.n - 4, "\r\n\r\n", 4)) break;
	}
	bool upgrade = false, connection = false, accepted = false;
	if (!rc && head.n >= 4 && !memcmp(head.p + head.n - 4, "\r\n\r\n", 4)) {
		char *line = head.p, *end = strstr(line, "\r\n");
		if (!end || strncmp(line, "HTTP/1.1 101 ", 13)) rc = -1;
		else {
			line = end + 2;
			while (*line && (end = strstr(line, "\r\n")) && end != line) {
				*end = 0; char *colon = strchr(line, ':');
				if (!colon) { rc = -1; break; }
				*colon++ = 0; while (*colon == ' ' || *colon == '\t') colon++;
				char *tail = colon + strlen(colon); while (tail > colon && (tail[-1] == ' ' || tail[-1] == '\t')) *--tail = 0;
				if (!strcasecmp(line, "Upgrade")) { if (upgrade || strcasecmp(colon, "websocket")) rc = -1; upgrade = true; }
				else if (!strcasecmp(line, "Connection")) connection |= contains_token(colon, "upgrade");
				else if (!strcasecmp(line, "Sec-WebSocket-Accept")) { if (accepted || strcmp(colon, accept.p)) rc = -1; accepted = true; }
				else if (!strcasecmp(line, "Sec-WebSocket-Extensions") || !strcasecmp(line, "Sec-WebSocket-Protocol")) rc = -1;
				line = end + 2;
			}
		}
	} else rc = -1;
	st_buf_free(&head); st_buf_free(&accept);
	if (rc || !upgrade || !connection || !accepted) { st_seterr("auth bridge: rejected or invalid WebSocket upgrade"); return -1; }
	return 0;
}

static void bridge_dimensions(unsigned *cols, unsigned *rows)
{
	struct winsize size;
	*cols = 80; *rows = 24;
	if (!ioctl(STDOUT_FILENO, TIOCGWINSZ, &size)) { if (size.ws_col) *cols = size.ws_col; if (size.ws_row) *rows = size.ws_row; }
}

static int bridge_json(struct bridge *b, st_buf *json)
{
	int rc = bridge_frame(b, 1, json->p, json->n);
	st_buf_free(json); return rc;
}

/* Complete stdout is delivered before its subsequent exit status. Writes are
 * bounded and cancellation-aware even if a pipe consumer stops reading. */
static void bridge_output_done(void *ud)
{
	struct bridge *b = ud;
	if (b->output_waiting) st_loop_stop(b->loop);
}

static void bridge_output_error(void *ud, int error)
{
	st_seterr("auth bridge: stdout: %s", strerror(error));
	bridge_output_done(ud);
}

static void bridge_signal_ready(st_loop *loop, int fd, uint32_t events, void *ud)
{
	struct bridge *b = ud;
	if (bridge_signals(b) < 0 || b->interrupted) st_loop_stop(loop);
}

static int bridge_output(struct bridge *b, const unsigned char *p, size_t n)
{
	st_out_write(b->output, p, n);
	st_out_flush(b->output);
	while (st_out_pending(b->output) && !b->interrupted && !b->signal_error && !st_out_error(b->output)) {
		b->output_waiting = true;
		int rc = st_loop_run(b->loop);
		b->output_waiting = false;
		if (rc < 0) return -1;
	}
	return b->interrupted || b->signal_error || st_out_error(b->output) ? -1 : 0;
}

/* Return 0 for stdout, 1 for an exit frame, -1 for malformed/error. */
static int bridge_message(struct bridge *b, const char *data, size_t n, int *code)
{
	st_arena *arena = st_arena_new(0);
	st_json *v = st_json_parse(arena, data, n);
	st_json *kind = st_json_get(v, "type");
	const char *type = st_json_str(kind); int rc = -1;
	if (type && kind->n != strlen(type)) type = NULL;
	if (type && !strcmp(type, "stdout")) {
		st_json *encoded = st_json_get(v, "data");
		if (encoded && encoded->type == ST_JSON_STRING) {
			unsigned char *decoded = st_xmalloc(st_b64_decoded_max(encoded->n) + 1);
			long bytes = st_b64_decode(encoded->s, encoded->n, decoded);
			if (bytes >= 0) rc = bridge_output(b, decoded, (size_t)bytes);
			free(decoded);
		}
	} else if (type && !strcmp(type, "exit")) {
		int64_t status;
		if (!st_json_get_int(v, "code", &status) && status >= 0 && status <= 255) { *code = (int)status; rc = 1; }
	} else if (type && !strcmp(type, "error")) {
		const char *message = st_json_get_str(v, "message");
		st_seterr("auth bridge: %s", message ? message : "host command failed");
	}
	st_arena_free(arena); return rc;
}

/* Streaming RFC6455 parser: bounded before allocating, unmasked server frames,
 * text+continuations only, control frames may interrupt a fragmented message. */
static int bridge_frames(struct bridge *b, st_buf *wire, st_buf *message, bool *fragmented, int *code)
{
	size_t offset = 0;
	while (wire->n - offset >= 2) {
		unsigned char *p = (unsigned char *)wire->p + offset;
		unsigned op = p[0] & 15; bool final = !!(p[0] & 128);
		uint64_t n = p[1] & 127; size_t hn = 2;
		if ((p[0] & 0x70) || (p[1] & 128)) return -1;
		if (n == 126) { hn = 4; if (wire->n - offset < hn) break; n = (unsigned)p[2]*256 + p[3]; if (n < 126) return -1; }
		else if (n == 127) { hn = 10; if (wire->n - offset < hn) break; n = 0; for (size_t i = 2; i < hn; i++) n = (n << 8) | p[i]; if (n <= 65535) return -1; }
		if (n > BRIDGE_MAX || (op < 8 && n > BRIDGE_MAX - message->n) || (op >= 8 && (!final || n > 125))) return -1;
		if (wire->n - offset - hn < n) break;
		unsigned char *payload = p + hn;
		if (op == 9) { if (bridge_frame(b, 10, payload, (size_t)n) < 0) return -1; }
		else if (op == 10) {}
		else if (op == 8) { st_seterr("auth bridge closed before command completion"); return -1; }
		else {
			if (op == 1) { if (*fragmented) return -1; *fragmented = true; }
			else if (op != 0 || !*fragmented) return -1;
			st_buf_put(message, payload, (size_t)n);
			if (final) {
				int rc = bridge_message(b, message->p, message->n, code);
				message->n = 0; *fragmented = false;
				if (rc) return rc;
			}
		}
		offset += hn + (size_t)n;
	}
	if (offset) { memmove(wire->p, wire->p + offset, wire->n - offset); wire->n -= offset; wire->p[wire->n] = 0; }
	return 0;
}

static int bridge_terminal(struct bridge *b, size_t count, const char *const args[])
{
	bool raw = isatty(STDIN_FILENO);
	if (raw) {
		if (st_term_saved()) { errno = EBUSY; st_seterr("auth bridge: terminal already owned"); return -1; }
		if (st_term_raw(STDIN_FILENO) < 0) return -1;
	}
	unsigned cols, rows; bridge_dimensions(&cols, &rows);
	st_buf json = {0}; st_buf_puts(&json, "{\"type\":\"start\",\"argv\":[");
	for (size_t i = 0; i < count; i++) { if (i) st_buf_puts(&json, ","); st_json_put_cstr(&json, args[i]); }
	st_buf_printf(&json, "],\"cols\":%u,\"rows\":%u}", cols, rows);
	if (bridge_json(b, &json) < 0) { if (raw) st_term_restore_modes(); return -1; }
	st_buf wire = {0}, message = {0}; bool fragmented = false, input = true;
	int code = -1; short read_events = POLLIN;
	while (bridge_signals(b) == 0 && !b->interrupted) {
		if (b->resize) {
			b->resize = false; bridge_dimensions(&cols, &rows);
			st_buf_printf(&json, "{\"type\":\"resize\",\"cols\":%u,\"rows\":%u}", cols, rows);
			if (bridge_json(b, &json) < 0) break;
		}
		/* Drain TLS's internal records before poll, which sees only kernel IO. */
		char buffer[16384]; ssize_t n = bridge_read(b, buffer, sizeof buffer);
		if (n > 0) {
			if ((size_t)n > BRIDGE_MAX + sizeof buffer + 14 - wire.n) break;
			st_buf_put(&wire, buffer, (size_t)n);
			int rc = bridge_frames(b, &wire, &message, &fragmented, &code);
			if (rc) { if (rc < 0) code = -1; break; }
			continue;
		}
		if (n != ST_IO_AGAIN) { st_seterr("auth bridge closed before command completion"); break; }
		read_events = bridge_want(b, POLLIN);
		struct pollfd fds[3] = {{.fd = b->fd, .events = read_events}, {.fd = input ? STDIN_FILENO : -1, .events = POLLIN}, {.fd = st_signals_fd(b->signals), .events = POLLIN}};
		int rc = poll(fds, 3, -1);
		if (rc < 0 && errno == EINTR) continue;
		if (rc < 0 || (fds[0].revents & POLLNVAL)) break;
		if (fds[2].revents) continue;
		if (input && fds[1].revents) {
			unsigned char bytes[4096]; ssize_t got = read(STDIN_FILENO, bytes, sizeof bytes);
			if (got < 0 && errno == EINTR) continue;
			if (got < 0) { if (errno == EAGAIN || errno == EWOULDBLOCK) continue; break; }
			if (!got) { input = false; continue; }
			st_buf_puts(&json, "{\"type\":\"stdin\",\"data\":"); st_json_put_b64(&json, bytes, (size_t)got); st_buf_puts(&json, "}");
			if (bridge_json(b, &json) < 0) break;
		}
	}
	st_buf_free(&wire); st_buf_free(&message); st_buf_free(&json);
	if (raw) st_term_restore_modes();
	return code;
}

int st_auth_bridge_cli(size_t count, const char *const args[])
{
	const char *endpoint = getenv("STING_AUTH_BRIDGE_URL"), *token = getenv("STING_AUTH_BRIDGE_TOKEN");
	if (!endpoint || !*endpoint || !token || strlen(token) < 24 || strlen(token) > 4096 || !clean_text(token) || strpbrk(token, " \t")) {
		st_seterr("auth bridge: explicit ws(s) URL and capability of 24..4096 bytes are required"); return -1;
	}
	if (bridge_arguments(count, args) < 0) return -1;
	if (isatty(STDIN_FILENO) && st_term_saved()) { errno = EBUSY; st_seterr("auth bridge: terminal already owned"); return -1; }
	if (strlen(endpoint) > 4096 || !clean_text(endpoint) || strchr(endpoint, ' ') || strchr(endpoint, '#')) { st_seterr("auth bridge: invalid URL"); return -1; }
	st_buf http = {0};
	const char *authority;
	if (!strncmp(endpoint, "ws://", 5)) { st_buf_puts(&http, "http://"); authority = endpoint + 5; }
	else if (!strncmp(endpoint, "wss://", 6)) { st_buf_puts(&http, "https://"); authority = endpoint + 6; }
	else { st_seterr("auth bridge URL must use ws(s)"); return -1; }
	st_buf_puts(&http, authority);
	st_url url;
	if (st_url_parse(http.p, &url) < 0 || atoi(url.port) < 1 || atoi(url.port) > 65535) { st_buf_free(&http); return -1; }
	char *host = st_xstrndup(authority, strcspn(authority, "/?"));
	/* Reject malformed bracket authorities rather than accepting parser leftovers. */
	if (strchr(host, '@') || (*host == '[' && strchr(host, ']') && strchr(host, ']')[1] && strchr(host, ']')[1] != ':')) { free(host); st_buf_free(&http); st_seterr("auth bridge: invalid URL authority"); return -1; }
	struct bridge b = {.fd = -1, .deadline = st_mono_ns() + 5000000000LL}; int code = -1;
	sigset_t set; sigemptyset(&set);
	sigaddset(&set, SIGINT); sigaddset(&set, SIGTERM); sigaddset(&set, SIGHUP); sigaddset(&set, SIGWINCH);
	b.signals = st_signals_new(&set);
	st_seterr("auth bridge: connection or terminal protocol failed");
	if (b.signals) {
		b.fd = bridge_connect(&b, &url);
		if (b.fd >= 0 && !bridge_upgrade(&b, &url, host, token)) {
			b.deadline = 0;
			b.loop = st_loop_new();
			b.output = st_out_new(b.loop, STDOUT_FILENO);
			st_out_protect_pipe(b.output);
			st_out_on_error(b.output, bridge_output_error, &b);
			st_out_on_drain(b.output, bridge_output_done, &b);
			if (!st_out_error(b.output) && st_loop_add_fd(b.loop, st_signals_fd(b.signals), ST_EV_READ, bridge_signal_ready, &b) == 0)
				code = bridge_terminal(&b, count, args);
		}
	}
	if (b.fd >= 0) close(b.fd);
	st_tls_free(b.tls);
	st_out_free(b.output);
	if (b.loop) { st_loop_del_fd(b.loop, st_signals_fd(b.signals)); st_loop_free(b.loop); }
	if (b.interrupted) code = 128 + b.interrupted;
	if (b.signals && st_signals_close(b.signals, true) < 0) code = -1;
	free(host); st_buf_free(&http); return code;
}
