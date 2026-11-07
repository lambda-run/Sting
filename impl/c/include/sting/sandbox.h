/* sandbox.h - rootless RAM overlay sandboxes (spec/protocol.md section 9,
 * spec/env.md section 8). Implemented in src/sandbox.c (the side in
 * Sting's process) and src/sandbox_tmpl.c (the template process, the
 * sandbox inits and the processes started in sandboxes).
 *
 * A template (st_template_start) is a forked helper of Sting with its own
 * user and mount namespaces: in env mode (sandbox.root = "env") its root
 * is a small tmpfs holding the store tiers, the identity layers, device
 * nodes, a full /proc, the projects and env.host_paths; in host mode it
 * keeps the host root with every mount read-only and the user's runtime
 * directory covered. st_template_new clones a sandbox from it: the
 * template forks the sandbox init with clone3 (new mount and PID
 * namespaces, a network namespace with no_net, the sandbox's cgroup
 * leaf), and the init mounts one size-capped tmpfs holding every upper
 * layer (env mode: the env tree as the root overlay and the project at its
 * real path, then pivot_root; host mode: $HOME overlays discarded at free
 * and the project), drops every capability and stays PID 1 of the
 * sandbox until it is freed. Processes are started by the template too
 * (clone3 with CLONE_PARENT into the init's PID namespace and cgroup leaf,
 * then into its mount and network namespaces), so they are Sting's
 * children: waitpid and pidfds work on them as on any child.
 *
 * Errors (st_err) are the Go build's texts, prefixed "sandbox: ".
 * Template and sandbox functions may be called from any thread.
 */
#ifndef STING_SANDBOX_H
#define STING_SANDBOX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "sting/cgroup.h"
#include "sting/loop.h"
#include "sting/types.h"

typedef struct st_sandbox st_sandbox;
typedef struct st_template st_template;

typedef struct {
	int64_t size_bytes; /* tmpfs cap; 0 = size_percent of MemAvailable */
	int size_percent;   /* 1..100; 0 = 50 (spec/config.md sandbox.size) */
	bool no_net;        /* own network namespace: no network, no abstract sockets */
	/* Env mode: the materialized tree (a directory of a store tier) and
	 * the id of its env (which names its identity layer). */
	const char *tree;
	const char *env_id;
} st_sandbox_opts;

/* ---- the template (spec/env.md 8.1, 8.6) ---- */

/* Go's TemplateConfig. Strings are copied. */
typedef struct {
	bool env;  /* sandbox.root = "env"; false = "host" (spec/env.md 8.6) */
	bool self; /* env.user = "self" (the caller mapped to itself); false = "root" */
	const char *const *host_paths; /* env.host_paths */
	size_t n_host_paths;
	const char *const *home_files; /* env.home_files */
	size_t n_home_files;
	const char *ram_tier;  /* root of the RAM tier (NULL or "" = none) */
	const char *disk_tier; /* root of the disk tier */
	const char *root_dir;  /* env mode: where the template root R is mounted (created here, removed by close) */
	int64_t budget;        /* sandbox.ram_budget in bytes; 0 = no cgroup scope; sizes are capped at it */
} st_template_conf;

/* Starts the template and, with a budget, asks the systemd user manager
 * for the session's scope (spec/env.md 8.5); st_template_cgroup_reason
 * tells why limits are unavailable. NULL with st_err. */
st_template *st_template_start(const st_template_conf *c);
/* Ends the template: every sandbox still cloned from it is killed, the
 * template root disappears with its mount namespace and root_dir is
 * removed. Sandboxes made from it stay valid objects (diff, apply, free)
 * until freed. NULL is a no-op. */
void st_template_close(st_template *t);
/* Why per-sandbox memory limits are unavailable ("" when they are in place
 * or were not asked for). */
