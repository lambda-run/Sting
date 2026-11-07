/* Isolated public terminal protocol tests. No Bun helper, real grants or stores. */
#include "sting/auth_helper.h"
#include "sting/json.h"
#include "platform.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); failures++; } } while (0)
#define REQUIRE(c) do { if (!(c)) _exit(80); } while (0)
static const char capability[] = "isolated-native-bridge-capability";

static int full(int fd, void *data, size_t n, bool writing)
{
	char *p = data;
	while (n) {
		ssize_t rc = writing ? write(fd, p, n) : read(fd, p, n);
		if (rc < 0 && errno == EINTR) continue;
		if (rc <= 0) return -1;
		p += rc; n -= (size_t)rc;
	}
	return 0;
}

static void send_frame(int fd, unsigned op, bool final, const char *payload, size_t n)
{
	REQUIRE(n < 126);
	unsigned char head[2] = {op | (final ? 128 : 0), n};
	REQUIRE(!full(fd, head, sizeof head, true));
	REQUIRE(!full(fd, (void *)payload, n, true));
}

static unsigned read_frame(int fd, st_buf *payload)
{
	unsigned char h[2], mask[4];
	REQUIRE(!full(fd, h, 2, false)); REQUIRE((h[0] & 128) && (h[1] & 128));
	size_t n = h[1] & 127;
	if (n == 126) { unsigned char ext[2]; REQUIRE(!full(fd, ext, 2, false)); n = (unsigned)ext[0]*256 + ext[1]; }
	REQUIRE(n <= 65535 && n != 127); REQUIRE(!full(fd, mask, 4, false));
	char *p = st_xmalloc(n + 1); REQUIRE(!full(fd, p, n, false));
	for (size_t i = 0; i < n; i++) p[i] ^= mask[i%4];
	st_buf_put(payload, p, n); free(p); return h[0] & 15;
}

enum scenario { COMPLETE, PREMATURE, MASKED, CONNECT_SIGNAL, OPEN_SIGNAL };

static void server(int listener, enum scenario scenario)
{
	alarm(10);
	int fd = st_accept_cloexec(listener, false); REQUIRE(fd >= 0); close(listener);
	st_buf head = {0};
	while (head.n < 32768) {
		char c; REQUIRE(!full(fd, &c, 1, false)); st_buf_put(&head, &c, 1);
		if (head.n >= 4 && !memcmp(head.p + head.n - 4, "\r\n\r\n", 4)) break;
	}
	REQUIRE(strstr(head.p, "GET /auth/terminal HTTP/1.1\r\n"));
	REQUIRE(strstr(head.p, "Authorization: Bearer isolated-native-bridge-capability\r\n"));
	char *key = strstr(head.p, "Sec-WebSocket-Key: "); REQUIRE(key); key += strlen("Sec-WebSocket-Key: ");
	char *end = strstr(key, "\r\n"); REQUIRE(end); *end = 0;
	if (scenario == CONNECT_SIGNAL) {
		REQUIRE(!kill(getppid(), SIGTERM)); char c; REQUIRE(read(fd, &c, 1) == 0); close(fd); _exit(0);
	}
	st_buf source = {0}, accept = {0}, response = {0}; unsigned char hash[20];
	st_buf_puts(&source, key); st_buf_puts(&source, "258EAFA5-E914-47DA-95CA-C5AB0DC85B11");
	REQUIRE(!st_digest(ST_SHA1, source.p, source.n, hash)); st_b64_encode(&accept, hash, sizeof hash);
	st_buf_printf(&response, "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: keep-alive, Upgrade\r\nSec-WebSocket-Accept: %s\r\n\r\n", accept.p);
	REQUIRE(!full(fd, response.p, response.n, true));
	st_buf start = {0}; REQUIRE(read_frame(fd, &start) == 1);
	st_arena *arena = st_arena_new(0); st_json *v = st_json_parse(arena, start.p, start.n);
	REQUIRE(v && !strcmp(st_json_get_str(v, "type"), "start"));
	st_json *args = st_json_get(v, "argv"); REQUIRE(args && args->type == ST_JSON_ARRAY && args->n == 2);
	REQUIRE(!strcmp(st_json_str(args->child), "providers") && !strcmp(st_json_str(args->child->next), "--json"));
	if (scenario == OPEN_SIGNAL) {
		REQUIRE(!kill(getppid(), SIGINT)); char c; REQUIRE(read(fd, &c, 1) == 0); close(fd); _exit(0);
	}
	if (scenario == PREMATURE) { close(fd); _exit(0); }
	if (scenario == MASKED) { unsigned char bad[] = {0x81, 0x80}; REQUIRE(!full(fd, bad, sizeof bad, true)); close(fd); _exit(0); }
	const char output[] = "{\"type\":\"stdout\",\"data\":\"Zml4dHVyZS1uYXRpdmUK\"}";
	send_frame(fd, 1, false, output, 12); send_frame(fd, 9, true, "ping", 4);
	st_buf pong = {0}; REQUIRE(read_frame(fd, &pong) == 10 && pong.n == 4 && !memcmp(pong.p, "ping", 4));
	send_frame(fd, 0, true, output + 12, strlen(output) - 12);
	const char exit_message[] = "{\"type\":\"exit\",\"code\":7}";
	send_frame(fd, 1, true, exit_message, strlen(exit_message));
	char c; REQUIRE(read(fd, &c, 1) == 0); close(fd); _exit(0);
}

