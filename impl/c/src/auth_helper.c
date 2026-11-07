/* Bundled sting-auth commands and owned capability-protected loopback gateways. */
#include "sting/auth_helper.h"
#include "sting/json.h"
#include "sting/config.h"
#include "platform.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;
#define CAPTURE_MAX (8u << 20)
struct st_auth_gateway { pid_t pid; int input; char *url; char token[4097]; };

static int helper_path(char path[PATH_MAX])
{
	const char *override = getenv("STING_AUTH_HELPER");
	if (override && *override) {
		if (strlen(override) >= PATH_MAX) { st_seterr("auth helper path is too long"); return -1; }
		strcpy(path, override);
		return 0;
	}
	if (st_executable_path(path, PATH_MAX) < 0) { st_seterr("auth helper: cannot resolve executable path"); return -1; }
	char *slash = strrchr(path, '/');
	if (!slash || (size_t)(slash - path) + sizeof "/sting-auth" > PATH_MAX) {
		st_seterr("auth helper: invalid executable path"); return -1;
	}
	strcpy(slash, "/sting-auth");
	return 0;
}

static char **helper_argv(char *path, size_t count, const char *const args[])
{
	if (count > 128) { st_seterr("auth helper: too many arguments"); return NULL; }
	char **argv = st_xcalloc(count + 2, sizeof *argv);
	argv[0] = path;
	for (size_t i = 0; i < count; i++) argv[i + 1] = (char *)args[i];
	return argv;
}

static int64_t monotonic_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* Child is a process-group leader so cancellation also owns descendants. */
static void terminate(pid_t pid)
{
	if (pid <= 0) return;
	kill(-pid, SIGTERM);
	int64_t until = monotonic_ms() + 1000;
	int status;
	for (;;) {
		pid_t r = waitpid(pid, &status, WNOHANG);
		if (r == pid || (r < 0 && errno == ECHILD)) return;
		if (monotonic_ms() >= until) break;
		struct timespec nap = {.tv_nsec = 10000000};
		nanosleep(&nap, NULL);
	}
	kill(-pid, SIGKILL);
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
}

