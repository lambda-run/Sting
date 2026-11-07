/* auth_resolver.c - private persistent sting-auth NDJSON resolver transport.
 * No HTTP listener, OAuth logic, or refresh secrets live in this adapter. */
#include "sting/auth_resolver.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "sting/auth_helper.h"
#include "sting/json.h"

#define RESOLVER_FRAME_MAX (1u << 20)
#define RESOLVER_TIMEOUT_NS (120LL * 1000000000)
/* The packaged resolve-server schema accepts uint32, not all JS-safe ints. */
#define RESOLVER_MAX_ID 4294967295LL

extern char **environ;

static pthread_mutex_t resolver_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t resolver_once = PTHREAD_ONCE_INIT;
static int initialization_error;
static struct {
	pid_t pid;
	int output, input;
	char **environment;
	int64_t next_id;
} backend = {.pid = -1, .output = -1, .input = -1};

typedef struct {
	st_buf request, response;
	st_arena *arena;
	sigset_t previous_mask;
	bool pipe_blocked, pipe_pending, pipe_generated;
} exchange;

static void free_environment(void)
{
	if (!backend.environment)
		return;
	for (size_t i = 0; backend.environment[i]; i++) {
		st_secure_zero(backend.environment[i], strlen(backend.environment[i]));
		free(backend.environment[i]);
	}
	free(backend.environment);
	backend.environment = NULL;
}

/* Called only with the mutex held. Snapshots contain secrets and stay private. */
static void close_backend(void)
{
	if (backend.input >= 0)
		close(backend.input);
	if (backend.output >= 0)
		close(backend.output);
	backend.input = backend.output = -1;
	if (backend.pid > 0) {
		kill(-backend.pid, SIGKILL);
		kill(backend.pid, SIGKILL);
		while (waitpid(backend.pid, NULL, 0) < 0 && errno == EINTR)
			;
		backend.pid = -1;
	}
	free_environment();
}

static void shutdown_resolver(void)
{
	pthread_mutex_lock(&resolver_lock);
	close_backend();
	pthread_mutex_unlock(&resolver_lock);
}

static void before_fork(void) { pthread_mutex_lock(&resolver_lock); }
static void after_fork_parent(void) { pthread_mutex_unlock(&resolver_lock); }
static void after_fork_child(void)
{
	/* Never let a forked native child talk to, or kill, its parent's helper.
	 * No allocation/free runs in this handler; the private snapshot is freed
	 * normally on the child's next call or exit. */
	if (backend.input >= 0)
		close(backend.input);
	if (backend.output >= 0)
		close(backend.output);
	backend.input = backend.output = -1;
	backend.pid = -1;
	pthread_mutex_unlock(&resolver_lock);
}

static void initialize_resolver(void)
{
	initialization_error = pthread_atfork(before_fork, after_fork_parent, after_fork_child);
	if (!initialization_error && atexit(shutdown_resolver) != 0)
		initialization_error = ENOMEM;
}

static bool same_environment(void)
{
	if (!backend.environment)
		return false;
	size_t i = 0;
	for (; environ[i] && backend.environment[i]; i++)
		if (strcmp(environ[i], backend.environment[i]))
			return false;
	return !environ[i] && !backend.environment[i];
}

static void snapshot_environment(void)
{
	free_environment();
	size_t n = 0;
	while (environ[n])
		n++;
	backend.environment = st_xcalloc(n + 1, sizeof *backend.environment);
	for (size_t i = 0; i < n; i++)
		backend.environment[i] = st_xstrndup(environ[i], strlen(environ[i]));
}

static int start_backend(void)
{
	if (backend.pid > 0 && !same_environment())
		close_backend();
	if (backend.pid > 0) {
		int status;
		pid_t pid = waitpid(backend.pid, &status, WNOHANG);
		if (pid > 0) {
			kill(-backend.pid, SIGKILL);
			backend.pid = -1;
			close_backend();
		} else if (pid < 0 && errno != EINTR) {
			backend.pid = -1;
			close_backend();
		}
	}
	if (backend.pid > 0)
		return 0;
	snapshot_environment();
	const char *args[] = {"resolve-server", "--stdio"};
	backend.pid = st_auth_helper_spawn(ST_ARRAY_LEN(args), args, &backend.output, &backend.input, NULL, NULL);
	if (backend.pid < 0) {
		close_backend();
		return -1;
	}
#if defined(__APPLE__)
	/* XNU's pipe-write SIGPIPE is process-directed. A thread mask alone
	 * cannot protect other unblocked threads. This is our owned write fd;
	 * suppress the signal on its file description before any exchange. */
	if (fcntl(backend.input, F_SETNOSIGPIPE, 1) < 0) {
		st_seterr("auth: cannot protect sting-auth resolver pipe writes");
		close_backend();
		return -1;
	}
#endif
	int output_flags = fcntl(backend.output, F_GETFL);
	int input_flags = fcntl(backend.input, F_GETFL);
	if (output_flags < 0 || input_flags < 0 ||
	    fcntl(backend.output, F_SETFL, output_flags | O_NONBLOCK) < 0 ||
	    fcntl(backend.input, F_SETFL, input_flags | O_NONBLOCK) < 0) {
		st_seterr("auth: cannot configure sting-auth resolver pipes");
		close_backend();
		return -1;
	}
	return 0;
}

