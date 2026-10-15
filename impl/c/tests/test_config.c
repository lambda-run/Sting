/* test_config.c - spec/config.md: layers and precedence, --set parsing,
 * the environment layer, every diagnostic, `sting config` output, and the
 * shared conformance cases (spec/vectors/config/run.sh against bin/sting). */
#include "sting/base.h"
#include "sting/config.h"
#include "cmd.h"

#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures;
#define CHECK(c)                                                                          \
	do {                                                                              \
		if (!(c)) {                                                               \
			fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
			failures++;                                                       \
		}                                                                         \
	} while (0)

static char root[64], sys1[128], sys2[128], user[128];

static void write_file(const char *path, const char *text)
{
	FILE *f = fopen(path, "w");
	if (!f) {
		perror(path);
		exit(1);
	}
	fputs(text, f);
	fclose(f);
}

/* Fresh layers: two system directories ($root/s1 more important than
 * $root/s2) and the user directory, all empty; no STING_* variables. */
static void reset(void)
{
	char cmd[1024];
	snprintf(cmd, sizeof cmd, "rm -rf %s/s1 %s/s2 %s/u %s/home && mkdir -p %s/s1/sting %s/s2/sting %s/u/sting %s/home",
		 root, root, root, root, root, root, root, root);
	CHECK(system(cmd) == 0);
	char v[200];
	snprintf(v, sizeof v, "%s/s1:relative/ignored:%s/s2", root, root);
	setenv("XDG_CONFIG_DIRS", v, 1);
	snprintf(v, sizeof v, "%s/u", root);
	setenv("XDG_CONFIG_HOME", v, 1);
	snprintf(v, sizeof v, "%s/home", root);
	setenv("HOME", v, 1);
	static const char *const vars[] = {"STING_CONFIG", "STING_MODEL", "STING_ANTHROPIC_BASE_URL",
					   "STING_OPENAI_BASE_URL", "STING_CODEX_BASE_URL"};
	for (size_t i = 0; i < ST_ARRAY_LEN(vars); i++)
		unsetenv(vars[i]);
}

static st_config *load(const char *const *sets, size_t n)
{
	st_config_opts o = {.sets = (const char **)sets, .n_sets = n};
	st_config *c = NULL;
	if (st_config_load(&o, &c) < 0) {
		fprintf(stderr, "unexpected load error: %s\n", st_errmsg());
		failures++;
		return st_config_defaults();
	}
	return c;
}

/* The diagnostics joined by newlines. */
static char *diags(const st_config *c)
{
	st_buf b = {0};
	st_buf_puts(&b, "");
	for (size_t i = 0; i < c->n_diags; i++)
		st_buf_printf(&b, "%s\n", c->diags[i].line);
	return b.p;
}

static bool diags_are(const st_config *c, const char *want)
{
	char *got = diags(c);
	bool ok = !strcmp(got, want);
	if (!ok)
		fprintf(stderr, "diagnostics:\n%s--- want:\n%s", got, want);
	free(got);
	return ok;
}

static void test_defaults(void)
{
	reset();
	st_config *c = load(NULL, 0);
	CHECK(c->n_diags == 0);
	CHECK(!strcmp(c->model, "anthropic/claude-haiku-4-5"));
	CHECK(c->agent.max_tokens == 16384 && c->agent.bash_timeout == 120);
	CHECK(c->judge.enabled && !strcmp(c->judge.model, "") && c->judge.spec_checks && c->judge.max_failures == 5);
	CHECK(c->sandbox.enabled && c->sandbox.network && !strcmp(c->sandbox.size, "50%") &&
	      c->sandbox.size_bytes == 0 && c->sandbox.size_percent == 50);
	CHECK(!strcmp(c->sandbox.root, "env") && c->sandbox.pool == 2 && !strcmp(c->sandbox.ram_budget, "50%") &&
	      c->sandbox.ram_budget_bytes == 0 && c->sandbox.ram_budget_percent == 50);
	CHECK(!strcmp(c->env.alpine, "3.24") && !strcmp(c->env.mirror, "https://dl-cdn.alpinelinux.org/alpine"));
	CHECK(c->env.repositories.n == 2 && !strcmp(c->env.repositories.v[0], "main") &&
	      !strcmp(c->env.repositories.v[1], "community"));
	CHECK(c->env.packages.n == 15 && !strcmp(c->env.packages.v[0], "alpine-base") &&
	      !strcmp(c->env.packages.v[14], "make"));
	CHECK(!strcmp(c->env.nix_cache, "https://cache.nixos.org") && c->env.nix_keys.n == 1 &&
	      !strcmp(c->env.nix_keys.v[0], "cache.nixos.org-1:6NCHdD59X431o0gWypbMrAURkbJ16ZPMQFGspcDShjY="));
	CHECK(!strcmp(c->env.store, "ram") && !strcmp(c->env.ram_store_max, "25%") &&
	      c->env.ram_store_max_bytes == 0 && c->env.ram_store_max_percent == 25 && c->env.scripts);
	CHECK(c->env.host_paths.n == 0 && c->env.home_files.n == 1 && !strcmp(c->env.home_files.v[0], ".gitconfig"));
	CHECK(!strcmp(c->env.user, "root") && c->env.keep == 5 && c->env.index_ttl == 3600);
	CHECK(!strcmp(c->providers.anthropic, "https://api.anthropic.com"));
	CHECK(!strcmp(c->providers.openai, "https://api.openai.com"));
	CHECK(!strcmp(c->providers.codex, "https://chatgpt.com/backend-api/codex"));
	CHECK(!strcmp(c->proxy.listen, "127.0.0.1:8787") && c->proxy.per_account == 4);
	CHECK(c->history.size == 1000);
	CHECK(c->slots[0].set && c->slots[0].n == 1 && !strcmp(c->slots[0].v[0], "builtin:help"));
	CHECK(c->slots[5].set && !strncmp(c->slots[5].v[0], "llm:Explain what happened", 25));
	CHECK(!c->slots[6].set && !c->slots[7].set && !c->slots[8].set);
	CHECK(c->slots[9].set && !strcmp(c->slots[9].v[0], "builtin:stop"));
	for (int i = 0; i < ST_HOOK_EVENTS; i++)
		CHECK(!c->events[i].set);
	for (int k = 0; k < ST_CK_COUNT; k++)
		CHECK(!c->keys[k].source || !strcmp(c->keys[k].source, "default"));
	/* the relative XDG_CONFIG_DIRS entry is ignored; the last directory is
	 * applied first */
	CHECK(c->n_files == 4);
	char p[200];
	CHECK(!strcmp(c->files[0].layer, "default") && !strcmp(c->files[0].path, "(built in)") &&
	      !strcmp(c->files[0].state, "loaded"));
	snprintf(p, sizeof p, "%s/s2/sting/config.toml", root);
	CHECK(!strcmp(c->files[1].layer, "system") && !strcmp(c->files[1].path, p) &&
	      !strcmp(c->files[1].state, "missing"));
	snprintf(p, sizeof p, "%s/s1/sting/config.toml", root);
	CHECK(!strcmp(c->files[2].path, p));
	snprintf(p, sizeof p, "%s/u/sting/config.toml", root);
	CHECK(!strcmp(c->files[3].layer, "user") && !strcmp(c->files[3].path, p));
	st_config_free(c);
	/* defaults alone; the embedded file is spec/default-config.toml */
	c = st_config_defaults();
	CHECK(c->n_files == 1 && c->agent.max_tokens == 16384);
	st_config_free(c);
	FILE *f = fopen("../../spec/default-config.toml", "rb");
	CHECK(f != NULL);
	if (f) {
		char *buf = malloc(st_config_default_toml_len + 1);
		size_t got = fread(buf, 1, st_config_default_toml_len + 1, f);
		CHECK(got == st_config_default_toml_len && !memcmp(buf, st_config_default_toml, got));
		free(buf);
		fclose(f);
	}
}

