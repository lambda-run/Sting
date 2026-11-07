/* Isolated native/helper boundary tests; no real stores or OAuth endpoints. */
#include "sting/auth.h"
#include "sting/auth_helper.h"
#include "sting/json.h"
#include "cmd.h"

#include <pthread.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include "auth_fixture.h"

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); failures++; } } while (0)
static char directory[256], logpath[300];

static void reset(void)
{
	auth_fixture_reset();
	unsetenv("ANTHROPIC_API_KEY");
	unsetenv("STING_ANTHROPIC_API_KEY");
	unsetenv("OPENAI_API_KEY");
	unsetenv("STING_OPENAI_API_KEY");
	unsetenv("STING_AUTH_REJECTED_TOKEN");
	unlink(logpath);
	setenv("STING_TEST_AUTH_LOG", logpath, 1);
}

static char *log_text(void)
{
	st_buf b = {0};
	FILE *f = fopen(logpath, "r");
	char chunk[1024];
	size_t n;
	while (f && (n = fread(chunk, 1, sizeof chunk, f)))
		st_buf_put(&b, chunk, n);
	if (f)
		fclose(f);
	if (!b.p)
		st_buf_puts(&b, "");
	return b.p;
}

static void test_sources(void)
{
	reset();
	setenv("STING_TEST_AUTH_ANTHROPIC", "[{\"provider\":\"anthropic\",\"kind\":\"oauth\",\"token\":\"access-only\",\"account_id\":\"a\",\"credential_id\":\"row-a\",\"source\":\"claude-code\",\"expires_ms\":9999999999999}]", 1);
	setenv("ANTHROPIC_API_KEY", "ordinary", 1);
	setenv("STING_ANTHROPIC_API_KEY", " \tsting-key\r\n", 1);
	setenv("STING_AUTH_HELPER", "/nonexistent/sting-auth", 1);
	st_cred *v = NULL;
	size_t n = 0;
	CHECK(st_auth_sources("claude", &v, &n) == 0 && n == 1);
	if (n == 1)
		CHECK(!strcmp(v[0].token, "sting-key") && !strcmp(v[0].source, "env:STING_ANTHROPIC_API_KEY") &&
		      !st_cred_oauth(&v[0]));
	st_creds_free(v, n);
	unsetenv("STING_ANTHROPIC_API_KEY");
	CHECK(st_auth_sources("anthropic", &v, &n) == 0 && n == 1);
	if (n == 1)
		CHECK(!strcmp(v[0].token, "ordinary") && !strcmp(v[0].source, "env:ANTHROPIC_API_KEY"));
	st_creds_free(v, n);
	setenv("OPENAI_API_KEY", "ordinary-openai", 1);
	setenv("STING_OPENAI_API_KEY", "sting-openai", 1);
	CHECK(st_auth_sources("openai", &v, &n) == 0 && n == 1);
	if (n == 1)
		CHECK(!strcmp(v[0].token, "sting-openai") && !strcmp(v[0].source, "env:STING_OPENAI_API_KEY"));
	st_creds_free(v, n);
	CHECK(access(logpath, F_OK) < 0); /* explicit keys never invoke the helper */
	unsetenv("ANTHROPIC_API_KEY");
	unsetenv("OPENAI_API_KEY");
	unsetenv("STING_OPENAI_API_KEY");
	auth_fixture_setup();
	CHECK(st_auth_sources("claude", &v, &n) == 0 && n == 1);
	if (n == 1) {
		CHECK(st_cred_oauth(&v[0]) && !strcmp(v[0].credential_id, "row-a") && !strcmp(v[0].account_id, "a"));
		CHECK(!st_cred_expired(&v[0], 1) && st_cred_expired(&v[0], 9999999999999LL));
		st_cred copied = {0};
		st_cred_copy(&copied, &v[0]);
		CHECK(copied.provider != v[0].provider && copied.token != v[0].token);
		st_creds_free(v, n);
		v = NULL;
		CHECK(!strcmp(copied.provider, "anthropic") && !strcmp(copied.token, "access-only"));
		st_cred_clear(&copied);
		CHECK(!copied.provider && !copied.token && !copied.credential_id);
	}
	st_creds_free(v, v ? n : 0);
	char *log = log_text();
	CHECK(strstr(log, "\tresolve\tanthropic\t--all\t--json\n") != NULL);
	free(log);

	reset();
	setenv("STING_TEST_AUTH_OPENAI", "[{\"provider\":\"openai-codex\",\"kind\":\"oauth\",\"token\":\"codex-access\",\"source\":\"codex\",\"credential_id\":\"codex-row\"}]", 1);
	CHECK(st_auth_sources("openai", &v, &n) == 0 && n == 1);
	if (n == 1)
		CHECK(!strcmp(v[0].provider, "openai-codex") && st_cred_oauth(&v[0]));
	st_creds_free(v, n);
	CHECK(st_auth_sources("chatgpt", &v, &n) == 0 && n == 1);
	st_creds_free(v, n);
	log = log_text();
	CHECK(strstr(log, "\tresolve\topenai-codex\t--all") != NULL);
	free(log);

	reset();
	setenv("STING_AUTH_SESSION_ID", "sources-session with spaces", 1);
	char provider[513];
	memset(provider, 'p', sizeof provider - 1);
	provider[sizeof provider - 1] = '\0';
	st_buf json = {0};
	st_buf_printf(&json, "[{\"provider\":\"%s\",\"kind\":\"api_key\",\"token\":\"key\",\"source\":\"store\"}]", provider);
	setenv("STING_TEST_AUTH_JSON", json.p, 1);
	CHECK(st_auth_sources(provider, &v, &n) == 0 && n == 1);
	if (n == 1)
		CHECK(!strcmp(v[0].provider, provider) && strlen(v[0].provider) == 512);
	st_creds_free(v, n);
	st_buf_free(&json);
	log = log_text();
	CHECK(strstr(log, "\t--session\tsources-session with spaces\n") != NULL);
	free(log);
}

