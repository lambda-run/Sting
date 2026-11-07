/* host.h - the session host (src/host.c) and what the owner's terminal
 * (src/ui.c) provides to it. */
#ifndef STING_HOST_H
#define STING_HOST_H

#include "sting/base.h"
#include "sting/classify.h"
#include "sting/config.h"
#include "sting/loop.h"
#include "sting/shell.h"
#include "sting/types.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define DEFAULT_AGENT "main"
#define MAX_SPAWN 16

static inline st_str S(const char *s)
{
	return (st_str){(char *)s, s ? strlen(s) : 0};
}

static inline st_address A(const char *s)
{
	return (st_address){S(s), 0};
}

static inline bool str_is(st_str s, const char *c)
{
	size_t n = strlen(c);
	return s.n == n && (n == 0 || !memcmp(s.p, c, n));
}

static inline char *dupstr(st_str s)
{
	return st_xstrndup(s.p ? s.p : "", s.n);
}

const char *host_user_name(char *buf, size_t n); /* $USER, else "uid<N>" */
bool host_live(const char *path);                /* a session socket answers */
/* src/ui.c: the socket of session name, else "default" when it is live,
 * else the only live session (malloc'd); NULL with st_err "attach: ...". */
char *ui_find_session(const char *name);
int64_t host_applicable(const st_changes *c);    /* changes /apply writes: the ones not ignored */
void host_trim_start(st_loop *l);
void host_trim_kick(void);
void host_trim_stop(void);

typedef struct {
	char *name;
	char **args;
	size_t n;
	char *store;
} meta_cmd;

bool parse_meta(const char *text, size_t n, meta_cmd *out);
void meta_free(meta_cmd *m);

/* The session owner's terminal. The host calls it from the loop, only
 * after host_ready (resize may come earlier). */
typedef struct {
	void *ud;
	void (*passthrough)(void *ud, bool on);           /* a command takes (on) or gives back the screen and keyboard */
	void (*pty)(void *ud, const char *p, size_t n);   /* shell output */
	void (*render)(void *ud, const st_envelope *env); /* a bus event to show */
	void (*after_event)(void *ud);                    /* a bus event was handled */
	void (*overflow)(void *ud);                       /* the bus subscription overflowed */
	void (*shell_done)(void *ud, bool idle);          /* shell.done handled; idle: nothing runs or is queued */
	void (*stream_ended)(void *ud);                   /* the last default-agent operation ended */
	void (*redraw)(void *ud);                         /* an input or hook was handled: fresh prompt */
	void (*help)(void *ud);                           /* /help */
	char *(*take_editor_text)(void *ud);              /* builtin:spawn: the editor's text, accepted; NULL = empty */
	void (*diff_requested)(void *ud, const char *op); /* /diff was sent as op */
	void (*resize)(void *ud);                         /* SIGWINCH */
} host_terminal;

typedef struct {
	const char *session, *model;
	bool no_sandbox, no_net;
	st_shell_startup startup; /* the user's startup files (spec/shell.md) */
	const char *rcfile;
	uint16_t rows, cols;       /* initial PTY size; 0 = 24x80 */
	const host_terminal *term; /* NULL: headless */
} host_opts;

typedef struct host host;

host *host_new(st_loop *loop);
/* 0: shell started, or deliberate headless signal shutdown (host_done true).
 * -1: genuine startup failure with st_err, including an early shell exit 0.
 * host_ready is a no-op after shutdown; it must not dispatch queued input. */
int host_start(host *h, const st_config *loaded, const host_opts *o);
void host_ready(host *h);
void host_free(host *h, bool unmask);
int host_run(const host_opts *o, st_config *loaded); /* headless (`sting serve`) */
st_config *host_load_config(const st_config_opts *g, bool print_diags);

st_shell *host_shell(host *h);
const st_classify_env *host_classify_env(host *h);
const char *host_principal(const host *h);
const char *host_session(const host *h);
const char *host_model(const host *h);
const char *host_dir(const host *h);
const st_config *host_config(const host *h);
const char *host_startup(const host *h, size_t *n);
bool host_running(const host *h);
bool host_streaming(const host *h);
bool host_done(const host *h);
int host_exit(const host *h);

void host_quit(host *h, int code);
void host_error(host *h, const char *code, const char *msg);
void host_cancel_agent(host *h, const char *name);
void host_fire_slot(host *h, int slot, const char *trigger);
void host_meta_line(host *h, const char *text, const meta_cmd *m, const char *principal, const char *op);
void host_pub_routed(host *h, const char *principal, const char *op, const char *text, const st_route *r);
void host_dispatch(host *h, const st_route *r, const char *text, const char *principal, bool hook);
void host_submit_text(host *h, const char *text, const char *principal);

#endif
