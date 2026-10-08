/* test_hooks.c - spec/protocol.md section 5: targets, actions, stacks,
 * the stacks built from the configuration's [hooks] table, and {last}
 * expansion. */
#include "sting/base.h"
#include "sting/config.h"
#include "sting/hooks.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures;
#define CHECK(c)                                                                  \
	do {                                                                      \
		if (!(c)) {                                                       \
			fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
			failures++;                                               \
		}                                                                 \
	} while (0)

static void test_targets(void)
{
	static const struct {
		const char *in;
		int slot, event, ok;
	} cases[] = {
		{"F1", 1, -1, 1},      {"f10", 10, -1, 1},     {" F6 ", 6, -1, 1},  {"alt-1", 1, -1, 1},
		{"ALT-0", 10, -1, 1},  {"alt-9", 9, -1, 1},    {"3", 3, -1, 1},     {"shell.fail", 0, 0, 1},
		{"Agent.Failed", 0, 4, 1}, {"F0", 0, 0, 0},    {"F11", 0, 0, 0},    {"F01", 0, 0, 0},
		{"alt-10", 0, 0, 0},   {"alt-", 0, 0, 0},      {"ctrl-1", 0, 0, 0}, {"", 0, 0, 0},
		{"shell", 0, 0, 0},
	};
	for (size_t i = 0; i < ST_ARRAY_LEN(cases); i++) {
		st_hook_target t = {-5, -5};
		int r = st_hook_target_parse(cases[i].in, &t);
		CHECK((r == 0) == cases[i].ok);
		if (r == 0 && cases[i].ok)
			CHECK(t.slot == cases[i].slot && t.event == cases[i].event);
		if (r != 0)
			CHECK(strstr(st_errmsg(), "unknown trigger") != NULL);
	}
	char name[32];
	st_hook_target_name((st_hook_target){10, -1}, name, sizeof name);
	CHECK(!strcmp(name, "F10"));
	st_hook_target_name((st_hook_target){0, 2}, name, sizeof name);
	CHECK(!strcmp(name, "llm.done"));
}

static void test_actions(void)
{
	st_action a;
	CHECK(st_action_parse(" builtin: diff ", &a) == 0 && a.kind == ST_ACTION_BUILTIN && !strcmp(a.arg, "diff"));
	char *s = st_action_string(&a);
	CHECK(!strcmp(s, "builtin:diff"));
	free(s);
	st_action_free(&a);
	CHECK(st_action_parse("shell:make test", &a) == 0 && a.kind == ST_ACTION_SHELL && !strcmp(a.arg, "make test"));
	st_action_free(&a);
	CHECK(st_action_parse("llm:why? a:b", &a) == 0 && a.kind == ST_ACTION_LLM && !strcmp(a.arg, "why? a:b"));
	st_action_free(&a);
	CHECK(st_action_parse("builtin:nope", &a) == -1 && !strcmp(st_errmsg(), "unknown builtin \"nope\""));
	CHECK(st_action_parse("builtin:", &a) == -1 && !strcmp(st_errmsg(), "unknown builtin \"\""));
	CHECK(st_action_parse("builtin:a\"b", &a) == -1 && !strcmp(st_errmsg(), "unknown builtin \"a\\\"b\""));
	CHECK(st_action_parse("shell:   ", &a) == -1 && !strcmp(st_errmsg(), "empty shell command"));
	CHECK(st_action_parse("llm:", &a) == -1 && !strcmp(st_errmsg(), "empty prompt"));
	CHECK(st_action_parse("run:x", &a) == -1 &&
	      !strcmp(st_errmsg(), "action must start with builtin:, shell: or llm:"));
	CHECK(st_action_parse("plain", &a) == -1 &&
	      !strcmp(st_errmsg(), "action must start with builtin:, shell: or llm:"));
	/* length-based: the configuration hands over TOML strings */
	CHECK(st_action_parse_n("shell:lsXX", 8, &a) == 0 && !strcmp(a.arg, "ls"));
	st_action_free(&a);
}

static void test_stacks(void)
{
	st_config *c = st_config_defaults();
	st_hooks *h = st_hooks_from_config(c);
	st_config_free(c);
	st_hook_target f1 = {1, -1}, f6 = {6, -1}, f7 = {7, -1}, f10 = {10, -1}, ev = {0, 0};
	CHECK(!strcmp(st_hooks_top(h, f1)->arg, "help"));
	CHECK(st_hooks_top(h, f6)->kind == ST_ACTION_LLM && strstr(st_hooks_top(h, f6)->arg, "{last}"));
	CHECK(!strcmp(st_hooks_top(h, f10)->arg, "stop"));
	CHECK(st_hooks_top(h, f7) == NULL);
	st_action a;
	CHECK(st_action_parse("shell:ls", &a) == 0);
	st_hooks_push(h, f1, a);
	CHECK(st_hooks_top(h, f1)->kind == ST_ACTION_SHELL);
	size_t n;
	const st_action *st = st_hooks_stack(h, f1, &n);
	CHECK(n == 2 && !strcmp(st[0].arg, "help") && !strcmp(st[1].arg, "ls"));
	st_action got;
	CHECK(st_hooks_pop(h, f1, &got) == 0 && !strcmp(got.arg, "ls"));
	st_action_free(&got);
	CHECK(st_hooks_pop(h, f1, &got) == 0);
	st_action_free(&got);
	CHECK(st_hooks_pop(h, f1, &got) == -1 && !strcmp(st_errmsg(), "hooks: F1 is empty"));
	CHECK(st_hooks_pop(h, ev, &got) == -1 && !strcmp(st_errmsg(), "hooks: shell.fail is empty"));
	CHECK(st_action_parse("llm:explain {last}", &a) == 0);
	st_hooks_push(h, ev, a);
	CHECK(st_hooks_top(h, ev) && st_hooks_top(h, ev)->kind == ST_ACTION_LLM);
	st_hooks_free(h);
}

