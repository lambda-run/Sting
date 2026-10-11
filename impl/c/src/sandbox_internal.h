/* sandbox_internal.h - helpers shared by src/sandbox.c (template, sandbox
 * init, spawn), src/sandbox_build.c (build sandbox) and src/rt.c: Go's
 * error texts for failed namespace and mount calls, the control-socket
 * framing (SOCK_SEQPACKET messages: one opcode byte, then fields; numbers
 * are u64 little-endian, strings u32 length + bytes + NUL, string lists a
 * u64 count then strings; descriptors ride along as SCM_RIGHTS) and small
 * process utilities. Not a public interface.
 */
#ifndef STING_SANDBOX_INTERNAL_H
#define STING_SANDBOX_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "sting/base.h"

#define SB_MAX_FDS 72 /* descriptors per control message */

/* Go's syscall.Errno text (strerror lowercased); returns out. */
const char *sb_errtext(int e, char out[128]);
/* /proc/sys/<name> trimmed, into out ("" when unreadable). */
const char *sb_sysctl(const char *name, char out[128]);
/* kernel.osrelease, or "unknown". */
const char *sb_kernel_release(char out[128]);
/* Go mountErr: "<what>: <errno text>" plus the usual reason. */
void sb_mount_err(st_buf *out, const char *what, int e);
/* Go cloneErr: why a user namespace could not be created. */
void sb_clone_err(st_buf *out, int e);

/* ---- framing ---- */
void sb_put_u64(st_buf *b, uint64_t v);
void sb_put_str(st_buf *b, const char *s);
void sb_put_strn(st_buf *b, const char *s, size_t n);
void sb_put_strs(st_buf *b, const char *const *v, size_t n);

typedef struct {
	const char *p;
	size_t n;
	bool err;
} sb_dec;

uint64_t sb_get_u64(sb_dec *d);
/* Points into the message (NUL-terminated); "" after an error. */
const char *sb_get_str(sb_dec *d);
/* An array of n pointers into the message plus a NULL terminator
 * (malloc'd; free() only the array); NULL after an error. */
const char **sb_get_strs(sb_dec *d, size_t *n);

/* One message with fds (MSG_NOSIGNAL; EINTR retried): 0 or -1 (errno). */
int sb_send(int sock, const void *p, size_t n, const int *fds, int nfds);
/* Receives one whole message into out (reset first) and up to max fds
 * (close-on-exec): 1, 0 at end of stream, -1 (errno). Extra fds are
 * closed. */
int sb_recv(int sock, st_buf *out, int *fds, int *nfds, int max);
void sb_close_fds(const int *fds, int n);

/* Moves keep to fd 3, /dev/null on 0-2, closes every other descriptor:
 * forked helpers must not hold other processes' pipe ends. Returns 3. */
int sb_isolate_fds(int keep);
/* Every signal back to its default disposition, mask empty, then the
 * terminal signals (INT QUIT TSTP TTIN TTOU HUP) ignored. */
void sb_helper_signals(void);
/* Writes s to path (O_WRONLY): 0 or -1 (errno). */
int sb_write_file(const char *path, const char *s);
/* setgroups "deny", then "<inside> <outside> 1" for uid and gid of the
 * calling process (just after unshare(CLONE_NEWUSER)). */
int sb_map_self(uid_t uid, gid_t gid, uid_t inside, gid_t inside_gid);
/* Drops the bounding, ambient, effective, permitted and inheritable
 * capability sets of the calling thread: 0 or -1 with *what. */
int sb_drop_caps(const char **what);

/* mount_setattr(2) on path (AT_FDCWD) with flags, setting/clearing attrs. */
int sb_mount_setattr(const char *path, unsigned flags, uint64_t set, uint64_t clr);
#define SB_MOUNT_ATTR_RDONLY 0x1ULL

/* ---- the template process (src/sandbox_tmpl.c) ----
 *
 * Control protocol between Sting and its template (fd 3 of the template):
 *   Sting -> template
 *     SB_T_CGROUP  u64 use (1 = enter the scope's D/template)
 *     SB_T_NEW     project, tree (inside), env id, u64 no_net, u64 size,
 *                  u64 leaf (fds: the leaf directory when leaf = 1)
 *   template -> Sting
 *     SB_T_USERNS  u64 errno (the user namespace could not be made)
 *     SB_T_READY   cgroup failure reason ("" = none)
 *     SB_T_FAIL    message
 *     SB_T_SPAWNED u64 pid (fds: Sting's end of the init's socket, pidfd)
 *     SB_T_ERR     message ("" = the template is gone)
 * On the init's socket (Go wire.go's opSpawn, opPid, opAck):
 *   init -> Sting  SB_I_READY (fds: the project's upper layer, in env mode
 *                  then the root's upper layer) or SB_I_FAIL message
 *   Sting -> init  SB_I_SPAWN u64 flags (SB_X_SETSID, SB_X_CTTY), dir,
 *                  argv, env, u64 nfiles, u64 mask of present files (fds:
 *                  the status pipe's write end, then the present files)
 *   init -> Sting  SB_I_PID u64 pid in the sandbox (fds: its pidfd), or
 *                  SB_I_SPAWNERR message
 *   Sting -> init  SB_I_ACK once it has resolved the pid (init reaps
 *                  nothing before), SB_I_SHUTDOWN
 * The init writes each started process's raw wait status on its status
 * pipe when it reaps it (st_child_register); it shuts its sandbox down
 * when its socket ends. */
enum {
	SB_T_CGROUP = 'c',
	SB_T_NEW = 'n',
	SB_T_USERNS = 'u',
	SB_T_READY = 'r',
	SB_T_FAIL = 'f',
	SB_T_SPAWNED = 'p',
	SB_T_ERR = 'e',
	SB_I_READY = 'R',
	SB_I_FAIL = 'F',
	SB_I_SPAWN = 'S',
	SB_I_PID = 'P',
	SB_I_SPAWNERR = 'E',
	SB_I_ACK = 'A',
	SB_I_SHUTDOWN = 'Q',
};
#define SB_X_SETSID 1
#define SB_X_CTTY 2

/* What the template needs, filled by Sting before the fork (the forked
 * process reads its copy). */
struct sb_tmpl_conf {
	bool env, self;
	uid_t uid;
	gid_t gid;
	char *name, *group;  /* the caller's user and group names (8.3) */
	char *home;          /* the caller's $HOME, resolved ("" = none) */
	char *inside_home;   /* $HOME inside sandboxes */
	char **home_files, **host_paths;
	size_t n_home_files, n_host_paths;
	char *ram_tier, *disk_tier, *root_dir; /* env mode */
	char *runtime_dir;   /* host mode: the directory to cover ("" = none) */
};

/* The template process: never returns. ctl is its end of the control
 * socket. */
ST_NORETURN void sb_template_main(const struct sb_tmpl_conf *c, int ctl);

/* The kernel probe's message (spec/env.md 8.1 step 4) for release. */
void sb_probe_message(st_buf *out, const char *release);

/* path is dir or below it. */
bool sb_under(const char *path, const char *dir);
/* Under /.sting, /proc or /dev (spec/env.md 8.1). */
bool sb_reserved(const char *path);
/* The distinct mount points of /proc/self/mountinfo strictly below dir,
 * sorted (malloc'd strings and array); NULL with *n = 0 when none, -1 on
 * a read error (errno). */
int sb_points_below(const char *dir, char ***out, size_t *n);
void sb_strv_free(char **v, size_t n);

#endif
