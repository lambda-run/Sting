/* build.h - the build sandbox for Alpine package scripts (spec/env.md
 * section 3.6, "Build sandbox"; Go sandbox/build.go). Implemented in
 * src/sandbox_build.c.
 *
 * A helper process, pid 1 of new user (caller mapped to uid 0 and gid 0),
 * mount, PID and network namespaces, keeps an overlay root mounted on
 * <upper>-root (lower layers: hardlink farms; upper: a directory the
 * caller edits only while unmounted). Each script runs in a child with its
 * own mount namespace that enters the root as an agent sandbox's init
 * does (spec/env.md 8.2): a fresh /proc, /dev with the six nodes bound
 * from the host, devpts and the /dev symlinks, tmp, var/tmp and dev/shm at
 * 1777, pivot_root with the old root detached, every capability dropped
 * and no_new_privs set. The helper dies with the thread that called
 * st_build_new (PR_SET_PDEATHSIG) and when the build is closed. Every
 * function runs one request at a time (internally serialized).
 *
 * Errors (st_err) are Go's texts, prefixed "sandbox: ".
 */
#ifndef STING_BUILD_H
#define STING_BUILD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct st_build st_build;

/* How a script ended: exit is valid when signal == 0 and !timed_out; a
 * script killed at its timeout has timed_out set (and signal 9). */
typedef struct {
	int exit, signal;
	bool timed_out;
} st_build_result;

/* upper and work: existing directories on one filesystem. The root mount
 * point upper"-root" is created here and removed by st_build_close. The
 * overlay is mounted by st_build_set_lowers. NULL with st_err. */
st_build *st_build_new(const char *upper, const char *work);
/* (Re)mounts the root overlay with farms[0..n) as lower layers, topmost
 * first, then its /proc and /dev binds; a mounted overlay is unmounted
 * first (as by st_build_unmount). 0, or -1 with st_err. */
int st_build_set_lowers(st_build *b, const char *const *farms, size_t n);
/* Kills every process left in the sandbox and unmounts the root overlay
 * and its /proc and /dev mounts, so the caller may edit the upper. Does
 * nothing when nothing is mounted. 0, or -1 with st_err. */
int st_build_unmount(st_build *b);
/* Executes script[0..n) from a sealed memfd as /proc/self/fd/3 (so it
 * needs a #! line naming an interpreter of the root), chrooted into the
 * mounted root: argv[0..argc) as given, environment exactly env[0..envc),
 * cwd /, umask 022, stdin /dev/null, stdout and stderr on log_fd (-1 =
 * discarded). After timeout_ns (none when <= 0) the script's process
 * group is killed with SIGKILL. Every process the script left behind is
 * killed before this returns. A script that cannot be executed is
 * reported as exit status 127 with an "execve: <error>" line on log_fd,
 * as apk does. 0 with *res, or -1 with st_err. */
int st_build_run(st_build *b, const void *script, size_t n, const char *const *argv, size_t argc,
		 const char *const *env, size_t envc, int log_fd, int64_t timeout_ns,
		 st_build_result *res);
/* Stops the helper (which kills every process in the sandbox; its mounts
 * end with its mount namespace), removes the root mount point and frees
 * b (NULL is a no-op). 0, or -1 with st_err (b is freed either way). */
int st_build_close(st_build *b);

#endif