static size_t occurrences(const char *text, const char *needle)
{
	size_t count = 0, n = strlen(needle);
	for (const char *p = text; (p = strstr(p, needle)); p += n)
		count++;
	return count;
}

static pid_t last_fixture_pid(const char *text)
{
	long pid = 0;
	for (const char *p = text; (p = strstr(p, "pid=")); p += 4) {
		long parsed = 0;
		if (sscanf(p, "pid=%ld", &parsed) == 1)
			pid = parsed;
	}
	return (pid_t)pid;
}

typedef struct {
	const char *token;
	int count, failures, completed;
} resolver_thread;

static void *resolve_thread(void *ud)
{
	resolver_thread *thread = ud;
	for (int i = 0; i < thread->count; i++) {
		st_cred *v = NULL;
		size_t n = 0;
		if (st_auth_sources("anthropic", &v, &n) < 0 || n != 1 ||
		    (n == 1 && strcmp(v[0].token, thread->token)))
			thread->failures++;
		st_creds_free(v, n);
		thread->completed++;
	}
	return NULL;
}

static void test_persistent_resolver(void)
{
	reset();
	setenv("STING_TEST_AUTH_ANTHROPIC", "[{\"provider\":\"anthropic\",\"kind\":\"oauth\",\"token\":\"first-access\",\"source\":\"store\",\"credential_id\":7}]", 1);
	st_cred *v = NULL;
	size_t n = 0;
	for (int i = 0; i < 2; i++) {
		CHECK(st_auth_sources("anthropic", &v, &n) == 0 && n == 1);
		if (n == 1)
			CHECK(!strcmp(v[0].token, "first-access"));
		st_creds_free(v, n);
	}
	char *log = log_text();
	pid_t original = last_fixture_pid(log);
	CHECK(original > 0 && kill(original, 0) == 0);
	CHECK(occurrences(log, "\tresolve-server\t--stdio\n") == 1 &&
	      occurrences(log, "\tresolve\tanthropic\t--all\t--json\n") == 2 &&
	      occurrences(log, "request_id=") == 2);
	free(log);

	/* Exact environment changes restart the process, rather than consulting
	 * stale fixture/store/config state retained in its original environment. */
	setenv("STING_TEST_AUTH_ANTHROPIC", "[{\"provider\":\"anthropic\",\"kind\":\"oauth\",\"token\":\"replacement-access\",\"source\":\"store\",\"credential_id\":7}]", 1);
	CHECK(st_auth_sources("anthropic", &v, &n) == 0 && n == 1);
	if (n == 1)
		CHECK(!strcmp(v[0].token, "replacement-access"));
	st_creds_free(v, n);
	if (original > 0)
		CHECK(waitpid(original, NULL, WNOHANG) == -1 && errno == ECHILD);
	log = log_text();
	CHECK(occurrences(log, "\tresolve-server\t--stdio\n") == 2 &&
	      !strstr(log, "replacement-access"));
	free(log);

	resolver_thread contexts[2] = {
		{.token = "replacement-access", .count = 4},
		{.token = "replacement-access", .count = 4},
	};
	pthread_t threads[2];
	bool started[2] = {0};
	for (size_t i = 0; i < ST_ARRAY_LEN(threads); i++) {
		started[i] = pthread_create(&threads[i], NULL, resolve_thread, &contexts[i]) == 0;
		CHECK(started[i]);
	}
	for (size_t i = 0; i < ST_ARRAY_LEN(threads); i++) {
		if (started[i])
			CHECK(pthread_join(threads[i], NULL) == 0);
		CHECK(contexts[i].completed == 4 && contexts[i].failures == 0);
	}
	log = log_text();
	CHECK(occurrences(log, "\tresolve-server\t--stdio\n") == 2);
	free(log);

	const char *modes[] = {"wrong-id", "invalid-json", "eof", "oversize", "error"};
	for (size_t i = 0; i < ST_ARRAY_LEN(modes); i++) {
		setenv("STING_TEST_AUTH_SERVER_MODE", modes[i], 1);
		CHECK(st_auth_sources("anthropic", &v, &n) < 0 && !v && !n);
		if (!strcmp(modes[i], "error"))
			CHECK(strstr(st_errmsg(), "fixture_error: fixture resolve failed") != NULL);
		log = log_text();
		pid_t failed = last_fixture_pid(log);
		CHECK(failed > 0 && waitpid(failed, NULL, WNOHANG) == -1 && errno == ECHILD);
		free(log);
	}
	unsetenv("STING_TEST_AUTH_SERVER_MODE");
	CHECK(st_auth_sources("anthropic", &v, &n) == 0 && n == 1);
	st_creds_free(v, n);

	/* Thread cancellation during a blocked exchange discards/reaps the
	 * backend, releases serialization, and allows a subsequent clean request. */
	reset();
	setenv("STING_TEST_AUTH_WAIT", "1", 1);
	resolver_thread canceled = {.token = "", .count = 1};
	pthread_t thread;
	int created = pthread_create(&thread, NULL, resolve_thread, &canceled);
	CHECK(created == 0);
	if (created == 0) {
		long pid = 0;
		for (int i = 0; i < 250 && !pid; i++) {
			FILE *file = fopen(logpath, "r");
			if (file) {
				int fields = fscanf(file, "pid=%ld", &pid);
				(void)fields;
				fclose(file);
			}
			if (!pid)
				usleep(20000000 / 1000);
		}
		CHECK(pid > 0);
		CHECK(pthread_cancel(thread) == 0);
		void *result = NULL;
		CHECK(pthread_join(thread, &result) == 0 && result == PTHREAD_CANCELED);
		if (pid > 0)
			CHECK(waitpid((pid_t)pid, NULL, WNOHANG) == -1 && errno == ECHILD);
	}
	unsetenv("STING_TEST_AUTH_WAIT");
	CHECK(st_auth_sources("anthropic", &v, &n) == 0 && n == 0);
	st_creds_free(v, n);
}

