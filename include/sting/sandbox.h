/* sandbox.h - rootless RAM overlay sandboxes (spec/protocol.md section 9).
 * Implemented in src/sandbox.c. The sandbox init process is this binary
 * re-executed as `sting __sandbox-init`.
 */
#ifndef STING_SANDBOX_H
#define STING_SANDBOX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "sting/types.h"

typedef struct st_sandbox st_sandbox;

typedef struct {
	int64_t size_bytes; /* tmpfs cap; 0 = size_percent of MemAvailable */
	int size_percent;   /* 1..100; 0 = 50 (spec/config.md sandbox.size) */
	bool no_net;        /* own network namespace: no network, no abstract sockets */
} st_sandbox_opts;

/* NULL with st_err when the host cannot create sandboxes (exact reason).
 * opts NULL = defaults. */
st_sandbox *st_sandbox_new(const char *lower, const st_sandbox_opts *opts);
const char *st_sandbox_lower(const st_sandbox *sb);
pid_t st_sandbox_init_pid(const st_sandbox *sb);
/* Whether this host can create sandboxes, by building (and destroying) one
 * over an empty temporary directory once per process: 0, or -1 with the
 * (cached) reason in st_err. */
int st_sandbox_supported(void);

/* Same signature as st_spawn_fn (shell.h): starts a process inside the
 * sandbox's namespaces. ud is the st_sandbox. */
pid_t st_sandbox_spawn(void *ud, char *const argv[], char *const envp[], const char *dir,
		       const int *fds, int n_fds, bool setsid, bool setctty);

/* Changes in the upper layer, sorted by path, with ignored set on the ones
 * the project ignores (st_mark_ignored). Free with st_changes_free. */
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
void st_sandbox_free(st_sandbox *sb);

/* Entry point for `sting __sandbox-init` (called from main.c). */
int st_sandbox_init_main(int argc, char **argv);

#endif
