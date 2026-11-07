#include "sting/fs.h"
#include "fs_platform.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s (errno=%d)\n", __FILE__, __LINE__, #c, errno); failures++; } } while (0)
static st_str S(const char *s) { return (st_str){(char *)s, strlen(s)}; }

struct fixture { char path[PATH_MAX]; int parent, root; };

static void put(int root, const char *path, const char *data)
{
	int fd = openat(root, path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	if (fd < 0 || write(fd, data, strlen(data)) != (ssize_t)strlen(data)) exit(2);
	close(fd);
}

static bool contains(int root, const char *path, const char *data)
{
	int fd = openat(root, path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0) return false;
	char buf[32]; ssize_t n = read(fd, buf, sizeof buf); close(fd);
	return n == (ssize_t)strlen(data) && !memcmp(buf, data, (size_t)n);
}

static struct fixture fixture(void)
{
	mkdir("build/platform-tests", 0700);
	struct fixture f = {.parent = -1, .root = -1};
	strcpy(f.path, "build/platform-tests/fs-XXXXXX");
	if (!mkdtemp(f.path)) exit(2);
	f.parent = open(f.path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (f.parent < 0 || mkdirat(f.parent, "root", 0700) < 0 || mkdirat(f.parent, "outside", 0700) < 0) exit(2);
	f.root = openat(f.parent, "root", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (f.root < 0 || mkdirat(f.root, "sub", 0700) < 0 || mkdirat(f.root, "sp ace", 0700) < 0) exit(2);
	put(f.root, "file", "inside"); put(f.root, "sub/file", "inside");
	put(f.root, "sub/mutable", "inside");
	put(f.root, "sp ace/é", "inside"); put(f.root, "truncate", "inside");
	put(f.parent, "outside/file", "outside");
	put(f.parent, "outside/mutable", "outside");
	if (symlinkat("file", f.root, "leaf") < 0 || symlinkat("sub", f.root, "link") < 0 ||
	    symlinkat("../outside", f.root, "escape") < 0) exit(2);
	char absolute[PATH_MAX];
	if (!realpath(f.path, absolute)) exit(2);
	size_t n = strlen(absolute);
	if (n + sizeof "/outside/file" > sizeof absolute) exit(2);
	memcpy(absolute+n, "/outside/file", sizeof "/outside/file");
	if (symlinkat(absolute, f.root, "abs") < 0) exit(2);
	return f;
}

static void cleanup(struct fixture *f)
{
	const char *names[] = {"file", "truncate", "new", "leaf", "link", "escape", "abs"};
	for (size_t i = 0; i < ST_ARRAY_LEN(names); i++) unlinkat(f->root, names[i], 0);
	const char *dirs[] = {"sub", "parked", "sp ace"};
	for (size_t i = 0; i < ST_ARRAY_LEN(dirs); i++) {
		int fd = openat(f->root, dirs[i], O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		if (fd >= 0) { unlinkat(fd, "file", 0); unlinkat(fd, "mutable", 0); unlinkat(fd, "é", 0); close(fd); }
		unlinkat(f->root, dirs[i], 0); unlinkat(f->root, dirs[i], AT_REMOVEDIR);
	}
	close(f->root);
	int outside = openat(f->parent, "outside", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (outside >= 0) { unlinkat(outside, "file", 0); unlinkat(outside, "mutable", 0); close(outside); }
	unlinkat(f->parent, "outside", AT_REMOVEDIR);
	unlinkat(f->parent, "root", 0); unlinkat(f->parent, "root", AT_REMOVEDIR); unlinkat(f->parent, "moved", AT_REMOVEDIR);
	close(f->parent); CHECK(rmdir(f->path) == 0);
}

static bool supported(struct fixture *f)
{
	int fd = st_fs_open_beneath(f->root, S("file"), O_RDONLY, 0);
#if defined(__APPLE__)
	if (fd < 0 && errno == ENOTSUP) return false;
#endif
	CHECK(fd >= 0);
	if (fd >= 0) close(fd);
	return fd >= 0;
}

static void release_vectors(void)
{
	FILE *f = fopen("../../spec/vectors/fs-beneath-release.tsv", "r");
	if (!f) exit(2);
	char line[512]; size_t count = 0;
	while (fgets(line, sizeof line, f)) {
		if (*line == '#') continue;
		char *name = strtok(line, "\t"), *result = strtok(NULL, "\t"), *release = strtok(NULL, "\t\r\n");
		if (!name || !result || !release) exit(2);
		CHECK(st_fs_beneath_darwin_release(!strcmp(release, "-") ? "" : release) == !strcmp(result, "accept"));
		count++;
	}
	CHECK(!ferror(f) && count == 18); fclose(f);
}

static int flags(char *s)
{
	int value = 0; char *save;
	for (char *p = strtok_r(s, ",", &save); p; p = strtok_r(NULL, ",", &save)) {
		if (!strcmp(p, "read")) value |= O_RDONLY;
		else if (!strcmp(p, "write")) value |= O_WRONLY;
		else if (!strcmp(p, "create")) value |= O_CREAT;
		else if (!strcmp(p, "exclusive")) value |= O_EXCL;
		else if (!strcmp(p, "truncate")) value |= O_TRUNC;
		else if (!strcmp(p, "append")) value |= O_APPEND;
		else if (!strcmp(p, "directory")) value |= O_DIRECTORY;
		else if (!strcmp(p, "nofollow")) value |= O_NOFOLLOW;
		else if (!strcmp(p, "nonblock")) value |= O_NONBLOCK;
		else if (!strcmp(p, "invalid")) value |= 1<<30;
		else if (!strcmp(p, "access-invalid")) value |= O_ACCMODE;
		else exit(2);
	}
	return value;
}

static void path_vectors(void)
{
	struct fixture fx = fixture(); bool available = supported(&fx);
	FILE *f = fopen("../../spec/vectors/fs-beneath.tsv", "r");
	if (!f) exit(2);
	char line[512]; size_t count = 0;
	while (fgets(line, sizeof line, f)) {
		if (*line == '#') continue;
		char *name = strtok(line, "\t"), *result = strtok(NULL, "\t"), *hex = strtok(NULL, "\t"),
			*fl = strtok(NULL, "\t"), *mode = strtok(NULL, "\t\r\n");
		if (!name || !result || !hex || !fl || !mode) exit(2);
		char path[256]; size_t n = !strcmp(hex, "-") ? 0 : strlen(hex)/2;
		if (n > sizeof path || (strcmp(hex, "-") && strlen(hex)%2)) exit(2);
		for (size_t i = 0; i < n; i++) { unsigned byte; if (sscanf(hex+2*i, "%2x", &byte) != 1) exit(2); path[i] = (char)byte; }
		int fd = st_fs_open_beneath(fx.root, (st_str){path, n}, flags(fl), (uint32_t)strtoul(mode, NULL, 8));
		bool accept = available && !strcmp(result, "accept");
		if ((fd >= 0) != accept) { fprintf(stderr, "vector %s failed (errno=%d)\n", name, errno); failures++; }
		if (fd >= 0) { int fdflags = fcntl(fd, F_GETFD); CHECK(fdflags >= 0 && (fdflags & FD_CLOEXEC)); close(fd); }
		if (!available && !strcmp(result, "accept")) CHECK(fd == -1 && errno == ENOTSUP);
		count++;
	}
	CHECK(!ferror(f) && count == 31); fclose(f);
	CHECK(contains(fx.parent, "outside/file", "outside") && contains(fx.root, "file", "inside"));
	struct stat st;
	if (available) {
		CHECK(contains(fx.root, "truncate", ""));
		CHECK(fstatat(fx.root, "new", &st, AT_SYMLINK_NOFOLLOW) == 0 && (st.st_mode & 0777) == 0600);
	} else {
		CHECK(fstatat(fx.root, "new", &st, AT_SYMLINK_NOFOLLOW) == -1 && errno == ENOENT);
		CHECK(contains(fx.root, "truncate", "inside"));
		puts("test_fs: older Darwin kernel explicitly rejected; mutation/lookup stress unavailable");
	}
	cleanup(&fx);
}

static void root_binding(void)
{
	struct fixture fx = fixture();
	CHECK(st_fs_open_beneath(-1, S("file"), O_RDONLY, 0) == -1 && errno == EINVAL);
	CHECK(st_fs_open_beneath(AT_FDCWD, S("file"), O_RDONLY, 0) == -1 && errno == EINVAL);
	CHECK(st_fs_open_beneath(fx.root, (st_str){NULL, 0}, O_RDONLY, 0) == -1 && errno == EINVAL);
	CHECK(st_fs_open_beneath(fx.root, (st_str){NULL, 4096}, O_RDONLY, 0) == -1 && errno == ENAMETOOLONG);
	if (!supported(&fx)) { cleanup(&fx); return; }
	int plain = st_fs_open_beneath(fx.root, S("file"), O_RDONLY, 0);
	CHECK(plain >= 0);
	if (plain >= 0) { CHECK(st_fs_open_beneath(plain, S("file"), O_RDONLY, 0) == -1 && errno == ENOTDIR); close(plain); }
	CHECK(renameat(fx.parent, "root", fx.parent, "moved") == 0);
	CHECK(symlinkat("outside", fx.parent, "root") == 0);
	int fd = st_fs_open_beneath(fx.root, S("file"), O_RDONLY, 0);
	CHECK(fd >= 0);
	if (fd >= 0) { char b[7]; CHECK(read(fd, b, sizeof b) == 6 && !memcmp(b, "inside", 6)); close(fd); }
	int closed = fcntl(fx.root, F_DUPFD_CLOEXEC, 3);
	CHECK(closed >= 0); close(closed);
	CHECK(st_fs_open_beneath(closed, S("file"), O_RDONLY, 0) == -1 && errno == EBADF);
	cleanup(&fx);
}

struct racer { int root; atomic_bool stop, started; atomic_int failed, swaps; };
static void *swap(void *ud)
{
	struct racer *r = ud;
	while (!atomic_load(&r->stop)) {
		if (renameat(r->root, "sub", r->root, "parked") < 0 || symlinkat("../outside", r->root, "sub") < 0) {
			atomic_store(&r->failed, 1); atomic_store(&r->started, true); return NULL;
		}
		atomic_fetch_add(&r->swaps, 1); atomic_store(&r->started, true);
		if (unlinkat(r->root, "sub", 0) < 0 || renameat(r->root, "parked", r->root, "sub") < 0) {
			atomic_store(&r->failed, 1); return NULL;
		}
	}
	return NULL;
}

static void symlink_race(void)
{
	struct fixture fx = fixture();
	if (!supported(&fx)) { cleanup(&fx); return; }
	struct racer r = {.root = fx.root}; pthread_t thread;
	if (pthread_create(&thread, NULL, swap, &r)) { CHECK(false); cleanup(&fx); return; }
	while (!atomic_load(&r.started)) sched_yield();
	for (int i = 0; i < 2000; i++) {
		if (i%4 == 0) {
			int fd = st_fs_open_beneath(fx.root, S("sub/mutable"), O_WRONLY | O_TRUNC, 0);
			if (fd >= 0) close(fd);
			else CHECK(errno == ENOENT || errno == ENOTDIR || errno == ELOOP || errno == EACCES || errno == EXDEV || errno == EAGAIN);
		}
		int fd = st_fs_open_beneath(fx.root, S("sub/file"), O_RDONLY, 0);
		if (fd < 0) { CHECK(errno == ENOENT || errno == ENOTDIR || errno == ELOOP || errno == EACCES || errno == EXDEV || errno == EAGAIN); continue; }
		char b[8]; ssize_t n = read(fd, b, sizeof b); close(fd);
		CHECK(n == 6 && !memcmp(b, "inside", 6));
	}
	atomic_store(&r.stop, true); pthread_join(thread, NULL);
	CHECK(!atomic_load(&r.failed) && atomic_load(&r.swaps) > 0);
	CHECK(contains(fx.parent, "outside/file", "outside"));
	CHECK(contains(fx.parent, "outside/mutable", "outside"));
	cleanup(&fx);
}

int main(void)
{
	release_vectors(); path_vectors(); root_binding(); symlink_race();
	if (!failures) puts("test_fs: ok (31 path / 18 release vectors, explicit roots, confinement and symlink races)");
	return failures ? 1 : 0;
}
