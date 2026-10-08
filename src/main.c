/* sting - inverted terminal agent harness (C implementation). */
#include <stdio.h>
#include <string.h>

#include "cmd.h"

#ifndef STING_VERSION
#define STING_VERSION "dev"
#endif

struct command {
	const char *name;
	const char *summary;
	int (*run)(int argc, char **argv);
};

static const struct command commands[] = {
	{"shell", "interactive inverted terminal (default)", cmd_shell},
	{"classify", "route a line: shell, llm or more", cmd_classify},
	{"ast", "print the bash AST of a file as JSON", cmd_ast},
	{"ask", "run one agent task and print the transcript", cmd_ask},
	{"proxy", "serve Claude/Codex token routing locally", cmd_proxy},
	{"login", "log in to claude or codex", cmd_login},
	{"serve", "host a multiplayer session", cmd_serve},
	{"attach", "join a session", cmd_attach},
	{"sandbox", "run a command in a RAM overlay sandbox", cmd_sandbox},
	{"bench", "measure footprint and throughput", cmd_bench},
	{"llm", "stream one model turn to stdout", cmd_llm},
	{"toml", "decode TOML on stdin to tagged JSON", cmd_toml},
};

static void usage(void)
{
	puts("usage: sting [command] [args]\n\nWith no command, sting starts the inverted terminal.\n");
	for (size_t i = 0; i < sizeof commands / sizeof commands[0]; i++)
		printf("  %-10s %s%s\n", commands[i].name, commands[i].summary,
		       commands[i].run ? "" : " (not built)");
}

static int run(const struct command *c, int argc, char **argv)
{
	if (!c->run) {
		fprintf(stderr, "sting: %s is not built into this binary\n", c->name);
		return 2;
	}
	return c->run(argc, argv);
}

int main(int argc, char **argv)
{
	if (argc > 1) {
		const char *a = argv[1];
		if (!strcmp(a, "-h") || !strcmp(a, "--help") || !strcmp(a, "help")) {
			usage();
			return 0;
		}
		if (!strcmp(a, "-V") || !strcmp(a, "--version") || !strcmp(a, "version")) {
			puts("sting " STING_VERSION);
			return 0;
		}
		if (!strcmp(a, "__sandbox-init")) {
			static const struct command init = {"__sandbox-init", "", st_sandbox_init_main};
			return run(&init, argc - 1, argv + 1);
		}
		for (size_t i = 0; i < sizeof commands / sizeof commands[0]; i++)
			if (!strcmp(a, commands[i].name))
				return run(&commands[i], argc - 1, argv + 1);
	}
	/* No subcommand (or flags only): the interactive terminal gets everything. */
	return run(&commands[0], argc, argv);
}