static void test_precedence(void)
{
	reset();
	char p[300], s1p[200], s2p[200], up[200];
	snprintf(s2p, sizeof s2p, "%s/s2/sting/config.toml", root);
	write_file(s2p, "model = \"openai/low\"\n[agent]\nmax_tokens = 10\nbash_timeout = 9\n");
	snprintf(s1p, sizeof s1p, "%s/s1/sting/config.toml", root);
	write_file(s1p, "model = \"openai/high\"\n\n[agent]\nmax_tokens = 11\n");
	snprintf(up, sizeof up, "%s/u/sting/config.toml", root);
	write_file(up, "agent.bash_timeout = 7\n[hooks]\nf6 = []\nf7 = [\"shell:make\", \"builtin:diff\"]\n"
		       "[hooks.on]\nshell.fail = \"llm:why {last}\"\n[sandbox]\nsize = \"512M\"\n");
	st_config *c = load(NULL, 0);
	CHECK(diags_are(c, ""));
	CHECK(!strcmp(c->model, "openai/high") && c->agent.max_tokens == 11 && c->agent.bash_timeout == 7);
	snprintf(p, sizeof p, "%s:1", s1p);
	CHECK(!strcmp(c->keys[ST_CK_MODEL].source, p));
	snprintf(p, sizeof p, "%s:4", s1p);
	CHECK(!strcmp(c->keys[ST_CK_AGENT_MAX_TOKENS].source, p));
	snprintf(p, sizeof p, "%s:1", up);
	CHECK(!strcmp(c->keys[ST_CK_AGENT_BASH_TIMEOUT].source, p));
	CHECK(c->slots[5].set && c->slots[5].n == 0);
	CHECK(c->slots[6].n == 2 && !strcmp(c->slots[6].v[1], "builtin:diff"));
	CHECK(c->events[0].set && !strcmp(c->events[0].v[0], "llm:why {last}"));
	CHECK(c->sandbox.size_bytes == 512LL << 20 && c->sandbox.size_percent == 0);
	CHECK(!strcmp(c->files[1].state, "loaded") && !strcmp(c->files[3].state, "loaded"));
	st_config_free(c);

	/* environment over files; --set over the environment, in order */
	setenv("STING_MODEL", "anthropic/env", 1);
	setenv("STING_OPENAI_BASE_URL", "http://env.example", 1);
	setenv("STING_CODEX_BASE_URL", "", 1); /* empty: not set */
	c = load(NULL, 0);
	CHECK(!strcmp(c->model, "anthropic/env") && !strcmp(c->keys[ST_CK_MODEL].source, "$STING_MODEL"));
	CHECK(!strcmp(c->providers.openai, "http://env.example"));
	CHECK(!strcmp(c->keys[ST_CK_CODEX_BASE_URL].source, "default"));
	st_config_free(c);
	const char *sets[] = {"model=openai/gpt-5.5", "judge.enabled=false", "agent={max_tokens=5,bash_timeout=3}",
			      "hooks.f1=[]", "'judge'.\"max_failures\" = 9", "model=\"openai/last\""};
	c = load(sets, ST_ARRAY_LEN(sets));
	CHECK(c->n_diags == 0);
	CHECK(!strcmp(c->model, "openai/last") && !strcmp(c->keys[ST_CK_MODEL].source, "--set"));
	CHECK(!c->judge.enabled && c->agent.max_tokens == 5 && c->agent.bash_timeout == 3);
	CHECK(c->slots[0].set && c->slots[0].n == 0 && c->judge.max_failures == 9);
	st_config_free(c);
	const char *verbatim[] = {"judge.model=openai/gpt-5.5 # not a comment"};
	c = load(verbatim, 1);
	CHECK(!strcmp(c->judge.model, "openai/gpt-5.5 # not a comment"));
	st_config_free(c);

	/* --config names the user file; $STING_CONFIG likewise, --config first */
	unsetenv("STING_MODEL");
	snprintf(p, sizeof p, "%s/other.toml", root);
	write_file(p, "model = \"openai/other\"\n");
	setenv("STING_CONFIG", s2p, 1);
	c = load(NULL, 0);
	CHECK(!strcmp(c->model, "openai/low")); /* s2 is now the user layer, over s1 */
	st_config_free(c);
	st_config_opts o = {.file = p};
	CHECK(st_config_load(&o, &c) == 0);
	CHECK(!strcmp(c->model, "openai/other") && !strcmp(c->files[c->n_files - 1].path, p));
	st_config_free(c);
	unsetenv("STING_CONFIG");

	/* a relative or empty XDG_CONFIG_HOME means $HOME/.config */
	setenv("XDG_CONFIG_HOME", "rel", 1);
	char *u = st_config_user_path(NULL);
	snprintf(p, sizeof p, "%s/home/.config/sting/config.toml", root);
	CHECK(u && !strcmp(u, p));
	free(u);
	setenv("XDG_CONFIG_HOME", "/x//y/../z/", 1);
	u = st_config_user_path(NULL);
	CHECK(u && !strcmp(u, "/x/z/sting/config.toml"));
	free(u);
	unsetenv("XDG_CONFIG_HOME");
	setenv("HOME", "", 1);
	CHECK(st_config_user_path(NULL) == NULL);
}