static int wait_ready(int fd, short events, int64_t deadline)
{
	for (;;) {
		int64_t remaining = deadline - st_mono_ns();
		if (remaining <= 0) {
			st_seterr("auth: sting-auth resolver timed out after 120 seconds");
			return -1;
		}
		int64_t ms = (remaining + 999999) / 1000000;
		struct pollfd p = {.fd = fd, .events = events};
		int rc = poll(&p, 1, ms > INT_MAX ? INT_MAX : (int)ms);
		if (rc < 0 && errno == EINTR)
			continue;
		if (rc < 0) {
			st_seterr("auth: cannot poll sting-auth resolver: %s", strerror(errno));
			return -1;
		}
		if (!rc)
			continue;
		if (p.revents & POLLNVAL || ((events & POLLOUT) && (p.revents & (POLLERR | POLLHUP)))) {
			st_seterr("auth: sting-auth resolver pipe closed");
			return -1;
		}
		if (p.revents & (events | POLLHUP | POLLERR))
			return 0;
	}
}

#if !defined(__APPLE__)
static int block_sigpipe(exchange *call)
{
	sigset_t pipe, pending;
	sigemptyset(&pipe);
	sigaddset(&pipe, SIGPIPE);
	int rc = pthread_sigmask(SIG_BLOCK, &pipe, &call->previous_mask);
	if (rc) {
		st_seterr("auth: cannot protect resolver pipe writes: %s", strerror(rc));
		return -1;
	}
	call->pipe_blocked = true;
	if (sigpending(&pending) < 0) {
		pthread_sigmask(SIG_SETMASK, &call->previous_mask, NULL);
		call->pipe_blocked = false;
		st_seterr("auth: cannot inspect pending resolver pipe signals");
		return -1;
	}
	call->pipe_pending = sigismember(&pending, SIGPIPE) == 1;
	return 0;
}
#endif

static void clear_exchange(exchange *call)
{
#if !defined(__APPLE__)
	if (call->pipe_blocked) {
		if (call->pipe_generated && !call->pipe_pending) {
			sigset_t pipe;
			sigemptyset(&pipe);
			sigaddset(&pipe, SIGPIPE);
			struct timespec zero = {0};
			while (sigtimedwait(&pipe, NULL, &zero) < 0 && errno == EINTR)
				;
		}
		pthread_sigmask(SIG_SETMASK, &call->previous_mask, NULL);
	}
#endif
	if (call->request.p)
		st_secure_zero(call->request.p, call->request.n);
	if (call->response.p)
		st_secure_zero(call->response.p, call->response.n);
	st_buf_free(&call->request);
	st_buf_free(&call->response);
	st_arena_free(call->arena);
}

static void cancel_exchange(void *ud)
{
	pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, NULL);
	exchange *call = ud;
	close_backend();
	clear_exchange(call);
	pthread_mutex_unlock(&resolver_lock);
}

static int write_request(exchange *call, int64_t deadline)
{
#if !defined(__APPLE__)
	if (block_sigpipe(call) < 0)
		return -1;
#endif
	for (size_t offset = 0; offset < call->request.n;) {
		if (wait_ready(backend.input, POLLOUT, deadline) < 0)
			return -1;
		ssize_t n = write(backend.input, call->request.p + offset, call->request.n - offset);
		if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
			continue;
		if (n <= 0) {
			call->pipe_generated = n < 0 && errno == EPIPE;
			st_seterr("auth: cannot write sting-auth resolver request");
			return -1;
		}
		offset += (size_t)n;
	}
	return 0;
}

static int read_response(exchange *call, int64_t deadline)
{
	char data[4096];
	for (;;) {
		if (wait_ready(backend.output, POLLIN, deadline) < 0)
			return -1;
		ssize_t n = read(backend.output, data, sizeof data);
		if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
			continue;
		if (n <= 0) {
			st_seterr("auth: sting-auth resolver closed before replying");
			return -1;
		}
		if ((size_t)n > RESOLVER_FRAME_MAX - call->response.n) {
			st_seterr("auth: sting-auth resolver response exceeds 1 MiB");
			return -1;
		}
		char *newline = memchr(data, '\n', (size_t)n);
		if (newline && newline != data + n - 1) {
			st_seterr("auth: sting-auth resolver sent unsolicited response data");
			return -1;
		}
		st_buf_put(&call->response, data, (size_t)n);
		if (!newline && call->response.n == RESOLVER_FRAME_MAX) {
			st_seterr("auth: sting-auth resolver response exceeds 1 MiB");
			return -1;
		}
		if (newline)
			return 0;
	}
}