static void test_errors(void)
{
	reset();
	st_cred *v = NULL;
	size_t n = 0;
	CHECK(st_auth_sources("anthropic", &v, &n) == 0 && n == 0);
	st_creds_free(v, n);
	setenv("STING_TEST_AUTH_STATUS", "0", 1);
	CHECK(st_auth_sources("anthropic", &v, &n) == 0 && n == 0);
	st_creds_free(v, n);
	setenv("STING_TEST_AUTH_JSON", "[{\"provider\":\"anthropic\\u0000suffix\",\"kind\":\"api_key\",\"token\":\"key\"}]", 1);
	CHECK(st_auth_sources("anthropic", &v, &n) < 0 && !v && !n);
	setenv("STING_TEST_AUTH_JSON", "[{\"provider\":\"anthropic\",\"kind\":\"far-too-long-kind\",\"token\":\"key\"}]", 1);
	CHECK(st_auth_sources("anthropic", &v, &n) < 0 && !v && !n);
	setenv("STING_TEST_AUTH_JSON", "{\"error\":\"bad store\"}", 1);
	CHECK(st_auth_sources("anthropic", &v, &n) < 0 && !v && !n);
	setenv("STING_TEST_AUTH_STATUS", "7", 1);
	CHECK(st_auth_sources("anthropic", &v, &n) < 0 && !v && !n);
	CHECK(st_auth_sources("", &v, &n) < 0);
	setenv("STING_AUTH_HELPER", "/nonexistent/sting-auth", 1);
	CHECK(st_auth_sources("anthropic", &v, &n) < 0 && !v && !n);
	auth_fixture_setup();
}