static void test_file_diagnostics(void)
{
	reset();
	char up[200];
	snprintf(up, sizeof up, "%s/u/sting/config.toml", root);
	write_file(up, "modle = \"x\"\n"
		       "[agent]\n"
		       "max_tokens = \"big\"\n"
		       "bash_timeout = 0\n"
		       "[judge]\n"
		       "model = \"gpt\"\n"
		       "max_failures = 1.5\n"
		       "[sandbox]\n"
		       "enabled = 2024-01-01\n"
		       "size = \"0%\"\n"
		       "[providers.mistral]\n"
		       "base_url = \"x\"\n"
		       "[providers.openai]\n"
		       "base_url = \"ftp://x\"\n"
		       "[proxy]\n"
		       "listen = \"localhost\"\n"
		       "per_account = 65\n"
		       "[history]\n"
		       "size = -1\n"
		       "[hooks]\n"
		       "f1 = 5\n"
		       "f2 = [\"builtin:diff\", 3, \"shell:\"]\n"
		       "f11 = \"builtin:help\"\n"
		       "  f3 = \"builtin:\\\"x\\u0001\"\n"
		       "[hooks.on]\n"
		       "shell.fail = \"llm:\"\n"
		       "shel.fail = \"llm:x\"\n"
		       "[judge.extra]\n"
		       "agent = 1\n");
	st_config *c = load(NULL, 0);
	st_buf w = {0};
	const char *P = up;
	st_buf_printf(&w, "%s:1:1: warning: unknown key \"modle\" (did you mean \"model\"?)\n", P);
	st_buf_printf(&w, "%s:3:1: error: agent.max_tokens: expected integer, got string\n", P);
	st_buf_printf(&w, "%s:4:1: error: agent.bash_timeout: must be between 1 and 1800, got 0\n", P);
	st_buf_printf(&w, "%s:6:1: error: judge.model: \"gpt\" is not provider/<id>\n", P);
	st_buf_printf(&w, "%s:7:1: error: judge.max_failures: expected integer, got float\n", P);
	st_buf_printf(&w, "%s:9:1: error: sandbox.enabled: expected boolean, got datetime\n", P);
	st_buf_printf(&w,
		      "%s:10:1: error: sandbox.size: \"0%%\" is not a size (N%%, or bytes with an optional k, M, "
		      "G or T suffix)\n",
		      P);
	st_buf_printf(&w, "%s:11:12: warning: unknown key \"providers.mistral\"\n", P);
	st_buf_printf(&w, "%s:14:1: error: providers.openai.base_url: \"ftp://x\" is not an http:// or https:// URL\n",
		      P);
	st_buf_printf(&w, "%s:16:1: error: proxy.listen: \"localhost\" is not host:port\n", P);
	st_buf_printf(&w, "%s:17:1: error: proxy.per_account: must be between 1 and 64, got 65\n", P);
	st_buf_printf(&w, "%s:19:1: error: history.size: must be between 0 and 100000, got -1\n", P);
	st_buf_printf(&w, "%s:21:1: error: hooks.f1: expected string or array, got integer\n", P);
	st_buf_printf(&w, "%s:22:1: error: hooks.f2[1]: expected string, got integer\n", P);
	st_buf_printf(&w, "%s:22:1: error: hooks.f2[2]: empty shell command\n", P);
	st_buf_printf(&w, "%s:23:1: warning: unknown key \"hooks.f11\" (did you mean \"hooks.f1\"?)\n", P);
	st_buf_printf(&w, "%s:24:3: error: hooks.f3: unknown builtin \"\\\"x\\u0001\"\n", P);
	st_buf_printf(&w, "%s:26:7: error: hooks.on.shell.fail: empty prompt\n", P);
	st_buf_printf(&w, "%s:27:1: warning: unknown key \"hooks.on.shel\" (did you mean \"hooks.on.shell\"?)\n", P);
	st_buf_printf(&w, "%s:28:8: warning: unknown key \"judge.extra\"\n", P);
	CHECK(diags_are(c, w.p));
	CHECK(c->n_diags > 0 && c->diags[0].warning && !c->diags[1].warning);
	/* every bad key kept the layer below */
	CHECK(c->agent.max_tokens == 16384 && c->agent.bash_timeout == 120 && !strcmp(c->judge.model, ""));
	CHECK(c->slots[0].n == 1 && !strcmp(c->slots[1].v[0], "builtin:diff") && !c->events[0].set);
	CHECK(!strcmp(c->files[3].state, "loaded"));
	st_config_free(c);
	st_buf_free(&w);

	/* syntax error: the whole file is skipped */
	write_file(up, "model = \"openai/x\"\n[agent\n");
	c = load(NULL, 0);
	st_buf_printf(&w, "%s:2:7: error: ", up);
	char *got = diags(c);
	CHECK(!strncmp(got, w.p, w.n) && c->n_diags == 1);
	free(got);
	CHECK(!strcmp(c->model, "anthropic/claude-haiku-4-5") && !strcmp(c->files[3].state, "invalid"));
	st_config_free(c);
	st_buf_free(&w);

	/* unreadable files and missing named ones */
	if (geteuid() != 0) {
		write_file(up, "model = \"openai/x\"\n");
		chmod(up, 0);
		c = load(NULL, 0);
		st_buf_printf(&w, "%s: error: permission denied\n", up);
		CHECK(diags_are(c, w.p));
		st_config_free(c);
		st_buf_free(&w);
		chmod(up, 0644);
	}
	unlink(up);
	mkdir(up, 0700);
	c = load(NULL, 0);
	st_buf_printf(&w, "%s: error: is a directory\n", up);
	CHECK(diags_are(c, w.p));
	CHECK(!strcmp(c->files[3].state, "invalid"));
	st_config_free(c);
	st_buf_free(&w);
	rmdir(up);
	c = load(NULL, 0); /* a missing ambient file is no problem */
	CHECK(c->n_diags == 0 && !strcmp(c->files[3].state, "missing"));
	st_config_free(c);
	setenv("STING_CONFIG", "/nonexistent/sting.toml", 1);
	c = load(NULL, 0);
	CHECK(diags_are(c, "/nonexistent/sting.toml: error: no such file\n"));
	st_config_free(c);
	unsetenv("STING_CONFIG");

	/* the environment layer: one diagnostic per bad variable, values quoted */
	setenv("STING_MODEL", "bad", 1);
	setenv("STING_ANTHROPIC_BASE_URL", "x\x01\xff\"", 1);
	c = load(NULL, 0);
	CHECK(diags_are(c, "$STING_MODEL: error: model: \"bad\" is not provider/<id>\n"
			   "$STING_ANTHROPIC_BASE_URL: error: providers.anthropic.base_url: \"x\\u0001\xEF\xBF\xBD\\\"\" "
			   "is not an http:// or https:// URL\n"));
	CHECK(!strcmp(c->model, "anthropic/claude-haiku-4-5"));
	st_config_free(c);
	unsetenv("STING_MODEL");
	unsetenv("STING_ANTHROPIC_BASE_URL");
}