static void exercise(enum scenario scenario)
{
	int listener = st_socket_cloexec(AF_INET, SOCK_STREAM, 0, false); CHECK(listener >= 0); if (listener < 0) return;
	struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
	CHECK(!bind(listener, (struct sockaddr *)&addr, sizeof addr)); CHECK(!listen(listener, 1));
	socklen_t size = sizeof addr; CHECK(!getsockname(listener, (struct sockaddr *)&addr, &size));
	char url[128]; snprintf(url, sizeof url, "ws://127.0.0.1:%u/auth/terminal", ntohs(addr.sin_port));
	setenv("STING_AUTH_BRIDGE_URL", url, 1); setenv("STING_AUTH_BRIDGE_TOKEN", capability, 1);
	/* Helper lookup must never be reached in explicit bridge mode. */
	setenv("STING_AUTH_HELPER", "/must-not-launch-a-helper", 1);
	pid_t pid = fork(); CHECK(pid >= 0); if (!pid) server(listener, scenario); close(listener); if (pid < 0) return;
	int saved_in = dup(STDIN_FILENO), saved_out = dup(STDOUT_FILENO), capture[2]; CHECK(!pipe(capture));
	int empty = open("/dev/null", O_RDONLY | O_CLOEXEC); CHECK(empty >= 0);
	CHECK(dup2(empty, STDIN_FILENO) >= 0); close(empty); CHECK(dup2(capture[1], STDOUT_FILENO) >= 0); close(capture[1]);
	const char *args[] = {"providers", "--json"};
	int code = st_auth_cli(2, args);
	CHECK(dup2(saved_in, STDIN_FILENO) >= 0); close(saved_in); CHECK(dup2(saved_out, STDOUT_FILENO) >= 0); close(saved_out);
	char output[128] = {0}; ssize_t n = read(capture[0], output, sizeof output - 1); close(capture[0]);
	if (scenario == COMPLETE) { CHECK(code == 7); CHECK(n == 15 && !strcmp(output, "fixture-native\n")); }
	else if (scenario == CONNECT_SIGNAL) CHECK(code == 143);
	else if (scenario == OPEN_SIGNAL) CHECK(code == 130);
	else CHECK(code == 1);
	int status = 0; CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
	errno = 0; CHECK(waitpid(-1, &status, WNOHANG) == -1 && errno == ECHILD);
}

int main(void)
{
	alarm(60);
	exercise(COMPLETE); exercise(PREMATURE); exercise(MASKED); exercise(CONNECT_SIGNAL); exercise(OPEN_SIGNAL);
	setenv("STING_AUTH_BRIDGE_URL", "ws://127.0.0.1:1/auth/terminal", 1);
	const char *private_args[] = {"resolve", "fake-provider"}; CHECK(st_auth_cli(2, private_args) == 1);
	const char *flags[] = {"logout", "fake-provider", "--all", "--account", "id"}; CHECK(st_auth_cli(5, flags) == 1);
	const char *injection[] = {"logout", "fake-provider", "--account", "../id"}; CHECK(st_auth_cli(4, injection) == 1);
	setenv("STING_AUTH_BRIDGE_TOKEN", "bad\r\ncapability-injection-value", 1);
	const char *public_args[] = {"providers"}; CHECK(st_auth_cli(1, public_args) == 1);
	unsetenv("STING_AUTH_BRIDGE_URL"); unsetenv("STING_AUTH_BRIDGE_TOKEN"); unsetenv("STING_AUTH_HELPER");
	if (!failures) puts("native auth bridge boundaries: ok");
	return failures ? 1 : 0;
}
