/* cmd.h - subcommand entry points. Each is defined in the file that owns
 * the feature; main.c dispatches by name. Declared weak so the binary links
 * while a subsystem is being built; main.c reports a missing one at run time.
 */
#ifndef STING_CMD_H
#define STING_CMD_H

#include <stdbool.h>

#include "sting/config.h"

#define ST_WEAK __attribute__((weak))

/* Terminal options (spec/shell.md "Running as the user's shell"), parsed
 * by main.c for `sting [options]` and `sting shell [options]`. */
typedef struct {
	const st_config_opts *globals; /* --config/--set, for the loader */
	const char *session, *model;
	bool no_sandbox, no_net;
	bool login;             /* argv[0] starts with '-', or -l/--login */
	bool norc, noprofile;
	const char *rcfile;     /* --rcfile/--init-file FILE (the last one) */
} st_terminal_opts;

/* src/ui.c: runs the interactive inverted terminal; its exit status (2
 * after printing a usage error such as --no-net with --no-sandbox), or -1
 * with st_err when it could not start (terminal and signal mask restored,
 * so main.c may exec bash instead: spec/shell.md rule 6). */
ST_WEAK int st_terminal_run(const st_terminal_opts *o);
ST_WEAK int cmd_config(int argc, char **argv);   /* src/config.c: sting config path|show|check|init */
ST_WEAK int cmd_classify(int argc, char **argv); /* src/classify.c */
ST_WEAK int cmd_ast(int argc, char **argv);      /* src/bash/json.c */
ST_WEAK int cmd_proxy(int argc, char **argv);    /* src/proxy.c */
ST_WEAK int cmd_login(int argc, char **argv);    /* src/auth.c */
ST_WEAK int cmd_providers(int argc, char **argv); /* src/auth.c: bundled sting-auth */
ST_WEAK int cmd_accounts(int argc, char **argv);  /* src/auth.c */
ST_WEAK int cmd_logout(int argc, char **argv);    /* src/auth.c */
ST_WEAK int cmd_usage(int argc, char **argv);     /* src/auth.c */
ST_WEAK int cmd_check(int argc, char **argv);     /* src/auth.c */
ST_WEAK int cmd_serve(int argc, char **argv);    /* src/host.c (transport in src/session.c) */
ST_WEAK int cmd_attach(int argc, char **argv);   /* src/ui.c (transport in src/session.c) */
ST_WEAK int cmd_sandbox(int argc, char **argv);  /* src/rt.c */
ST_WEAK int cmd_ask(int argc, char **argv);      /* src/agent.c: one-shot agent run */
ST_WEAK int cmd_bench(int argc, char **argv);    /* src/bench.c */
ST_WEAK int cmd_llm(int argc, char **argv);      /* src/llm.c: stream one model turn to stdout */
ST_WEAK int cmd_toml(int argc, char **argv);     /* src/toml.c: TOML on stdin as tagged JSON */
ST_WEAK int cmd_env(int argc, char **argv);      /* src/cmd_env.c: sting env build|ls|show|diff|run|shell|... */
/* `sting env run|shell|commit` (the sandbox runtime; spec/env.md 9): exit
 * statuses, errors printed. env NULL = default; argv = CMD [ARG...]. */
ST_WEAK int st_env_run(const st_config *conf, const char *env, int argc, char **argv);
ST_WEAK int st_env_shell(const st_config *conf, const char *env);
ST_WEAK int st_env_commit(const st_config *conf, const char *agent, const char *name);
/* Hidden: `sting __decode gzip|zstd|xz|bzip2`, stdin -> stdout
 * (src/codec_common.c; env design "Decoder contract"). */
ST_WEAK int cmd_decode(int argc, char **argv);
/* Hidden: `sting __apk-test FILE`, `sting __apk-version` (src/apk_test.c;
 * spec/env.md 3.5). */
ST_WEAK int cmd_apk_test(int argc, char **argv);
ST_WEAK int cmd_apk_version(int argc, char **argv);

#endif