static void set_error(const char *arg, const char *want);

/* The [sandbox] and [env] keys of spec/env.md: element and whole-key
 * problems, types, the values kept, and --set with array keys. */
static void test_env_keys(void)
{
	reset();
	char up[200];
	snprintf(up, sizeof up, "%s/u/sting/config.toml", root);
	write_file(up, "[sandbox]\n"
		       "root = \"chroot\"\n"
		       "pool = 17\n"
		       "ram_budget = \"0%\"\n"
		       "[env]\n"
		       "alpine = \"3\"\n"
		       "mirror = \"dl-cdn\"\n"
		       "repositories = [\"main\", \"main\", \"Main\"]\n"
		       "packages = [\"bash\", \"py thon\", \"nix:\", \"nix:hello\", \"foo@edge>=1.0\"]\n"
		       "nix_keys = [\"nokey\", \"k:AAAA\", \"a\\u0000b:6NCHdD59X431o0gWypbMrAURkbJ16ZPMQFGspcDShjY=\"]\n"
		       "store = \"tmpfs\"\n"
		       "ram_store_max = \"25 %\"\n"
		       "scripts = \"yes\"\n"
		       "host_paths = [\"/\", \"/a/../b\", \"/a/\", \"/ok\", \"/a\\u0000b\"]\n"
		       "home_files = [\"/abs\", \"a//b\", \"./x\", \"ok/file\", \"\"]\n"
		       "user = \"nobody\"\n"
		       "keep = 0\n"
		       "index_ttl = 604801\n");
	st_config *c = load(NULL, 0);
	st_buf w = {0};
	const char *P = up;
	st_buf_printf(&w, "%s:2:1: error: sandbox.root: \"chroot\" is not env or host\n", P);
	st_buf_printf(&w, "%s:3:1: error: sandbox.pool: must be between 0 and 16, got 17\n", P);
	st_buf_printf(&w,
		      "%s:4:1: error: sandbox.ram_budget: \"0%%\" is not a size (N%%, or bytes with an optional k, "
		      "M, G or T suffix)\n",
		      P);
	st_buf_printf(&w, "%s:6:1: error: env.alpine: \"3\" is not an Alpine release (N.N or edge)\n", P);
	st_buf_printf(&w, "%s:7:1: error: env.mirror: \"dl-cdn\" is not an http:// or https:// URL\n", P);
	st_buf_printf(&w, "%s:8:1: error: env.repositories[1]: \"main\" is listed twice\n", P);
	st_buf_printf(&w,
		      "%s:8:1: error: env.repositories[2]: \"Main\" is not a repository (a name, or [v2|ndx] [@tag] "
		      "url [component…], or set [-default] key=value)\n",
		      P);
	static const char pkg[] =
	    " is not a package (name[@tag][op version], nix:<attribute> or nix:/nix/store/<hash>-<name>)\n";
	st_buf_printf(&w, "%s:9:1: error: env.packages[1]: \"py thon\"%s", P, pkg);
	st_buf_printf(&w, "%s:9:1: error: env.packages[2]: \"nix:\"%s", P, pkg);
	st_buf_printf(&w,
		      "%s:10:1: error: env.nix_keys[0]: \"nokey\" is not a Nix public key (name:base64 of 32 "
		      "bytes)\n",
		      P);
	st_buf_printf(&w,
		      "%s:10:1: error: env.nix_keys[1]: \"k:AAAA\" is not a Nix public key (name:base64 of 32 "
		      "bytes)\n",
		      P);
	st_buf_printf(&w, "%s:11:1: error: env.store: \"tmpfs\" is not ram or disk\n", P);
	st_buf_printf(&w,
		      "%s:12:1: error: env.ram_store_max: \"25 %%\" is not a size (N%%, or bytes with an optional "
		      "k, M, G or T suffix)\n",
		      P);
	st_buf_printf(&w, "%s:13:1: error: env.scripts: expected boolean, got string\n", P);
	st_buf_printf(&w, "%s:14:1: error: env.host_paths[0]: \"/\" is not an absolute path\n", P);
	st_buf_printf(&w, "%s:14:1: error: env.host_paths[1]: \"/a/../b\" is not an absolute path\n", P);
	st_buf_printf(&w, "%s:14:1: error: env.host_paths[2]: \"/a/\" is not an absolute path\n", P);
	st_buf_printf(&w, "%s:15:1: error: env.home_files[0]: \"/abs\" is not a path relative to $HOME\n", P);
	st_buf_printf(&w, "%s:15:1: error: env.home_files[1]: \"a//b\" is not a path relative to $HOME\n", P);
	st_buf_printf(&w, "%s:15:1: error: env.home_files[2]: \"./x\" is not a path relative to $HOME\n", P);
	st_buf_printf(&w, "%s:15:1: error: env.home_files[4]: \"\" is not a path relative to $HOME\n", P);
	st_buf_printf(&w, "%s:16:1: error: env.user: \"nobody\" is not root or self\n", P);
	st_buf_printf(&w, "%s:17:1: error: env.keep: must be between 1 and 1000, got 0\n", P);
	st_buf_printf(&w, "%s:18:1: error: env.index_ttl: must be between 0 and 604800, got 604801\n", P);
	CHECK(diags_are(c, w.p));
	st_buf_free(&w);
	/* a key with any problem keeps the layer below, whole */
	CHECK(!strcmp(c->sandbox.root, "env") && c->sandbox.pool == 2 && c->sandbox.ram_budget_percent == 50);
	CHECK(!strcmp(c->env.alpine, "3.24") && c->env.repositories.n == 2 && c->env.packages.n == 15);
	CHECK(c->env.nix_keys.n == 1 && c->env.host_paths.n == 0 && c->env.home_files.n == 1);
	CHECK(!strcmp(c->env.store, "ram") && c->env.scripts && c->env.keep == 5 && c->env.index_ttl == 3600);
	CHECK(!strcmp(c->keys[ST_CK_ENV_PACKAGES].source, "default"));
	st_config_free(c);

	/* types: the whole value, then each element */
	write_file(up, "[env]\n"
		       "repositories = \"main\"\n"
		       "packages = [\"bash\", 1, true]\n"
		       "nix_keys = [[\"nested\"]]\n"
		       "keep = \"5\"\n");
	c = load(NULL, 0);
	st_buf_printf(&w, "%s:2:1: error: env.repositories: expected array, got string\n", P);
	st_buf_printf(&w, "%s:3:1: error: env.packages[1]: expected string, got integer\n", P);
	st_buf_printf(&w, "%s:3:1: error: env.packages[2]: expected string, got boolean\n", P);
	st_buf_printf(&w, "%s:4:1: error: env.nix_keys[0]: expected string, got array\n", P);
	st_buf_printf(&w, "%s:5:1: error: env.keep: expected integer, got string\n", P);
	CHECK(diags_are(c, w.p));
	st_buf_free(&w);
	st_config_free(c);

	/* valid values; repositories expand against the mirror and release
	 * set earlier in the same file */
	write_file(up, "[sandbox]\nroot = \"host\"\npool = 0\nram_budget = \"8G\"\n"
		       "[env]\nalpine = \"edge\"\nmirror = \"http://m.example/alpine\"\n"
		       "repositories = [\"main\", \"set -default base=https://m.example\", \"@edge ${base}/edge\", "
		       "\"/srv/local\"]\n"
		       "packages = [\"python3>=3.14\", \"foo@edge\", \"!bar\", \"nix:hello\"]\n"
		       "nix_keys = []\nstore = \"disk\"\nram_store_max = \"1k\"\nscripts = false\n"
		       "host_paths = [\"/opt/toolchain\", \"/data\"]\nhome_files = [\".config/git/ignore\"]\n"
		       "user = \"self\"\nkeep = 1000\nindex_ttl = 0\n");
	c = load(NULL, 0);
	CHECK(diags_are(c, ""));
	CHECK(!strcmp(c->sandbox.root, "host") && c->sandbox.pool == 0 &&
	      c->sandbox.ram_budget_bytes == 8LL << 30 && c->sandbox.ram_budget_percent == 0);
	CHECK(!strcmp(c->env.alpine, "edge") && !strcmp(c->env.mirror, "http://m.example/alpine"));
	CHECK(c->env.repositories.n == 4 && !strcmp(c->env.repositories.v[2], "@edge ${base}/edge"));
	CHECK(c->env.packages.n == 4 && !strcmp(c->env.packages.v[3], "nix:hello") && c->env.nix_keys.n == 0);
	CHECK(!strcmp(c->env.store, "disk") && c->env.ram_store_max_bytes == 1024 &&
	      c->env.ram_store_max_percent == 0 && !c->env.scripts);
	CHECK(c->env.host_paths.n == 2 && !strcmp(c->env.host_paths.v[1], "/data"));
	CHECK(c->env.home_files.n == 1 && !strcmp(c->env.home_files.v[0], ".config/git/ignore"));
	CHECK(!strcmp(c->env.user, "self") && c->env.keep == 1000 && c->env.index_ttl == 0);
	st_config_free(c);
	unlink(up);

	/* --set: an array is TOML, anything else the string verbatim */
	const char *sets[] = {"env.packages=[\"bash\", \"nix:hello\"]", "env.host_paths=[]", "sandbox.pool=16"};
	c = load(sets, ST_ARRAY_LEN(sets));
	CHECK(c->n_diags == 0 && c->env.packages.n == 2 && !strcmp(c->env.packages.v[1], "nix:hello"));
	CHECK(c->env.host_paths.n == 0 && c->sandbox.pool == 16 &&
	      !strcmp(c->keys[ST_CK_ENV_PACKAGES].source, "--set"));
	st_config_free(c);
	set_error("env.packages=bash", "--set env.packages=bash: env.packages: expected array, got string");
	set_error("env.home_files=[\"ok\", \"/abs\"]",
		  "--set env.home_files=[\"ok\", \"/abs\"]: env.home_files[1]: \"/abs\" is not a path relative to "
		  "$HOME");
	set_error("env.repositories=[]",
		  "--set env.repositories=[]: env.repositories: must have between 1 and 32 repositories, got 0");
	set_error("env.keep=[1]", "--set env.keep=[1]: env.keep: expected integer, got array");
}