const char *st_template_cgroup_reason(const st_template *t);
/* The session scope's cgroup (NULL without limits); owned by t. */
st_cgroup_tree *st_template_cgroup(const st_template *t);
bool st_template_env(const st_template *t);
/* $HOME and $USER inside sandboxes (spec/env.md 8.2). */
const char *st_template_home(const st_template *t);
const char *st_template_user(const st_template *t);
pid_t st_template_pid(const st_template *t);
/* The sandboxes cloned from t whose init still runs. */
int st_template_live(st_template *t);
/* env.host_paths as given. */
const char *const *st_template_host_paths(const st_template *t, size_t *n);
/* The files the identity layer provides (spec/env.md 8.3), relative to
 * the root: malloc'd array of malloc'd strings (*n set). */
char **st_template_identity_paths(const st_template *t, size_t *n);
/* The sandbox size S: o->size_bytes, or o->size_percent (0 = 50) percent
 * of MemAvailable now, capped at the budget. -1 with st_err. */
int64_t st_template_size(const st_template *t, const st_sandbox_opts *o);
/* Clones a sandbox over the directory lower (made absolute, symlinks
 * resolved: st_sandbox_lower) from t. NULL with st_err. */
st_sandbox *st_template_new(st_template *t, const char *lower, const st_sandbox_opts *o);

/* ---- sandboxes ---- */

/* A host-mode sandbox over lower from a template of its own, which
 * st_sandbox_free ends too (Go sandbox.New). NULL with st_err when the
 * host cannot create sandboxes (exact reason). opts NULL = defaults. */
st_sandbox *st_sandbox_new(const char *lower, const st_sandbox_opts *opts);
const char *st_sandbox_lower(const st_sandbox *sb);
/* The init's pid in Sting's PID namespace; /proc/<pid>/root<lower> is the
 * sandbox's view of the project. */
pid_t st_sandbox_init_pid(const st_sandbox *sb);
int64_t st_sandbox_size(const st_sandbox *sb);
bool st_sandbox_is_env(const st_sandbox *sb);
/* The env and the materialized tree an env-mode sandbox runs on ("" in
 * host mode). */
const char *st_sandbox_env_id(const st_sandbox *sb);
const char *st_sandbox_tree(const st_sandbox *sb);
st_template *st_sandbox_template(const st_sandbox *sb);
/* The environment of processes started in an env sandbox (spec/env.md
 * 8.2), with TERM when term is neither NULL nor ""; NULL in host mode,
 * where callers pass their own. NULL-terminated; free each string and the
 * array. */
char **st_sandbox_environ(const st_sandbox *sb, const char *term);
/* Env mode: an O_PATH descriptor of the root overlay's upper layer, owned
 * by sb (a dup stays usable after st_sandbox_free); -1 in host mode. */
int st_sandbox_root_upper(const st_sandbox *sb);
/* Whether the kernel killed the sandbox for exceeding its memory limit
 * (spec/env.md 8.5); false without cgroups. 0 or -1 with st_err. */
int st_sandbox_oom_killed(st_sandbox *sb, bool *killed);
/* Calls fn(ud) once, on loop's thread, when the sandbox is OOM-killed;
 * never without cgroups. Ends with st_sandbox_free. */
int st_sandbox_watch_oom(st_sandbox *sb, st_loop *loop, void (*fn)(void *ud), void *ud);
/* Runs fn(ud) at the end of st_sandbox_free, in registration order: for
 * what must outlive the sandbox's processes. */
void st_sandbox_at_close(st_sandbox *sb, void (*fn)(void *ud), void *ud);
/* Whether this host can create sandboxes, by building (and destroying) one
 * over an empty temporary directory once per process: 0, or -1 with the
 * (cached) reason in st_err. */
int st_sandbox_supported(void);

/* Same signature as st_spawn_fn (shell.h): starts a process inside the
 * sandbox; ud is the st_sandbox. fds[i] becomes fd i (-1 = closed);
 * argv[0] without a slash is looked up in envp's PATH inside the sandbox;
 * dir NULL or "" = the project; envp NULL = Sting's environment. The init
 * owns the process; obtain its status with st_wait_child or
 * st_loop_watch_child, not waitpid. -1 with st_err. */