typedef struct {
	st_loop *loop;
	st_auth_op *op;
	int calls, polls;
	char token[128], error[256];
} result;

static void refreshed(void *ud, const st_cred *fresh, const char *err)
{
	result *r = ud;
	r->calls++;
	r->op = NULL;
	if (fresh)
		snprintf(r->token, sizeof r->token, "%s", fresh->token);
	if (err)
		snprintf(r->error, sizeof r->error, "%s", err);
	st_loop_stop(r->loop);
}

static void cancel_refresh(st_loop *loop, void *ud)
{
	result *r = ud;
	FILE *log = fopen(logpath, "r");
	long pid = 0;
	bool started = log && fscanf(log, "pid=%ld", &pid) == 1 && pid > 0;
	if (log)
		fclose(log);
	if (!started && r->polls++ < 250) {
		st_loop_timer(loop, 20000000, cancel_refresh, r);
		return;
	}
	st_auth_cancel(r->op);
	r->op = NULL;
	st_loop_stop(loop);
}

static void stop_loop(st_loop *loop, void *ud)
{
	st_loop_stop(loop);
}

static void test_refresh(void)
{
	reset();
	setenv("STING_TEST_AUTH_ANTHROPIC", "[{\"provider\":\"anthropic\",\"kind\":\"oauth\",\"token\":\"old-exact-token\",\"credential_id\":42,\"source\":\"claude-code\"}]", 1);
	setenv("STING_TEST_AUTH_REFRESH", "[{\"provider\":\"anthropic\",\"kind\":\"oauth\",\"token\":\"wrong-account\",\"credential_id\":41,\"source\":\"claude-code\"},{\"provider\":\"anthropic\",\"kind\":\"oauth\",\"token\":\"fresh-access\",\"credential_id\":42,\"source\":\"claude-code\"}]", 1);
	setenv("STING_TEST_AUTH_REJECTED_EXPECT", "old-exact-token", 1);
	setenv("STING_AUTH_REJECTED_TOKEN", "parent-sentinel", 1);
	setenv("STING_AUTH_SESSION_ID", "refresh-session", 1);
	st_cred *v = NULL;
	size_t n = 0;
	CHECK(st_auth_sources("anthropic", &v, &n) == 0 && n == 1);
	if (n != 1) {
		st_creds_free(v, n);
		return;
	}
	CHECK(!strcmp(v[0].credential_id, "42"));
	result r = {.loop = st_loop_new()};
	r.op = st_auth_refresh(r.loop, &v[0], refreshed, &r);
	setenv("STING_AUTH_SESSION_ID", "changed-after-operation-start", 1);
	CHECK(r.op && r.calls == 0);
	st_loop_run(r.loop);
	CHECK(r.calls == 1 && !r.error[0] && !strcmp(r.token, "fresh-access"));
	CHECK(!strcmp(getenv("STING_AUTH_REJECTED_TOKEN"), "parent-sentinel"));
	char *log = log_text();
	CHECK(strstr(log, "\t--rejected-token-env\tSTING_AUTH_REJECTED_TOKEN\t--json\t--session\trefresh-session\n") != NULL);
	CHECK(strstr(log, "\told-exact-token") == NULL && strstr(log, "rejected=old-exact-token\n") != NULL);
	free(log);

	/* Cancellation before the scheduled fork must not start a helper. */
	unlink(logpath);
	r.calls = 0;
	r.op = st_auth_refresh(r.loop, &v[0], refreshed, &r);
	st_auth_cancel(r.op);
	r.op = NULL;
	st_loop_timer(r.loop, 1000000, stop_loop, NULL);
	st_loop_run(r.loop);
	CHECK(r.calls == 0 && access(logpath, F_OK) < 0);

	/* A running helper is killed and reaped, with no cancellation callback. */
	setenv("STING_TEST_AUTH_WAIT", "1", 1);
	r.op = st_auth_refresh(r.loop, &v[0], refreshed, &r);
	st_loop_timer(r.loop, 20000000, cancel_refresh, &r);
	st_loop_run(r.loop);
	CHECK(r.calls == 0 && !r.op);
	log = log_text();
	long pid = 0;
	CHECK(sscanf(log, "pid=%ld", &pid) == 1 && pid > 0);
	if (pid > 0)
		CHECK(waitpid((pid_t)pid, NULL, WNOHANG) == -1 && errno == ECHILD);
	free(log);
	unsetenv("STING_TEST_AUTH_WAIT");

	/* API-key failures remain asynchronous, without attempting OAuth. */
	memcpy(v[0].kind, "api_key", sizeof "api_key");
	r.op = st_auth_refresh(r.loop, &v[0], refreshed, &r);
	CHECK(r.calls == 0);
	st_loop_run(r.loop);
	CHECK(r.calls == 1 && strstr(r.error, "API keys cannot be refreshed"));
	st_loop_free(r.loop);
	st_creds_free(v, n);
}