static void set_error(const char *arg, const char *want)
{
	const char *sets[] = {"model=openai/fine", arg};
	st_config_opts o = {.sets = sets, .n_sets = 2};
	st_config *c = NULL;
	int rc = st_config_load(&o, &c);
	CHECK(rc == -1);
	if (rc == 0) {
		st_config_free(c);
		return;
	}
	if (strcmp(st_errmsg(), want)) {
		fprintf(stderr, "--set error:\n%s\n--- want:\n%s\n", st_errmsg(), want);
		failures++;
	}
}

static void test_set_errors(void)
{
	reset();
	set_error("nokey", "--set nokey: expected KEY=VALUE");
	set_error("a b=1", "--set a b=1: invalid key \"a b\"");
	set_error("=1", "--set =1: invalid key \"\"");
	set_error("x.y=1", "--set x.y=1: unknown key \"x\"");
	set_error("agent.max_token=1", "--set agent.max_token=1: unknown key \"agent.max_token\" (did you mean "
				       "\"agent.max_tokens\"?)");
	set_error("judge.enabled=maybe", "--set judge.enabled=maybe: judge.enabled: expected boolean, got string");
	set_error("agent.max_tokens=0", "--set agent.max_tokens=0: agent.max_tokens: must be between 1 and 1000000, "
					"got 0");
	set_error("model=gpt", "--set model=gpt: model: \"gpt\" is not provider/<id>");
	set_error("agent=5", "--set agent=5: agent: expected table, got integer");
	set_error("hooks.f2=builtin:fly", "--set hooks.f2=builtin:fly: hooks.f2: unknown builtin \"fly\"");
	set_error("hooks.f2=[\"builtin:help\", \"x\"]",
		  "--set hooks.f2=[\"builtin:help\", \"x\"]: hooks.f2[1]: action must start with builtin:, shell: or "
		  "llm:");
	/* values: size and host:port grammars */
	static const struct {
		const char *set;
		bool ok;
	} vals[] = {
		{"sandbox.size=\"1\"", true},    {"sandbox.size=100%", true},     {"sandbox.size=1%", true},
		{"sandbox.size=1", false}, /* an integer, not a string */
		{"sandbox.size=8T", true},       {"sandbox.size=0", false},       {"sandbox.size=101%", false},
		{"sandbox.size=0%", false},      {"sandbox.size=5K", false},      {"sandbox.size=5m", false},
		{"sandbox.size= 5", false},      {"sandbox.size=-5", false},      {"sandbox.size=%", false},
		{"sandbox.size=9999999999T", false},
		{"proxy.listen=[::1]:80", true}, {"proxy.listen=h:65535", true},  {"proxy.listen=h:08080", true},
		{"proxy.listen=[]:80", false},   {"proxy.listen=:80", false},     {"proxy.listen=h:0", false},
		{"proxy.listen=h:65536", false}, {"proxy.listen=a:b:80", false},  {"proxy.listen=[::1]80", false},
		{"proxy.listen=h:", false},      {"proxy.listen=h:+80", false},
		{"providers.codex.base_url=https://", true}, {"providers.codex.base_url=HTTP://x", false},
		{"judge.model=", true},          {"judge.model=anthropic/", false}, {"model=openai/x", true},
	};
	for (size_t i = 0; i < ST_ARRAY_LEN(vals); i++) {
		const char *sets[] = {vals[i].set};
		st_config_opts o = {.sets = sets, .n_sets = 1};
		st_config *c = NULL;
		int rc = st_config_load(&o, &c);
		if ((rc == 0) != vals[i].ok) {
			fprintf(stderr, "%s: rc %d (%s)\n", vals[i].set, rc, rc ? st_errmsg() : "");
			failures++;
		}
		if (rc == 0)
			st_config_free(c);
	}
	int64_t b;
	int pct;
	CHECK(st_config_parse_size("3k", &b, &pct) == 0 && b == 3072 && pct == 0);
	CHECK(st_config_parse_size("7%", &b, &pct) == 0 && b == 0 && pct == 7);
	CHECK(st_config_parse_size("2G", &b, &pct) == 0 && b == 2LL << 30);
	CHECK(st_config_valid_model("openai/x") && !st_config_valid_model("openai/") && st_config_valid_model("x/y"));
	CHECK(st_config_valid_model("long-custom_provider.id/organization/model.v2"));
	CHECK(st_config_valid_model("openai-codex/gpt-5"));
	CHECK(!st_config_valid_model("/model") && !st_config_valid_model("provider/"));
	CHECK(st_config_valid_model("openai/gpt-5.5 # not a comment"));
	CHECK(st_config_valid_model("provider/model with literal spaces/#suffix"));
}