static int capture_pipe(int fd[2])
{
	if (st_pipe_cloexec(fd) < 0)
		return -1;
	/* File actions must not overwrite a source descriptor when stdio was closed. */
	for (size_t i = 0; i < 2; i++) {
		if (fd[i] <= STDERR_FILENO) {
			int moved = fcntl(fd[i], F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
			if (moved < 0) {
				int error = errno;
				close(fd[0]); close(fd[1]); errno = error;
				return -1;
			}
			close(fd[i]);
			fd[i] = moved;
		}
	}
	return 0;
}

pid_t st_auth_helper_spawn(size_t count, const char *const args[], int *output,
	int *input, const char *private_name, const char *private_value)
{
	char path[PATH_MAX];
	if (helper_path(path) < 0)
		return -1;
	char **argv = helper_argv(path, count, args);
	if (!argv)
		return -1;
	size_t nenv = 0;
	while (environ[nenv])
		nenv++;
	char **env = st_xcalloc(nenv + 3, sizeof *env);
	size_t n = 0;
	size_t private_key_n = private_name ? strlen(private_name) : 0;
	for (size_t i = 0; i < nenv; i++) {
		if (!strncmp(environ[i], "STING_AUTH_IMPORT_LEGACY=", sizeof "STING_AUTH_IMPORT_LEGACY=" - 1))
			continue;
		if (private_key_n && !strncmp(environ[i], private_name, private_key_n) && environ[i][private_key_n] == '=')
			continue;
		env[n++] = environ[i];
	}
	env[n++] = "STING_AUTH_IMPORT_LEGACY=1";
	char *private_env = NULL;
	size_t private_n = 0;
	if (private_name && private_value) {
		size_t value_n = strlen(private_value);
		private_n = private_key_n + value_n + 2;
		private_env = st_xmalloc(private_n);
		memcpy(private_env, private_name, private_key_n);
		private_env[private_key_n] = '=';
		memcpy(private_env + private_key_n + 1, private_value, value_n + 1);
		env[n++] = private_env;
	}
	int out[2], in[2];
	int rc = 0;
	pid_t pid = -1;
	if (capture_pipe(out) < 0) {
		rc = errno;
		goto release_env;
	}
	if (capture_pipe(in) < 0) {
		rc = errno;
		close(out[0]); close(out[1]);
		goto release_env;
	}
	posix_spawn_file_actions_t actions;
	rc = posix_spawn_file_actions_init(&actions);
	if (!rc) {
		rc = posix_spawn_file_actions_adddup2(&actions, out[1], STDOUT_FILENO);
		if (!rc) rc = posix_spawn_file_actions_adddup2(&actions, in[0], STDIN_FILENO);
		if (!rc) rc = posix_spawn_file_actions_addclose(&actions, out[0]);
		if (!rc) rc = posix_spawn_file_actions_addclose(&actions, in[1]);
		if (!rc) rc = posix_spawn_file_actions_addclose(&actions, out[1]);
		if (!rc) rc = posix_spawn_file_actions_addclose(&actions, in[0]);
#if defined(__APPLE__)
		/* Darwin pipe()+fcntl cannot atomically set CLOEXEC. Close every fd
		 * not explicitly named by these actions, even if another thread is
		 * between pipe creation and flag setup. Keep diagnostic stderr only
		 * when the caller actually has it open. stdin/stdout are named above. */
		if (!rc) {
			if (fcntl(STDERR_FILENO, F_GETFD, 0) >= 0)
				rc = posix_spawn_file_actions_addinherit_np(&actions, STDERR_FILENO);
			else if (errno != EBADF)
				rc = errno;
		}
#endif
		posix_spawnattr_t attr;
		bool attr_ready = false;
		if (!rc) {
			rc = posix_spawnattr_init(&attr);
			attr_ready = !rc;
		}
		sigset_t mask, defaults;
		sigemptyset(&mask);
		sigemptyset(&defaults);
		sigaddset(&defaults, SIGINT);
		sigaddset(&defaults, SIGTERM);
		sigaddset(&defaults, SIGPIPE);
		if (!rc) rc = posix_spawnattr_setsigmask(&attr, &mask);
		if (!rc) rc = posix_spawnattr_setsigdefault(&attr, &defaults);
		if (!rc) rc = posix_spawnattr_setpgroup(&attr, 0);
		short spawn_flags = POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF;
#if defined(__APPLE__)
		spawn_flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#endif
		if (!rc) rc = posix_spawnattr_setflags(&attr, spawn_flags);
		if (!rc) rc = posix_spawn(&pid, path, &actions, &attr, argv, env);
		if (attr_ready)
			posix_spawnattr_destroy(&attr);
		posix_spawn_file_actions_destroy(&actions);
	}
	close(out[1]); close(in[0]);
	if (rc) {
		close(out[0]); close(in[1]);
	} else {
		*output = out[0];
		*input = in[1];
	}
release_env:
	free(argv); free(env);
	if (private_env) {
		st_secure_zero(private_env, private_n);
		free(private_env);
	}
	if (rc) {
		errno = rc;
		st_seterr("auth helper %s: %s", path, strerror(rc));
		return -1;
	}
	return pid;
}

static int capture(int fd, st_buf *out, size_t max, int64_t deadline, bool line)
{
	for (;;) {
		int64_t left = deadline - monotonic_ms();
		if (left <= 0) { st_seterr("auth helper timed out"); return -1; }
		struct pollfd p = {.fd = fd, .events = POLLIN};
		int r = poll(&p, 1, (int)left);
		if (r < 0 && errno == EINTR) continue;
		if (r <= 0) { st_seterr("auth helper output timed out or failed"); return -1; }
		char b[4096];
		ssize_t n = read(fd, b, sizeof b);
		if (n < 0 && errno == EINTR) continue;
		if (n < 0) { st_seterr("auth helper read: %s", strerror(errno)); return -1; }
		if (!n) return 0;
		if ((size_t)n > max - out->n) { st_seterr("auth helper output exceeds limit"); return -1; }
		st_buf_put(out, b, (size_t)n);
		if (line && memchr(b, '\n', (size_t)n)) return 0;
	}
}

int st_auth_helper_json(size_t count, const char *const args[], char **out)
{
	*out = NULL;
	int fd, input;
	pid_t pid = st_auth_helper_spawn(count, args, &fd, &input, NULL, NULL);
	if (pid < 0) return -1;
	close(input);
	st_buf b = {0};
	int64_t deadline = monotonic_ms() + 120000;
	int rc = capture(fd, &b, CAPTURE_MAX, deadline, false);
	close(fd);
	int status = 0;
	if (!rc) {
		for (;;) {
			pid_t r = waitpid(pid, &status, WNOHANG);
			if (r == pid) break;
			if (r < 0 && errno != EINTR) { rc = -1; st_seterr("auth helper wait: %s", strerror(errno)); break; }
			if (monotonic_ms() >= deadline) { rc = -1; st_seterr("auth helper timed out"); break; }
			struct timespec nap = {.tv_nsec = 10000000}; nanosleep(&nap, NULL);
		}
	}
	if (rc) terminate(pid);
	else if (!WIFEXITED(status)) {
		st_seterr("auth helper terminated by signal %d", WTERMSIG(status)); rc = -1;
	}
	if (!rc) {
		st_arena *a = st_arena_new(0);
		if (!st_json_parse(a, b.p, b.n)) { st_seterr("auth helper returned invalid JSON"); rc = -1; }
		st_arena_free(a);
	}
	if (!rc) { *out = st_xstrndup(b.p, b.n); rc = WEXITSTATUS(status); }
	st_secure_zero(b.p, b.n); st_buf_free(&b);
	return rc;
}

int st_auth_helper_exec(size_t count, const char *const args[])
{
	char path[PATH_MAX];
	if (helper_path(path) < 0) return -1;
	char **argv = helper_argv(path, count, args);
	if (!argv) return -1;
	if (setenv("STING_AUTH_IMPORT_LEGACY", "1", 1) == 0) execv(path, argv);
	st_seterr("auth helper %s: %s", path, strerror(errno)); free(argv); return -1;
}

int st_auth_cli(size_t count, const char *const args[])
{
	const char *url = getenv("STING_AUTH_BRIDGE_URL");
	const char *token = getenv("STING_AUTH_BRIDGE_TOKEN");
	if ((url && *url) || (token && *token)) {
		int code = st_auth_bridge_cli(count, args);
		if (code < 0) {
			fprintf(stderr, "sting auth: %s\n", st_errmsg());
			return 1;
		}
		return code;
	}
	return st_auth_helper_exec(count, args);
}

/* Explicit remote endpoints may use TLS or private numeric HTTP addresses;
 * never resolve an attacker-controlled public hostname before sending a capability. */
static bool private_gateway(const st_url *url)
{
	if (url->tls) return true;
	if (!strcmp(url->host, "localhost") || !strcmp(url->host, "::1")) return true;
	struct in_addr ip;
	if (inet_pton(AF_INET, url->host, &ip) != 1) {
		struct in6_addr ip6;
		if (inet_pton(AF_INET6, url->host, &ip6) != 1) return false;
		return (ip6.s6_addr[0] & 0xfe) == 0xfc ||
			(ip6.s6_addr[0] == 0xfe && (ip6.s6_addr[1] & 0xc0) == 0x80);
	}
	uint32_t n = ntohl(ip.s_addr);
	return (n >> 24) == 127 || (n >> 24) == 10 || (n >> 16) == 0xc0a8 ||
		(n >> 20) == 0xac1 || (n >> 16) == 0xa9fe;
}

st_auth_gateway *st_auth_gateway_open(int per_account)
{
	if (per_account < 0) { st_seterr("auth gateway: invalid per-account concurrency"); return NULL; }
	st_auth_gateway *g = st_xcalloc(1, sizeof *g);
	g->input = -1;
	const char *remote = getenv("STING_AUTH_GATEWAY_URL");
	if (remote) {
		const char *token = getenv("STING_AUTH_GATEWAY_TOKEN");
		st_url url;
		bool valid = *remote && strlen(remote) <= 4096 && st_url_parse(remote, &url) == 0 &&
			private_gateway(&url) &&
			!strchr(remote, '?') && !strchr(remote, '#') &&
			token && *token && strlen(token) < sizeof g->token;
		if (valid) { int port = atoi(url.port); valid = port > 0 && port <= 65535; }
		for (const char *p = remote; valid && *p; p++)
			if ((unsigned char)*p <= 0x20 || (unsigned char)*p == 0x7f) valid = false;
		for (const char *p = token; valid && *p; p++)
			if ((unsigned char)*p <= 0x20 || (unsigned char)*p == 0x7f) valid = false;
		if (!valid) { st_seterr("auth gateway: invalid remote URL or capability"); free(g); return NULL; }
		g->url = st_xstrndup(remote, strlen(remote)); strcpy(g->token, token);
		return g;
	}
	unsigned char random[32];
	if (st_random_bytes(random, sizeof random) < 0) {
		st_secure_zero(random, sizeof random);
		st_seterr("auth gateway randomness failed"); free(g); return NULL;
	}
	for (size_t i = 0; i < sizeof random; i++) snprintf(g->token + 2*i, 3, "%02x", random[i]);
	st_secure_zero(random, sizeof random);
	const st_config *config = st_config_current();
	st_buf anthropic = {0}, openai = {0}, codex = {0};
	st_buf_printf(&anthropic, "anthropic=%s", config->providers.anthropic);
	st_buf_printf(&openai, "openai=%s", config->providers.openai);
	st_buf_printf(&codex, "openai-codex=%s", config->providers.codex);
	char limit[24];
	if (per_account) snprintf(limit, sizeof limit, "%d", per_account);
	const char *args[] = {"serve", "--listen", "127.0.0.1:0", "--token-env", "STING_AUTH_GATEWAY_TOKEN",
		"--stdio-lifetime", "--base", anthropic.p, "--base", openai.p, "--base", codex.p,
		"--per-account", limit};
	int fd;
	g->pid = st_auth_helper_spawn(ST_ARRAY_LEN(args) - (per_account ? 0 : 2), args, &fd, &g->input, "STING_AUTH_GATEWAY_TOKEN", g->token);
	st_buf_free(&anthropic); st_buf_free(&openai); st_buf_free(&codex);
	if (g->pid < 0) { free(g); return NULL; }
	st_buf b = {0};
	int rc = capture(fd, &b, 4096, monotonic_ms() + 30000, true);
	close(fd);
	st_arena *a = st_arena_new(0);
	st_json *v = rc ? NULL : st_json_parse(a, b.p, b.n);
	const char *url = st_json_get_str(v, "url");
	st_url parsed;
	bool valid = url && strlen(url) < 64 && st_url_parse(url, &parsed) == 0 &&
		!parsed.tls && !strcmp(parsed.host, "127.0.0.1") && !strcmp(parsed.path, "/");
	if (valid) { int port = atoi(parsed.port); valid = port > 0 && port <= 65535; }
	if (valid) g->url = st_xstrndup(url, strlen(url));
	st_arena_free(a); st_buf_free(&b);
	if (!valid) { st_auth_gateway_close(g); if (!rc) st_seterr("auth gateway returned invalid loopback readiness URL"); return NULL; }
	return g;
}

void st_auth_gateway_close(st_auth_gateway *g)
{
	if (!g) return;
	if (g->input >= 0) close(g->input);
	/* Give stdin-EOF shutdown time to release in-flight engine leases before
	 * falling back to bounded process-group termination. */
	if (g->pid > 0) {
		int64_t until = monotonic_ms() + 200;
		while (monotonic_ms() < until) {
			int status;
			pid_t r = waitpid(g->pid, &status, WNOHANG);
			if (r == g->pid || (r < 0 && errno == ECHILD)) { g->pid = 0; break; }
			struct timespec nap = {.tv_nsec = 10000000}; nanosleep(&nap, NULL);
		}
	}
	terminate(g->pid);
	st_secure_zero(g->token, sizeof g->token); free(g->url); free(g);
}

st_http *st_auth_gateway_request(st_auth_gateway *g, st_loop *loop, const char *path,
	const char *body, size_t body_n, const st_http_handler *handler, bool streamed)
{
	st_buf url = {0}, hdr = {0};
	size_t n = strlen(g->url);
	st_buf_put(&url, g->url, n && g->url[n-1] == '/' ? n-1 : n);
	st_buf_puts(&url, path);
	st_buf_printf(&hdr, "Authorization: Bearer %s\r\nContent-Type: application/json\r\n", g->token);
	const char *session = getenv("STING_AUTH_SESSION_ID");
	if (session && *session) {
		for (const unsigned char *p = (const unsigned char *)session; *p; p++)
			if (*p < 0x20 || *p == 0x7f) {
				st_seterr("auth gateway: invalid session identifier");
				st_secure_zero(hdr.p, hdr.n); st_buf_free(&hdr); st_buf_free(&url); return NULL;
			}
		st_buf_printf(&hdr, "x-session-id: %s\r\n", session);
	}
	st_http_request req = {.method = "POST", .url = url.p, .headers = hdr.p,
		.body = body, .body_n = body_n, .connect_timeout_ns = 15LL*1000000000,
		.idle_timeout_ns = 600LL*1000000000, .head_timeout_ns = streamed ? 60LL*1000000000 : 0,
		.total_timeout_ns = streamed ? 0 : 15LL*60*1000000000};
	st_http *http = st_http_start(loop, &req, handler);
	st_secure_zero(hdr.p, hdr.n); st_buf_free(&hdr); st_buf_free(&url);
	return http;
}