pid_t st_sandbox_spawn(void *ud, char *const argv[], char *const envp[], const char *dir,
		       const int *fds, int n_fds, bool setsid, bool setctty);

/* Changes in the project's upper layer, sorted by path, with ignored set
 * on the ones the project ignores (st_mark_ignored). Free with
 * st_changes_free. */
int st_sandbox_diff(st_sandbox *sb, st_change **out, size_t *n_out);
void st_changes_free(st_change *c, size_t n);
/* Sets ignored on the changes st_sandbox_apply skips by default
 * (spec/protocol.md section 9): paths git does not track that the
 * project's ignore rules match (`git check-ignore` run in dir), tool
 * caches, and everything under an ignored directory. dirs (NULL = none)
 * is parallel to c and tells which changes are directories (git matches
 * "name/" patterns only against those). Every directory change must come
 * before the changes below it (path order does that). Without git,
 * outside a work tree or when git fails, only the built-in cache list
 * applies. */
void st_mark_ignored(const char *dir, st_change *c, size_t n, const bool *dirs);
/* Apply (dump to disk). paths selects changes at or below the given
 * paths, ignored ones included; paths NULL selects every change that is
 * not ignored. dest NULL = lower. Returns count applied or -1 with
 * st_err. */
long st_sandbox_apply(st_sandbox *sb, const char *const *paths, size_t n_paths, const char *dest);
/* Guest→guest variant: publish this sandbox's changes into another guest
 * sandbox (the throwaway check tree). Returns count applied or -1. */
long st_sandbox_apply_to(st_sandbox *sb, st_sandbox *dest_sb);
/* Kills every process in the sandbox (the init's PID namespace ends; its
 * cgroup leaf is killed and removed), releases its layers and, for
 * st_sandbox_new, its template. Does not wait for the init or consume the
 * registered command statuses; callers obtain them with st_wait_child.
 * NULL is a no-op. */
void st_sandbox_free(st_sandbox *sb);

/* The Darwin guest backend: st_sandbox_is_guest reports whether file tools
 * must reach the workspace through execs rather than host fd ops (the ws
 * lives in the guest VM, not on the host filesystem). */
bool st_sandbox_is_guest(const st_sandbox *sb);
/* The workspace path the guest file tools see (view); host lower for host. */
const char *st_sandbox_view(const st_sandbox *sb);
/* guest_exec runs argv in the workspace with the guest's PATH, capturing
 * stdout into out; returns the exit status, or -1 on transport failure.
 * guest_read writes up to cap bytes of the file's content into out
 * (cat/head); guest_write writes n bytes to rel (cat > rel via stdin) and
 * applies mode; guest_stat fills st_buf with `stat -c %F|%s|%a` output;
 * the rest map to mkdir -p, rm -rf, ln -s, mv, chmod, readlink. */
int st_sandbox_guest_exec(st_sandbox *sb, char *const argv[], const uint8_t *stdin_data,
			  size_t stdin_n, st_buf *out);
int st_sandbox_guest_read(st_sandbox *sb, const char *rel, st_buf *out, size_t cap);
int st_sandbox_guest_write(st_sandbox *sb, const char *rel, const uint8_t *data, size_t n, unsigned mode);
int st_sandbox_guest_stat(st_sandbox *sb, const char *rel, st_buf *out);
int st_sandbox_guest_mkdir(st_sandbox *sb, const char *rel, unsigned mode);
int st_sandbox_guest_rm(st_sandbox *sb, const char *rel);
int st_sandbox_guest_mv(st_sandbox *sb, const char *from, const char *to);
int st_sandbox_guest_chmod(st_sandbox *sb, const char *rel, unsigned mode);
int st_sandbox_guest_readlink(st_sandbox *sb, const char *rel, st_buf *out);
int st_sandbox_guest_ln(st_sandbox *sb, const char *target, const char *rel);

#endif
