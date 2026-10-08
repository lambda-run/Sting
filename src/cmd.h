/* cmd.h - subcommand entry points. Each is defined in the file that owns
 * the feature; main.c dispatches by name. Declared weak so the binary links
 * while a subsystem is being built; main.c reports a missing one at run time.
 */
#ifndef STING_CMD_H
#define STING_CMD_H

#define ST_WEAK __attribute__((weak))

ST_WEAK int cmd_shell(int argc, char **argv);    /* src/ui.c: interactive inverted terminal */
ST_WEAK int cmd_classify(int argc, char **argv); /* src/classify.c */
ST_WEAK int cmd_ast(int argc, char **argv);      /* src/bash/json.c */
ST_WEAK int cmd_proxy(int argc, char **argv);    /* src/proxy.c */
ST_WEAK int cmd_login(int argc, char **argv);    /* src/auth.c */
ST_WEAK int cmd_serve(int argc, char **argv);    /* src/ui.c (transport in src/session.c) */
ST_WEAK int cmd_attach(int argc, char **argv);   /* src/ui.c (transport in src/session.c) */
ST_WEAK int cmd_sandbox(int argc, char **argv);  /* src/sandbox.c */
ST_WEAK int cmd_ask(int argc, char **argv);      /* src/agent.c: one-shot agent run */
ST_WEAK int cmd_bench(int argc, char **argv);    /* src/bench.c */
ST_WEAK int cmd_llm(int argc, char **argv);      /* src/llm.c: stream one model turn to stdout */
ST_WEAK int cmd_toml(int argc, char **argv);     /* src/toml.c: TOML on stdin as tagged JSON */
/* Hidden: the sandbox's init process re-executes the binary as
 * `sting __sandbox-init ...` (src/sandbox.c). */
ST_WEAK int st_sandbox_init_main(int argc, char **argv);

#endif
