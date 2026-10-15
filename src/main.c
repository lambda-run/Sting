/* sting - inverted terminal agent harness (C implementation).
 *
 * Arguments follow spec/shell.md "Running as the user's shell": global
 * options, then a subcommand, else terminal options; anything else (and no
 * terminal) is bash's, so sting can be the user's login shell.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cmd.h"
#include "sting/base.h"
#include "sting/config.h"

#ifndef STING_VERSION
#define STING_VERSION "dev"
#endif

struct command {
	const char *name;
	const char *summary;
	int (*run)(int argc, char **argv);
	bool config; /* load the configuration first (diagnostics on stderr) */
};

/* Sorted by name: usage lists them in this order. help, shell and version
 * are dispatched by main itself. */
static const struct command commands[] = {
	{"accounts", "list provider accounts: sting accounts [--json]", cmd_accounts, false},
	{"ask", "run one agent task headless in a RAM sandbox; exit 0 only if the judge passes", cmd_ask, true},
	{"ast", "print the Bash AST record of a file (spec/vectors/bash/README.md)", cmd_ast, false},
	{"attach", "join a running session as a remote terminal (no PTY passthrough)", cmd_attach, false},
	{"bench", "measure footprint and throughput (JSON lines {name, value, unit, conditions})", cmd_bench, false},
	{"check", "check provider credentials: sting check [PROVIDER] [--json]", cmd_check, false},
	{"classify", "route input as shell or llm (spec/classify.md)", cmd_classify, false},
	{"config", "show, check or create the configuration: sting config path|show [--json]|check [FILE]|init",
	 cmd_config, false},
	{"env", "build, inspect and use agent environments (Alpine roots kept in RAM)", cmd_env, false},
	{"help", "print this help", NULL, false},
	{"llm", "stream one model turn: sting llm [--model provider/id] [--json] \"prompt\"", cmd_llm, true},
	{"login", "log in with any provider: sting login [PROVIDER] [--headless]", cmd_login, false},
	{"logout", "remove provider accounts: sting logout PROVIDER [--all|--account ID]", cmd_logout, false},
	{"providers", "list supported providers: sting providers [--json]", cmd_providers, false},
	{"proxy", "serve /v1/messages and /v1/responses with Sting's credentials; GET /v1/usage, /v1/requests",
	 cmd_proxy, true},
	{"sandbox", "run a command in a RAM overlay of a directory, then list (or --apply) its changes", cmd_sandbox,
	 true},
	{"serve", "host a headless session (shell + agents) for `sting attach` clients", cmd_serve, false},
	{"shell", "the inverted terminal (default): valid bash runs, everything else goes to the agent", NULL, false},
	{"toml", "decode TOML 1.1.0 from stdin and print it as toml-test tagged JSON", cmd_toml, false},
	{"usage", "show provider account usage: sting usage [--json]", cmd_usage, false},
	{"version", "print the version", NULL, false},
};

static void usage(void)
{
	fputs("usage: sting [--config FILE] [--set KEY=VALUE]... [terminal options]\n"
	      "       sting [--config FILE] [--set KEY=VALUE]... command [args]\n"
	      "       sting [bash options] [-c command | script] [args]\n"
	      "\n"
	      "On a terminal, sting starts the inverted terminal: valid bash runs,\n"
	      "everything else goes to the agent. Otherwise it runs bash with the same\n"
	      "arguments, so it can be the login shell.\n"
	      "\n"
	      "terminal options:\n"
	      "  --session NAME  --model provider/id  --no-sandbox  --no-net\n"
	      "  -l, --login  -i  --noprofile  --norc  --rcfile FILE  --init-file FILE\n"
	      "\n"
	      "commands:\n",
	      stdout);
	for (size_t i = 0; i < sizeof commands / sizeof commands[0]; i++)
		printf("  %-10s %s\n", commands[i].name, commands[i].summary);
}

/* A subcommand; those that use the configuration load it first and report
 * its diagnostics on stderr (spec/config.md "Diagnostics"). */
static int run(const struct command *c, const st_config_opts *g, int argc, char **argv)
{
	if (!c->run) {
		fprintf(stderr, "sting: %s is not built into this binary\n", c->name);
		return 2;
	}
	st_config *conf = NULL;
	if (c->config) {
		if (st_config_load(g, &conf) < 0) {
			fprintf(stderr, "sting: %s\n", st_errmsg());
			return 2;
		}
		st_config_print_diags(conf, stderr, false);
		st_config_set_current(conf);
	}
	int code = c->run(argc, argv);
	if (conf) {
		st_config_set_current(NULL);
		st_config_free(conf);
	}
	return code;
}

/* Rule 4: become the first bash on PATH with args, environment unchanged.
 * Returns only on failure. */