static int resolve_locked(exchange *call, const char *provider, const char *session, char **out, int64_t deadline)
{
	size_t provider_n = strlen(provider), session_n = session ? strlen(session) : 0;
	if (provider_n > RESOLVER_FRAME_MAX || session_n > RESOLVER_FRAME_MAX - provider_n) {
		st_seterr("auth: sting-auth resolver request exceeds 1 MiB");
		return -1;
	}
	if (backend.next_id >= RESOLVER_MAX_ID) {
		close_backend();
		backend.next_id = 0;
	}
	if (start_backend() < 0)
		return -1;
	struct pollfd pending = {.fd = backend.output, .events = POLLIN};
	int ready;
	do {
		ready = poll(&pending, 1, 0);
	} while (ready < 0 && errno == EINTR);
	if (ready < 0 || (ready > 0 && pending.revents)) {
		st_seterr("auth: sting-auth resolver sent unsolicited data or closed");
		return -1;
	}
	int64_t id = ++backend.next_id;
	st_buf_printf(&call->request, "{\"id\":%lld,\"provider\":", (long long)id);
	st_json_put_cstr(&call->request, provider);
	st_buf_puts(&call->request, ",\"all\":true");
	if (session && *session) {
		st_buf_puts(&call->request, ",\"session\":");
		st_json_put_cstr(&call->request, session);
	}
	st_buf_puts(&call->request, "}\n");
	if (call->request.n > RESOLVER_FRAME_MAX) {
		st_seterr("auth: sting-auth resolver request exceeds 1 MiB");
		return -1;
	}
	if (write_request(call, deadline) < 0 || read_response(call, deadline) < 0)
		return -1;
	call->arena = st_arena_new(0);
	st_json *reply = st_json_parse(call->arena, call->response.p, call->response.n);
	int64_t received = 0;
	if (!reply || reply->type != ST_JSON_OBJECT || st_json_get_int(reply, "id", &received) < 0 || received != id) {
		st_seterr("auth: invalid sting-auth resolver response identity");
		return -1;
	}
	st_json *result = st_json_get(reply, "result"), *error = st_json_get(reply, "error");
	if (error && !result) {
		const char *code = st_json_get_str(error, "code"), *message = st_json_get_str(error, "message");
		if (error->type != ST_JSON_OBJECT || !code || !message)
			st_seterr("auth: invalid sting-auth resolver error");
		else
			st_seterr("auth: sting-auth resolve: %s: %s", code, message);
		return -1;
	}
	if (!result || error || (result->type != ST_JSON_ARRAY && result->type != ST_JSON_OBJECT && result->type != ST_JSON_NULL)) {
		st_seterr("auth: invalid sting-auth resolver result");
		return -1;
	}
	*out = st_xstrndup(result->raw, result->raw_n);
	return 0;
}

/* Return with cancellation disabled only when ownership has been acquired, so
 * the caller can register its cleanup before exposing any cancellation point.
 * Waiting owns nothing: cancellation/expiry must not close the active helper.
 * A short bounded sleep avoids a busy loop and works on Darwin as well as
 * Linux (pthread_mutex_clocklock is not portable). */
static int acquire_resolver(int64_t deadline, int *original_cancel)
{
	for (;;) {
		pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, original_cancel);
		int64_t remaining = deadline - st_mono_ns();
		if (remaining <= 0) {
			pthread_setcancelstate(*original_cancel, NULL);
			st_seterr("auth: sting-auth resolver timed out waiting for owner");
			return -1;
		}
		int rc = pthread_mutex_trylock(&resolver_lock);
		if (!rc)
			return 0;
		pthread_setcancelstate(*original_cancel, NULL);
		if (rc != EBUSY) {
			st_seterr("auth: cannot acquire sting-auth resolver: %s", strerror(rc));
			return -1;
		}
		struct timespec delay = {.tv_nsec = remaining < 10000000 ? remaining : 10000000};
		if (nanosleep(&delay, NULL) < 0 && errno != EINTR) {
			st_seterr("auth: cannot wait for sting-auth resolver: %s", strerror(errno));
			return -1;
		}
	}
}

int st_auth_resolver_json(const char *provider, const char *session, char **out)
{
	int64_t deadline = st_mono_ns() + RESOLVER_TIMEOUT_NS;
	*out = NULL;
	if (!provider || !*provider) {
		st_seterr("auth: missing resolver provider");
		return -1;
	}
	pthread_once(&resolver_once, initialize_resolver);
	if (initialization_error) {
		st_seterr("auth: cannot initialize sting-auth resolver: %s", strerror(initialization_error));
		return -1;
	}
	int original_cancel;
	if (acquire_resolver(deadline, &original_cancel) < 0)
		return -1;
	exchange call = {0};
	int rc;
	pthread_cleanup_push(cancel_exchange, &call);
	pthread_setcancelstate(original_cancel, NULL);
	rc = resolve_locked(&call, provider, session, out, deadline);
	pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, NULL);
	if (rc < 0)
		close_backend();
	clear_exchange(&call);
	pthread_mutex_unlock(&resolver_lock);
	pthread_cleanup_pop(0);
	pthread_setcancelstate(original_cancel, NULL);
	return rc;
}
