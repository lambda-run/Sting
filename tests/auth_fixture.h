/* Test-only executable protocol fixture. Each test binary can re-exec itself
 * as sting-auth, so adapter tests never read credentials or contact OAuth. */
#ifndef STING_TEST_AUTH_FIXTURE_H
#define STING_TEST_AUTH_FIXTURE_H

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "sting/json.h"

static const char *auth_fixture_value(const char *provider)
{
	const char *value = getenv("STING_TEST_AUTH_JSON");
	if (!value)
		value = getenv(!strcmp(provider, "anthropic") ? "STING_TEST_AUTH_ANTHROPIC" : "STING_TEST_AUTH_OPENAI");
	return value ? value : "[]";
}

static int auth_fixture_server(void)
{
	char *line = NULL;
	size_t capacity = 0;
	ssize_t n;
	while ((n = getline(&line, &capacity, stdin)) >= 0) {
		if ((size_t)n > (1u << 20)) {
			free(line);
			return 94;
		}
		st_arena *arena = st_arena_new(0);
		st_json *request = st_json_parse(arena, line, (size_t)n);
		int64_t id = 0;
		const char *provider = st_json_get_str(request, "provider");
		const char *session = st_json_get_str(request, "session");
		if (!provider || st_json_get_int(request, "id", &id) < 0 || id <= 0 ||
		    !st_json_true(st_json_get(request, "all"))) {
			st_arena_free(arena);
			free(line);
			return 95;
		}
		const char *logpath = getenv("STING_TEST_AUTH_LOG");
		FILE *log = logpath ? fopen(logpath, "a") : NULL;
		if (log) {
			fprintf(log, "pid=%ld\tresolve\t%s\t--all\t--json", (long)getpid(), provider);
			if (session)
				fprintf(log, "\t--session\t%s", session);
			fprintf(log, "\nrequest_id=%lld\n", (long long)id);
			fclose(log);
		}
		const char *mode = getenv("STING_TEST_AUTH_SERVER_MODE");
		const char *status = getenv("STING_TEST_AUTH_STATUS");
		if (mode && !strcmp(mode, "eof")) {
			st_arena_free(arena);
			break;
		}
		if (mode && !strcmp(mode, "oversize")) {
			char data[4096];
			memset(data, 'x', sizeof data);
			for (size_t i = 0; i < 257; i++)
				if (fwrite(data, 1, sizeof data, stdout) != sizeof data)
					break;
			fputc('\n', stdout);
		} else if (mode && !strcmp(mode, "invalid-json")) {
			puts("not-json");
		} else if ((mode && !strcmp(mode, "error")) || (status && atoi(status) != 0 && atoi(status) != 3)) {
			printf("{\"id\":%lld,\"error\":{\"code\":\"fixture_error\",\"message\":\"fixture resolve failed\"}}\n", (long long)id);
		} else {
			if (mode && !strcmp(mode, "wrong-id"))
				id++;
			printf("{\"id\":%lld,\"result\":%s}\n", (long long)id, auth_fixture_value(provider));
		}
		fflush(stdout);
		st_arena_free(arena);
	}
	free(line);
	return 0;
}

static int auth_fixture_main(int argc, char **argv)
{
	if (!getenv("STING_AUTH_IMPORT_LEGACY") || strcmp(getenv("STING_AUTH_IMPORT_LEGACY"), "1"))
		return 91;
	const char *logpath = getenv("STING_TEST_AUTH_LOG");
	FILE *log = logpath ? fopen(logpath, "a") : NULL;
	if (log) {
		fprintf(log, "pid=%ld", (long)getpid());
		for (int i = 1; i < argc; i++)
			fprintf(log, "\t%s", argv[i]);
		fputc('\n', log);
	}
	const char *rejected = NULL;
	for (int i = 1; i + 1 < argc; i++)
		if (!strcmp(argv[i], "--rejected-token-env"))
			rejected = getenv(argv[i + 1]);
	if (log) {
		if (rejected)
			fprintf(log, "rejected=%s\n", rejected);
		fclose(log);
	}
	if (getenv("STING_TEST_AUTH_WAIT"))
		for (;;)
			pause();
	const char *sig = getenv("STING_TEST_AUTH_SIGNAL");
	if (sig) {
		raise(atoi(sig));
		return 92;
	}
	const char *status = getenv("STING_TEST_AUTH_STATUS");
	if (argc == 3 && !strcmp(argv[1], "resolve-server") && !strcmp(argv[2], "--stdio"))
		return auth_fixture_server();
	if (argc > 1 && !strcmp(argv[1], "resolve")) {
		const char *value = auth_fixture_value(argc > 2 ? argv[2] : "");
		const char *expected = getenv("STING_TEST_AUTH_REJECTED_EXPECT");
		if (rejected && expected && strcmp(rejected, expected))
			return 93;
		if (rejected && getenv("STING_TEST_AUTH_REFRESH"))
			value = getenv("STING_TEST_AUTH_REFRESH");
		puts(value ? value : "[]");
		return status ? atoi(status) : value && strcmp(value, "[]") ? 0 : 3;
	}
	puts("{\"fixture\":true}");
	return status ? atoi(status) : 0;
}

static void auth_fixture_setup(void)
{
	char executable[4096];
	ssize_t n = readlink("/proc/self/exe", executable, sizeof executable - 1);
	if (n < 0 || (size_t)n >= sizeof executable - 1)
		abort();
	executable[n] = '\0';
	setenv("STING_AUTH_HELPER", executable, 1);
	setenv("STING_TEST_AUTH_ACTIVE", "1", 1);
}

static void auth_fixture_reset(void)
{
	static const char *const names[] = {
		"STING_TEST_AUTH_JSON", "STING_TEST_AUTH_ANTHROPIC", "STING_TEST_AUTH_OPENAI",
		"STING_TEST_AUTH_REFRESH", "STING_TEST_AUTH_REJECTED_EXPECT", "STING_TEST_AUTH_LOG",
		"STING_TEST_AUTH_WAIT", "STING_TEST_AUTH_SIGNAL", "STING_TEST_AUTH_STATUS", "STING_AUTH_SESSION_ID",
		"STING_TEST_AUTH_SERVER_MODE"
	};
	for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
		unsetenv(names[i]);
}
#endif