static int exec_bash(bool login, int n, char **args)
{
	char **av = st_xcalloc((size_t)n + 2, sizeof *av);
	av[0] = login ? "-bash" : "bash";
	memcpy(av + 1, args, (size_t)n * sizeof *args);
	execvp("bash", av);
	int e = errno;
	free(av);
	if (e == ENOENT) {
		fputs("sting: bash not found in PATH\n", stderr);
		return 127;
	}
	char msg[256];
	snprintf(msg, sizeof msg, "%s", strerror(e));
	if (msg[0] >= 'A' && msg[0] <= 'Z')
		msg[0] = (char)(msg[0] - 'A' + 'a');
	fprintf(stderr, "sting: bash: %s\n", msg);
	return 126;
}

/* The option name of a terminal-only option (--session, --model,
 * --no-sandbox, --no-net, with or without =VALUE), else NULL. */
static const char *terminal_only(const char *a)
{
	static const char *const names[] = {"--session", "--model", "--no-sandbox", "--no-net"};
	for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
		size_t n = strlen(names[i]);
		if (!strncmp(a, names[i], n) && (a[n] == 0 || (a[n] == '=' && i < 2)))
			return names[i];
	}
	return NULL;
}

/* Terminal-only options among bash's leading options are a usage error
 * (rule 4). Scans up to the first operand, `--`, `-` or `+`; -o/+o/-O/+O
 * (one value per letter in a cluster), --rcfile and --init-file take the
 * next argument. Returns 0 or the exit status 2. */
static int check_bash_args(int n, char **args)
{
	for (int i = 0; i < n; i++) {
		const char *a = args[i];
		if ((a[0] != '-' && a[0] != '+') || !a[1] || !strcmp(a, "--"))
			return 0;
		const char *t = terminal_only(a);
		if (t) {
			fprintf(stderr, "sting: %s only applies to the interactive terminal\n", t);
			return 2;
		}
		if (!strcmp(a, "--rcfile") || !strcmp(a, "--init-file")) {
			i++;
		} else if (a[1] != '-') {
			for (const char *p = a + 1; *p; p++)
				if (*p == 'o' || *p == 'O')
					i++;
		}
	}
	return 0;
}

enum { TERM_ALL = -1, TERM_NEEDS_ARG = -2 };

/* Parses args as terminal options into t. TERM_ALL when every argument is
 * one, TERM_NEEDS_ARG (*flag set) when --session/--model lacks its value,
 * else the index of the first argument that is not a terminal option.
 * *interactive is set for -i. */
static int parse_terminal(int n, char **args, st_terminal_opts *t, bool *interactive, const char **flag)
{
	for (int i = 0; i < n; i++) {
		const char *a = args[i];
		const char *only = terminal_only(a);
		if (only && (!strcmp(only, "--session") || !strcmp(only, "--model"))) {
			const char **dst = only[2] == 's' ? &t->session : &t->model;
			const char *eq = strchr(a, '=');
			if (eq) {
				*dst = eq + 1;
			} else if (i + 1 < n) {
				*dst = args[++i];
			} else {
				*flag = only;
				return TERM_NEEDS_ARG;
			}
		} else if (only) {
			if (only[5] == 's')
				t->no_sandbox = true;
			else
				t->no_net = true;
		} else if (!strcmp(a, "--login")) {
			t->login = true;
		} else if (!strcmp(a, "--noprofile")) {
			t->noprofile = true;
		} else if (!strcmp(a, "--norc")) {
			t->norc = true;
		} else if (!strcmp(a, "--rcfile") || !strcmp(a, "--init-file")) {
			if (i + 1 >= n)
				return i;
			t->rcfile = args[++i];
		} else if (a[0] == '-' && a[1] && strspn(a + 1, "li") == strlen(a + 1)) {
			if (strchr(a, 'l'))
				t->login = true;
			if (strchr(a, 'i'))
				*interactive = true;
		} else {
			return i;
		}
	}
	return TERM_ALL;
}

