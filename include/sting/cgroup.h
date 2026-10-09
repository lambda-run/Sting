/* cgroup.h - per-sandbox memory limits (spec/env.md section 8.5).
 *
 * The session asks the systemd user manager for the delegated transient
 * scope "sting-<template pid>.scope" (Delegate=yes, MemoryMax = budget,
 * MemorySwapMax = 0) with a small D-Bus client: SASL EXTERNAL and
 * StartTransientUnit over $XDG_RUNTIME_DIR/systemd/private, falling back
 * to the user bus. In that scope D the template lives in D/template and
 * each sandbox N in the leaf D/a<N> (memory.max = its size,
 * memory.swap.max = 0, memory.oom.group = 1, pids.max = 4096), entered
 * with clone3(CLONE_INTO_CGROUP) through the leaf's directory fd.
 *
 * Errors: -1 / NULL with st_errmsg() set. The functions marked
 * "unavailable" fail with one of the reasons of section 8.5 (the session
 * then prints st_cgroup_warning once and runs without cgroup limits);
 * leaf errors read "cgroup <path>: <error>". Error texts are those of the
 * Go build, errno texts lowercased.
 */
#ifndef STING_CGROUP_H
#define STING_CGROUP_H

#include <stdbool.h>
#include <stdint.h>

#include "sting/base.h"
#include "sting/loop.h"

#define ST_CGROUP_ROOT "/sys/fs/cgroup"
#define ST_CGROUP_PIDS_MAX 4096

/* Unavailable. Asks the user manager for the scope holding pid and waits
 * until its job is done (25 s timeout per socket). */
int st_cgroup_start_scope(int pid, uint64_t budget);

/* Appends the once-per-session warning for reason (no newline). */
void st_cgroup_warning(st_buf *out, const char *reason);

/* Appends "sandbox out of memory (limit <fmtsize size>): every process
 * was killed and its changes are lost". */
void st_cgroup_oom_message(st_buf *out, uint64_t size);

/* ---- the scope's cgroup directory D, held open (the template has no
 * /sys after pivot_root) ---- */
typedef struct st_cgroup_tree st_cgroup_tree;

/* Unavailable. D = /sys/fs/cgroup + the 0:: line of /proc/<pid>/cgroup;
 * fails with "the memory controller is not delegated" when memory is
 * missing from D/cgroup.controllers. */
st_cgroup_tree *st_cgroup_open(int pid);
/* Unavailable. Opens the cgroup directory path. */
st_cgroup_tree *st_cgroup_open_dir(const char *path);
const char *st_cgroup_tree_path(const st_cgroup_tree *t);
int st_cgroup_tree_fd(const st_cgroup_tree *t);
void st_cgroup_close(st_cgroup_tree *t);

/* Unavailable ("<path>: <error>"). Run by the template process: mkdir
 * D/template, move the caller there, "+memory +pids" to
 * D/cgroup.subtree_control. */
int st_cgroup_enter_template(st_cgroup_tree *t);

/* D/memory.current. */
int st_cgroup_memory_current(st_cgroup_tree *t, uint64_t *out);

/* ---- one leaf D/a<N> per sandbox; the tree must outlive its leaves ---- */
typedef struct st_cgroup_leaf st_cgroup_leaf;

/* mkdir D/a<n> and set its limits; a half-made leaf is removed. */
st_cgroup_leaf *st_cgroup_leaf_new(st_cgroup_tree *t, int n, uint64_t size);
/* The leaf directory (O_RDONLY|O_DIRECTORY|O_CLOEXEC), for clone3's
 * cgroup field with CLONE_INTO_CGROUP or to pass to the template. */
int st_cgroup_leaf_fd(const st_cgroup_leaf *l);
int st_cgroup_leaf_n(const st_cgroup_leaf *l);
uint64_t st_cgroup_leaf_size(const st_cgroup_leaf *l);
const char *st_cgroup_leaf_path(const st_cgroup_leaf *l); /* D/a<N> */
/* D/a<N>/memory.events, open for pread; the kernel signals changes with
 * EPOLLPRI. */
int st_cgroup_leaf_events_fd(const st_cgroup_leaf *l);

/* Whether oom_group_kill in memory.events has grown since the leaf was
 * made (the sandbox was then killed whole). */
int st_cgroup_leaf_oom_killed(st_cgroup_leaf *l, bool *killed);

/* Calls fn(ud) once, on loop's thread, when the leaf is OOM-killed;
 * before returning when that already happened. Destroy ends the watch. */
int st_cgroup_leaf_watch_oom(st_cgroup_leaf *l, st_loop *loop, void (*fn)(void *ud), void *ud);

/* 1 to cgroup.kill, wait for "populated 0" in cgroup.events, rmdir; ends
 * the OOM watch and frees l whether or not it fails. */
int st_cgroup_leaf_destroy(st_cgroup_leaf *l);

/* ---- wire level and seams, for tests ---- */

/* Every input of the scope request. runtime_dir NULL or "" is unset;
 * private_path NULL is <runtime_dir>/systemd/private; bus_address is
 * $DBUS_SESSION_BUS_ADDRESS (NULL = unset). */
struct st_cgroup_scope_req {
	const char *cgroup_root;
	const char *runtime_dir;
	const char *bus_address;
	const char *private_path;
	int euid;
	int pid;
	uint64_t budget;
};
int st_cgroup_scope_start(const struct st_cgroup_scope_req *q);

/* The first unix:path= of bus_address (%XX decoded), else
 * <runtime_dir>/bus. */
void st_cgroup_bus_path(const struct st_cgroup_scope_req *q, st_buf *out);

/* Everything written on the private socket; what follows the
 * authentication on the user bus; the authentication alone. */
void st_cgroup_private_stream(st_buf *out, int euid, int pid, uint64_t budget);
void st_cgroup_bus_calls(st_buf *out, int pid, uint64_t budget);
void st_cgroup_auth_bytes(st_buf *out, int euid);

/* Runs the exchange on a connected stream: 0 done, -1 unavailable (reason
 * in st_errmsg), ST_CGROUP_NO_PEER when authentication failed. */
#define ST_CGROUP_NO_PEER 1
int st_cgroup_converse(int fd, bool bus, int euid, int pid, uint64_t budget);

/* st_cgroup_open with another cgroup2 mount point. */
st_cgroup_tree *st_cgroup_open_at(const char *root, int pid);

/* Where /proc is; called after each cgroup mkdir (the kernel's files);
 * rmdir of a cgroup below dirfd. */
extern const char *st_cgroup_proc_root;
extern void (*st_cgroup_after_mkdir)(const char *path);
extern int (*st_cgroup_remove_dir)(int dirfd, const char *name);

#endif