static int cli(char **args)
{
	pid_t pid = fork();
	if (pid == 0) {
		int fd = open("/dev/null", O_WRONLY);
		dup2(fd, STDOUT_FILENO);
		if (fd > STDERR_FILENO)
			close(fd);
		execv("./bin/sting", args);
		_exit(127);
	}
	int status = 0;
	CHECK(pid > 0 && waitpid(pid, &status, 0) == pid);
	return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

static void test_cli(void)
{
	reset();
	char *commands[][7] = {
		{"sting", "login", NULL},
		{"sting", "login", "arbitrary-provider-id-longer-than-twelve", "--headless", NULL},
		{"sting", "providers", "--json", NULL},
		{"sting", "accounts", "--json", NULL},
		{"sting", "logout", "custom", "--account", "acct-1", NULL},
		{"sting", "logout", "custom", "--all", NULL},
		{"sting", "usage", "--json", NULL},
		{"sting", "check", "custom", "--json", NULL},
	};
	for (size_t i = 0; i < ST_ARRAY_LEN(commands); i++)
		CHECK(cli(commands[i]) == 0);
	char *log = log_text();
	CHECK(strstr(log, "\tlogin\n") && strstr(log, "\tlogin\tarbitrary-provider-id-longer-than-twelve\t--headless\n"));
	CHECK(strstr(log, "\tproviders\t--json\n") && strstr(log, "\taccounts\t--json\n"));
	CHECK(strstr(log, "\tlogout\tcustom\t--account\tacct-1\n") && strstr(log, "\tlogout\tcustom\t--all\n"));
	CHECK(strstr(log, "\tusage\t--json\n") && strstr(log, "\tcheck\tcustom\t--json\n"));
	free(log);
	setenv("STING_TEST_AUTH_STATUS", "17", 1);
	CHECK(cli(commands[1]) == 17);
	unsetenv("STING_TEST_AUTH_STATUS");
	char number[16];
	snprintf(number, sizeof number, "%d", SIGTERM);
	setenv("STING_TEST_AUTH_SIGNAL", number, 1);
	CHECK(cli(commands[1]) == 128 + SIGTERM);
}

static int copy_executable(const char *source, const char *target)
{
	int input = open(source, O_RDONLY | O_CLOEXEC);
	int output = open(target, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0700);
	if (input < 0 || output < 0) {
		if (input >= 0)
			close(input);
		if (output >= 0)
			close(output);
		return -1;
	}
	char data[16384];
	ssize_t n;
	int rc = 0;
	while ((n = read(input, data, sizeof data)) != 0) {
		if (n < 0) {
			if (errno == EINTR)
				continue;
			rc = -1;
			break;
		}
		for (ssize_t offset = 0; offset < n;) {
			ssize_t wrote = write(output, data + offset, (size_t)(n - offset));
			if (wrote < 0 && errno == EINTR)
				continue;
			if (wrote <= 0) {
				rc = -1;
				break;
			}
			offset += wrote;
		}
		if (rc < 0)
			break;
	}
	close(input);
	if (close(output) < 0)
		rc = -1;
	return rc;
}

static void test_sibling_helper(void)
{
	reset();
	char sting[300], helper[300];
	snprintf(sting, sizeof sting, "%s/sting", directory);
	snprintf(helper, sizeof helper, "%s/sting-auth", directory);
	CHECK(copy_executable("./bin/sting", sting) == 0);
#if defined(__APPLE__)
	char self[4096];
	uint32_t sn = sizeof self;
	CHECK(_NSGetExecutablePath(self, &sn) == 0);
	const char *self_exe = self;
#else
	const char *self_exe = "/proc/self/exe";
#endif
	CHECK(copy_executable(self_exe, helper) == 0);
	pid_t pid = fork();
	if (pid == 0) {
		unsetenv("STING_AUTH_HELPER");
		setenv("PATH", "/no-programs-here", 1);
		int fd = open("/dev/null", O_WRONLY);
		dup2(fd, STDOUT_FILENO);
		if (fd > STDERR_FILENO)
			close(fd);
		execl(sting, "sting", "providers", "--json", (char *)NULL);
		_exit(127);
	}
	int status = 0;
	CHECK(pid > 0 && waitpid(pid, &status, 0) == pid);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	char *log = log_text();
	CHECK(strstr(log, "\tproviders\t--json\n") != NULL);
	free(log);
	unlink(sting);
	unlink(helper);
}

int main(int argc, char **argv)
{
	if (argc > 1 && getenv("STING_TEST_AUTH_ACTIVE"))
		return auth_fixture_main(argc, argv);
	snprintf(directory, sizeof directory, "/tmp/sting-test-auth-XXXXXX");
	CHECK(mkdtemp(directory) != NULL);
	snprintf(logpath, sizeof logpath, "%s/helper.log", directory);
	setenv("HOME", directory, 1);
	setenv("XDG_CONFIG_HOME", directory, 1);
	setenv("XDG_CONFIG_DIRS", directory, 1);
	auth_fixture_setup();
	test_sources();
	test_persistent_resolver();
	test_errors();
	test_refresh();
	test_cli();
	test_sibling_helper();
	unlink(logpath);
	rmdir(directory);
	if (failures) {
		fprintf(stderr, "test_auth: %d failure(s)\n", failures);
		return 1;
	}
	puts("test_auth: ok");
	return 0;
}