/* `sting shell`: always the terminal (no rule 4, no fallback). */
static int shell_cmd(const st_config_opts *g, bool login, int n, char **args)
{
	if (n == 1 && (!strcmp(args[0], "-h") || !strcmp(args[0], "--help"))) {
		fputs("usage: sting shell [--session NAME] [--model provider/id] [--no-sandbox] [--no-net]\n"
		      "                   [-l|--login] [-i] [--noprofile] [--norc] [--rcfile FILE|--init-file FILE]\n"
		      "Starts the inverted terminal and serves the session for `sting attach`.\n",
		      stdout);
		return 0;
	}
	st_terminal_opts t = {.globals = g, .login = login};
	bool interactive = false;
	const char *flag = NULL;
	int r = parse_terminal(n, args, &t, &interactive, &flag);
	if (r == TERM_NEEDS_ARG || (r >= 0 && (!strcmp(args[r], "--rcfile") || !strcmp(args[r], "--init-file")))) {
		fprintf(stderr, "sting: flag needs an argument: %s\n", r >= 0 ? args[r] : flag);
		return 2;
	}
	if (r >= 0) {
		fprintf(stderr, "sting: shell: not a terminal option: %s\n", args[r]);
		return 2;
	}
	if (!st_terminal_run) {
		fputs("sting: shell is not built into this binary\n", stderr);
		return 2;
	}
	int code = st_terminal_run(&t);
	if (code < 0) {
		fprintf(stderr, "sting: %s\n", st_errmsg());
		return 1;
	}
	return code;
}

/* No subcommand: the terminal when every argument is a terminal option
 * and this is an interactive terminal (rules 3, 5), else bash (rule 4);
 * bash too when the terminal cannot start (rule 6). */
static int default_cmd(const st_config_opts *g, bool login, int n, char **args)
{
	st_terminal_opts t = {.globals = g, .login = login};
	bool interactive = false;
	const char *flag = NULL;
	int r = parse_terminal(n, args, &t, &interactive, &flag);
	if (r == TERM_NEEDS_ARG) {
		fprintf(stderr, "sting: flag needs an argument: %s\n", flag);
		return 2;
	}
	if (r != TERM_ALL || !isatty(0) || !isatty(1) || !(isatty(2) || interactive) || !st_terminal_run) {
		int rc = check_bash_args(n, args);
		return rc ? rc : exec_bash(login, n, args);
	}
	int code = st_terminal_run(&t);
	if (code >= 0)
		return code;
	fprintf(stderr, "sting: cannot start the terminal: %s\n", st_errmsg());
	/* The same arguments minus the terminal-only options and their values,
	 * which bash would reject. */
	char **keep = st_xcalloc((size_t)n + 1, sizeof *keep);
	int k = 0;
	for (int i = 0; i < n; i++) {
		const char *a = args[i], *only = terminal_only(a);
		if (!only) {
			keep[k++] = args[i];
			if (!strcmp(a, "--rcfile") || !strcmp(a, "--init-file"))
				keep[k++] = args[++i];
		} else if ((only[2] == 's' || only[2] == 'm') && !strchr(a, '=')) {
			i++; /* --session NAME, --model M */
		}
	}
	code = exec_bash(login, k, keep);
	free(keep);
	return code;
}

int main(int argc, char **argv)
{
	if (argc > 1 && !strcmp(argv[1], "__decode")) {
		static const struct command decode = {"__decode", "", cmd_decode, false};
		return run(&decode, NULL, argc - 1, argv + 1);
	}
	if (argc > 1 && !strcmp(argv[1], "__apk-test")) {
		static const struct command apk_test = {"__apk-test", "", cmd_apk_test, false};
		return run(&apk_test, NULL, argc - 1, argv + 1);
	}
	if (argc > 1 && !strcmp(argv[1], "__apk-version")) {
		static const struct command apk_version = {"__apk-version", "", cmd_apk_version, false};
		return run(&apk_version, NULL, argc - 1, argv + 1);
	}
	/* A login shell is started with a leading '-' in argv[0] (login,
	 * sshd, tmux, exec -l). */
	bool login = argv[0] && argv[0][0] == '-';

	/* Rule 1: global options. */
	st_config_opts g;
	int i = 1;
	if (st_config_args(argc, argv, &i, &g) < 0) {
		fprintf(stderr, "sting: %s\n", st_errmsg());
		return 2;
	}
	int n = argc - i;
	char **rest = argv + i;
	int code;

	/* Rule 2: subcommands; -h/--help and -V/--version only alone. */
	const char *c = n ? rest[0] : "";
	if (!strcmp(c, "help") || (n == 1 && (!strcmp(c, "-h") || !strcmp(c, "--help")))) {
		usage();
		code = 0;
	} else if (!strcmp(c, "version") || (n == 1 && (!strcmp(c, "-V") || !strcmp(c, "--version")))) {
		puts("sting " STING_VERSION);
		code = 0;
	} else if (!strcmp(c, "shell")) {
		code = shell_cmd(&g, login, n - 1, rest + 1);
	} else {
		const struct command *cmd = NULL;
		for (size_t k = 0; k < sizeof commands / sizeof commands[0] && n; k++)
			if (!strcmp(c, commands[k].name))
				cmd = &commands[k];
		code = cmd ? run(cmd, &g, n, rest) : default_cmd(&g, login, n, rest);
	}
	st_config_opts_free(&g);
	return code;
}