static void test_args(void)
{
	char *argv[] = {"sting", "--config", "/a", "--set", "x=1", "--set=y=2", "--config=/b", "ask", "--set", "z", NULL};
	int i = 1;
	st_config_opts o;
	CHECK(st_config_args(10, argv, &i, &o) == 0);
	CHECK(i == 7 && !strcmp(o.file, "/b") && o.n_sets == 2 && !strcmp(o.sets[0], "x=1") &&
	      !strcmp(o.sets[1], "y=2"));
	const st_config_opts *r = st_config_options();
	CHECK(r->n_sets == 2 && !strcmp(r->file, "/b") && r->sets != o.sets);
	st_config_opts_free(&o);
	char *bad[] = {"sting", "--set", NULL};
	i = 1;
	CHECK(st_config_args(2, bad, &i, &o) == -1 && !strcmp(st_errmsg(), "flag needs an argument: --set"));
	char *bad2[] = {"sting", "--config", NULL};
	i = 1;
	CHECK(st_config_args(2, bad2, &i, &o) == -1 && !strcmp(st_errmsg(), "flag needs an argument: --config"));
	char *none[] = {"sting", "-c", "x", NULL};
	i = 1;
	CHECK(st_config_args(3, none, &i, &o) == 0 && i == 1 && !o.file && !o.n_sets);
	st_config_opts_free(&o);
}