/* The [hooks] table through the loader: strings, arrays bottom to top,
 * [] emptying a slot, event hooks, and an invalid action keeping the
 * layer below. */
static void test_from_config(void)
{
	char dir[] = "/tmp/sting-hooks-XXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	setenv("XDG_CONFIG_HOME", dir, 1);
	setenv("XDG_CONFIG_DIRS", dir, 1);
	unsetenv("STING_CONFIG");
	unsetenv("STING_MODEL");
	unsetenv("STING_ANTHROPIC_BASE_URL");
	unsetenv("STING_OPENAI_BASE_URL");
	unsetenv("STING_CODEX_BASE_URL");
	const char *sets[] = {"hooks.f1=[\"shell:make\", \"builtin:diff\"]", "hooks.f2=[]",
			      "hooks.on.shell.fail=llm:fix {last}", "hooks.f7=shell:x=1 env"};
	st_config_opts o = {.sets = sets, .n_sets = ST_ARRAY_LEN(sets)};
	st_config *c;
	CHECK(st_config_load(&o, &c) == 0);
	CHECK(c->n_diags == 0);
	st_hooks *h = st_hooks_from_config(c);
	size_t n;
	const st_action *st = st_hooks_stack(h, (st_hook_target){1, -1}, &n);
	CHECK(n == 2 && !strcmp(st[0].arg, "make") && !strcmp(st[1].arg, "diff"));
	CHECK(st_hooks_top(h, (st_hook_target){2, -1}) == NULL);
	CHECK(!strcmp(st_hooks_top(h, (st_hook_target){3, -1})->arg, "apply")); /* default kept */
	CHECK(!strcmp(st_hooks_top(h, (st_hook_target){0, 0})->arg, "fix {last}"));
	CHECK(!strcmp(st_hooks_top(h, (st_hook_target){7, -1})->arg, "x=1 env"));
	CHECK(st_hooks_top(h, (st_hook_target){0, 1}) == NULL);
	st_hooks_free(h);
	st_config_free(c);
	/* an invalid element: the slot keeps the defaults' value */
	char path[256];
	snprintf(path, sizeof path, "%s/sting", dir);
	mkdir(path, 0700);
	snprintf(path, sizeof path, "%s/sting/config.toml", dir);
	FILE *f = fopen(path, "w");
	fputs("[hooks]\nf4 = [\"shell:true\", \"builtin:fly\"]\n", f);
	fclose(f);
	CHECK(st_config_load(NULL, &c) == 0);
	CHECK(c->n_diags == 2); /* the same file is the system and the user layer */
	char want[400];
	snprintf(want, sizeof want, "%s:2:1: error: hooks.f4[1]: unknown builtin \"fly\"", path);
	CHECK(c->n_diags && !strcmp(c->diags[0].line, want));
	h = st_hooks_from_config(c);
	CHECK(!strcmp(st_hooks_top(h, (st_hook_target){4, -1})->arg, "judge"));
	st_hooks_free(h);
	st_config_free(c);
	unlink(path);
	snprintf(path, sizeof path, "%s/sting", dir);
	rmdir(path);
	rmdir(dir);
}

static void test_expand(void)
{
	char *s = st_hook_expand("a {last} b {last}", "XY", 2);
	CHECK(!strcmp(s, "a XY b XY"));
	free(s);
	/* Over the cap: keep the end, cut on a UTF-8 boundary. */
	size_t n = ST_HOOK_LAST_CAP + 1;
	char *last = malloc(n + 1);
	memset(last, 'a', n);
	last[0] = 'S';
	/* "é" (0xc3 0xa9) straddling the cut point: first byte dropped,
	 * continuation byte must be skipped too. */
	last[0] = (char)0xc3;
	last[1] = (char)0xa9;
	last[n - 1] = 'Z';
	last[n] = '\0';
	s = st_hook_expand("{last}", last, n);
	CHECK(strlen(s) == ST_HOOK_LAST_CAP - 1 && s[strlen(s) - 1] == 'Z' && s[0] == 'a');
	free(s);
	free(last);
	s = st_hook_expand("no placeholder", "x", 1);
	CHECK(!strcmp(s, "no placeholder"));
	free(s);
}

int main(void)
{
	test_targets();
	test_actions();
	test_stacks();
	test_from_config();
	test_expand();
	if (failures) {
		fprintf(stderr, "test_hooks: %d failure(s)\n", failures);
		return 1;
	}
	puts("test_hooks: ok");
	return 0;
}