/* Run `sting config ...` in-process with stdout and stderr captured. */
static int run_config(int argc, char **argv, char **out, char **err)
{
	char op[200], ep[200];
	snprintf(op, sizeof op, "%s/out", root);
	snprintf(ep, sizeof ep, "%s/err", root);
	fflush(stdout);
	fflush(stderr);
	int so = dup(1), se = dup(2);
	int fo = open(op, O_WRONLY | O_CREAT | O_TRUNC, 0600), fe = open(ep, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	dup2(fo, 1);
	dup2(fe, 2);
	int rc = cmd_config(argc, argv);
	fflush(stdout);
	fflush(stderr);
	dup2(so, 1);
	dup2(se, 2);
	close(so);
	close(se);
	close(fo);
	close(fe);
	const char *paths[2] = {op, ep};
	char **res[2] = {out, err};
	for (int k = 0; k < 2; k++) {
		st_buf b = {0};
		st_buf_puts(&b, "");
		FILE *f = fopen(paths[k], "r");
		char chunk[4096];
		size_t n;
		while ((n = fread(chunk, 1, sizeof chunk, f)) > 0)
			st_buf_put(&b, chunk, n);
		fclose(f);
		*res[k] = b.p;
	}
	return rc;
}

static void test_commands(void)
{
	reset();
	char up[200], s1p[200];
	snprintf(up, sizeof up, "%s/u/sting/config.toml", root);
	snprintf(s1p, sizeof s1p, "%s/s1/sting/config.toml", root);
	write_file(s1p, "[proxy]\nper_account = 8\n");
	write_file(up, "model = \"openai/gpt-5.5\"\n[hooks]\nf6 = []\nf2 = [\"builtin:diff\", \"shell:make \\\"a\\tb\\\"\"]\n"
		       "[hooks.on]\nagent.done = \"llm:ok\"\nsize = 1\n");
	char *argv0[] = {"sting", "--set", "judge.enabled=false", NULL};
	int i = 1;
	st_config_opts o;
	CHECK(st_config_args(3, argv0, &i, &o) == 0);
	st_config_opts_free(&o);
	char *out, *err;
	char *show[] = {"config", "show", NULL};
	CHECK(run_config(2, show, &out, &err) == 0);
	st_buf w = {0};
	st_buf_printf(&w,
		      "model = \"openai/gpt-5.5\"  # %s:1\n"
		      "\n[agent]\nmax_tokens = 16384  # default\nbash_timeout = 120  # default\n"
		      "\n[judge]\nenabled = false  # --set\nmodel = \"\"  # default\nspec_checks = true  # default\n"
		      "max_failures = 5  # default\n"
		      "\n[sandbox]\nenabled = true  # default\nnetwork = true  # default\nsize = \"50%%\"  # default\n"
		      "root = \"env\"  # default\npool = 2  # default\nram_budget = \"50%%\"  # default\n"
		      "\n[env]\nalpine = \"3.24\"  # default\n"
		      "mirror = \"https://dl-cdn.alpinelinux.org/alpine\"  # default\n"
		      "repositories = [\"main\", \"community\"]  # default\n"
		      "packages = [\"alpine-base\", \"bash\", \"coreutils\", \"findutils\", \"grep\", \"sed\", \"gawk\", "
		      "\"diffutils\", \"patch\", \"git\", \"curl\", \"ca-certificates\", \"python3\", \"python3-pyc\", "
		      "\"make\"]  # default\n"
		      "nix_cache = \"https://cache.nixos.org\"  # default\n"
		      "nix_keys = [\"cache.nixos.org-1:6NCHdD59X431o0gWypbMrAURkbJ16ZPMQFGspcDShjY=\"]  # default\n"
		      "store = \"ram\"  # default\nram_store_max = \"25%%\"  # default\nscripts = true  # default\n"
		      "host_paths = []  # default\nhome_files = [\".gitconfig\"]  # default\n"
		      "user = \"root\"  # default\nkeep = 5  # default\nindex_ttl = 3600  # default\n"
		      "\n[providers.anthropic]\nbase_url = \"https://api.anthropic.com\"  # default\n"
		      "\n[providers.openai]\nbase_url = \"https://api.openai.com\"  # default\n"
		      "\n[providers.codex]\nbase_url = \"https://chatgpt.com/backend-api/codex\"  # default\n"
		      "\n[proxy]\nlisten = \"127.0.0.1:8787\"  # default\nper_account = 8  # %s:2\n"
		      "\n[history]\nsize = 1000  # default\n"
		      "\n[hooks]\nf1 = \"builtin:help\"  # default\n"
		      "f2 = [\"builtin:diff\", \"shell:make \\\"a\\tb\\\"\"]  # %s:4\n"
		      "f3 = \"builtin:apply\"  # default\nf4 = \"builtin:judge\"  # default\n"
		      "f5 = \"builtin:agents\"  # default\nf6 = []  # %s:3\n"
		      "f10 = \"builtin:stop\"  # default\n"
		      "\n[hooks.on]\nagent.done = \"llm:ok\"  # %s:6\n",
		      up, s1p, up, up, up);
	CHECK(!strcmp(out, w.p));
	if (strcmp(out, w.p))
		fprintf(stderr, "config show:\n%s--- want:\n%s", out, w.p);
	st_buf_free(&w);
	st_buf_printf(&w, "%s:7:1: warning: unknown key \"hooks.on.size\"\n", up);
	CHECK(!strcmp(err, w.p));
	if (strcmp(err, w.p))
		fprintf(stderr, "stderr:\n%s--- want:\n%s", err, w.p);
	st_buf_free(&w);
	free(out);
	free(err);

	char *json[] = {"config", "show", "--json", NULL};
	CHECK(run_config(3, json, &out, &err) == 0);
	CHECK(!strncmp(out, "{\"agent\":{\"bash_timeout\":{\"type\":\"integer\",\"value\":\"120\"}", 56));
	CHECK(strstr(out, "\"on\":{\"agent\":{\"done\":{\"type\":\"string\",\"value\":\"llm:ok\"}}}") != NULL);
	CHECK(strstr(out, "\"f6\":[]") != NULL && out[strlen(out) - 1] == '\n');
	free(out);
	free(err);

	char *path[] = {"config", "path", NULL};
	CHECK(run_config(2, path, &out, &err) == 0);
	st_buf_printf(&w,
		      "default\t(built in)\tloaded\nsystem\t%s/s2/sting/config.toml\tmissing\n"
		      "system\t%s\tloaded\nuser\t%s\tloaded\n",
		      root, s1p, up);
	CHECK(!strcmp(out, w.p));
	st_buf_free(&w);
	free(out);
	free(err);

	char *check[] = {"config", "check", NULL};
	CHECK(run_config(2, check, &out, &err) == 1);
	CHECK(strstr(out, "warning: unknown key \"hooks.on.size\"") && !err[0]);
	free(out);
	free(err);
	char other[200];
	snprintf(other, sizeof other, "%s/ok.toml", root);
	write_file(other, "model = \"openai/x\"\n");
	char *check_ok[] = {"config", "check", other, NULL};
	CHECK(run_config(3, check_ok, &out, &err) == 0 && !out[0] && !err[0]);
	free(out);
	free(err);
	snprintf(other, sizeof other, "%s/missing.toml", root);
	CHECK(run_config(3, check_ok, &out, &err) == 1);
	st_buf_printf(&w, "%s: error: no such file\n", other);
	CHECK(!strcmp(out, w.p));
	st_buf_free(&w);
	free(out);
	free(err);

	/* init: writes the defaults verbatim, refuses to overwrite */
	unlink(up);
	char d[200];
	snprintf(d, sizeof d, "%s/u/sting", root);
	rmdir(d);
	char *init[] = {"config", "init", NULL};
	CHECK(run_config(2, init, &out, &err) == 0);
	st_buf_printf(&w, "%s\n", up);
	CHECK(!strcmp(out, w.p));
	st_buf_free(&w);
	free(out);
	free(err);
	struct stat st;
	CHECK(stat(d, &st) == 0 && (st.st_mode & 0777) == 0700);
	CHECK(stat(up, &st) == 0 && (size_t)st.st_size == st_config_default_toml_len);
	CHECK(run_config(2, init, &out, &err) == 1);
	st_buf_printf(&w, "sting: %s exists\n", up);
	CHECK(!out[0] && !strcmp(err, w.p));
	st_buf_free(&w);
	free(out);
	free(err);

	/* --set problems: status 2 */
	char *argv1[] = {"sting", "--set", "nokey", NULL};
	i = 1;
	CHECK(st_config_args(3, argv1, &i, &o) == 0);
	st_config_opts_free(&o);
	CHECK(run_config(2, show, &out, &err) == 2);
	CHECK(!out[0] && !strcmp(err, "sting: --set nokey: expected KEY=VALUE\n"));
	free(out);
	free(err);
	char *usage[] = {"config", "show", "--toml", NULL};
	CHECK(run_config(3, usage, &out, &err) == 2);
	CHECK(!strcmp(err, "usage: sting config path|show [--json]|check [FILE]|init\n"));
	free(out);
	free(err);
	char *argv2[] = {"sting", NULL};
	i = 1;
	CHECK(st_config_args(1, argv2, &i, &o) == 0);
}

/* The shared cases, against the built binary (spec/config.md
 * "Conformance"). */
static void test_vectors(void)
{
	DIR *d = opendir("../../spec/vectors/config");
	int cases = 0;
	struct dirent *e;
	while (d && (e = readdir(d)))
		cases += e->d_type == DT_DIR && e->d_name[0] != '.';
	if (d)
		closedir(d);
	if (!cases) {
		fprintf(stderr, "test_config: no cases in spec/vectors/config\n");
		failures++;
		return;
	}
	char cwd[PATH_MAX], cmd[PATH_MAX + 64];
	CHECK(getcwd(cwd, sizeof cwd) != NULL);
	snprintf(cmd, sizeof cmd, "../../spec/vectors/config/run.sh %s/bin/sting", cwd);
	CHECK(system(cmd) == 0);
}

int main(void)
{
	snprintf(root, sizeof root, "/tmp/sting-test-config-XXXXXX");
	if (!mkdtemp(root))
		return 1;
	snprintf(sys1, sizeof sys1, "%s/s1", root);
	snprintf(sys2, sizeof sys2, "%s/s2", root);
	snprintf(user, sizeof user, "%s/u", root);
	test_defaults();
	test_precedence();
	test_file_diagnostics();
	test_set_errors();
	test_env_keys();
	test_args();
	test_commands();
	test_vectors();
	char cmd[128];
	snprintf(cmd, sizeof cmd, "rm -rf %s", root);
	if (system(cmd) != 0)
		failures++;
	if (failures) {
		fprintf(stderr, "test_config: %d failure(s)\n", failures);
		return 1;
	}
	puts("test_config: ok");
	return 0;
}
