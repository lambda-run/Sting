/* Compiles the actual reader function bodies, extracted by
 * tools/test-c-file-errors.py. Only open/fstat/read/close are substituted;
 * production code has no mutable test hooks or duplicate reader algorithm. */
#include "sting/base.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures, checks;
#define CHECK(c, why) do { checks++; if (!(c)) { fprintf(stderr, "%s:%d: %s: %s\n", __FILE__, __LINE__, why, #c); failures++; } } while (0)

static int stat_error, opener_error, read_error_after, interrupted_reads;
static int stat_calls, read_calls, close_calls, opened_fd, opened_flags;
static int openat_calls, create_error;
static int created_fd;
static bool create_success, created_closed_before_metadata;
static mode_t failed_mode;
static bool leave_stat_untouched;
static size_t read_chunk;

static int fake_fstat(int fd, struct stat *out)
{
	stat_calls++;
	if (!stat_error) return fstat(fd, out);
	/* Failed fstat output is not valid metadata, even if it happens to look
	 * regular. Test nonregular/regular poison and no output write at all. */
	if (!leave_stat_untouched) { memset(out, 0xa5, sizeof *out); out->st_mode = failed_mode; }
	errno = stat_error;
	return -1;
}

static int fake_close(int fd)
{
	close_calls++;
	int result = close(fd);
	/* A successful close is allowed to change errno. Readers must preserve
	 * the original failing syscall's errno, not the cleanup side effect. */
	errno = EINTR;
	return result;
}

static ssize_t fake_read(int fd, void *out, size_t n)
{
	read_calls++;
	if (interrupted_reads) { interrupted_reads--; errno = EINTR; return -1; }
	if (read_error_after >= 0 && read_calls > read_error_after) { errno = EIO; return -1; }
	if (read_chunk && n > read_chunk) n = read_chunk;
	return read(fd, out, n);
}

/* Both original opener signatures are accepted. No confinement claim is made
 * by this shim: those syscalls have separate real-kernel race/vector tests. */
static int open_beneath(int root, const char *relative, int flags, ...)
{
	(void)relative;
	opened_flags = flags;
	if (opener_error) { st_seterr("fixture opener failure"); errno = opener_error; return -1; }
	opened_fd = fcntl(root, F_DUPFD_CLOEXEC, 3);
	return opened_fd;
}

/* O_PATH appears only as a token in the extracted Linux build helper. Darwin
 * does not receive a fake flag in a real syscall: this openat shim consumes it. */
#ifndef O_PATH
#define O_PATH 0x10000000
#endif
static int fake_openat(int root, const char *relative, int flags, ...)
{
	(void)relative; openat_calls++;
	if (flags & O_CREAT) {
		if (create_success && !create_error) { created_fd = fcntl(root, F_DUPFD_CLOEXEC, 3); return created_fd; }
		errno = create_error ? create_error : EEXIST; return -1;
	}
	if (create_success) created_closed_before_metadata = fcntl(created_fd, F_GETFD) == -1 && errno == EBADF;
	opened_flags = flags;
	if (opener_error) { errno = opener_error; return -1; }
	opened_fd = fcntl(root, F_DUPFD_CLOEXEC, 3);
	return opened_fd;
}

#define fstat fake_fstat
#define read fake_read
#define close fake_close
#define openat fake_openat
#include "extracted_file_readers.h"
#undef openat
#undef close
#undef read
#undef fstat

static void reset(int fd)
{
	stat_error = opener_error = interrupted_reads = stat_calls = read_calls = close_calls = 0;
	openat_calls = create_error = 0;
	created_fd = -1; create_success = created_closed_before_metadata = false;
	read_error_after = -1; read_chunk = 0; opened_fd = -1; opened_flags = 0;
	failed_mode = 0; leave_stat_untouched = false;
	if (fd >= 0) (void)lseek(fd, 0, SEEK_SET);
	st_seterr("previous diagnostic");
}

static void owned_closed(int borrowed)
{
	CHECK(opened_fd >= 0 && close_calls == (create_success ? 2 : 1), "owned descriptors must close exactly once each");
	CHECK(!create_success || created_closed_before_metadata, "creation descriptor leaked into metadata open");
	CHECK(fcntl(opened_fd, F_GETFD) == -1 && errno == EBADF, "owned descriptor leaked");
	CHECK(fcntl(borrowed, F_GETFD) >= 0, "borrowed root descriptor was closed");
}

static void stat_failures(int file)
{
	const int errors[] = {EIO, EBADF, EINTR};
	const mode_t modes[] = {0, S_IFDIR | 0700, S_IFLNK | 0777, S_IFREG | 0600};
	for (size_t e = 0; e < ST_ARRAY_LEN(errors); e++) for (size_t m = 0; m <= ST_ARRAY_LEN(modes); m++) {
		reset(file); stat_error = errors[e]; leave_stat_untouched = m == ST_ARRAY_LEN(modes);
		if (!leave_stat_untouched) failed_mode = modes[m];
		st_buf out = {0}; st_buf_puts(&out, "unchanged");
		int result = read_rel(file, "file", &out, 64), saved = errno;
		CHECK(result == -1 && saved == errors[e], "agent metadata failure misclassified/lost errno");
		CHECK(out.n == 9 && !memcmp(out.p, "unchanged", 9), "agent metadata failure changed output");
		CHECK(stat_calls == 1 && read_calls == 0, "agent read after metadata failure");
		CHECK((opened_flags & (O_NONBLOCK | O_NOFOLLOW)) == (O_NONBLOCK | O_NOFOLLOW), "agent opener protections changed");
		owned_closed(file); st_buf_free(&out);

		reset(file); stat_error = errors[e]; leave_stat_untouched = m == ST_ARRAY_LEN(modes);
		if (!leave_stat_untouched) failed_mode = modes[m];
		result = open_regular(file, "item"); saved = errno;
		char want[256], text[128];
		snprintf(want, sizeof want, "sandbox: commit: open item: %s", sb_errtext(errors[e], text));
		CHECK(result == -1 && saved == errors[e], "commit metadata failure lost errno");
		CHECK(!strcmp(st_errmsg(), want), "commit metadata failure misclassified diagnostic");
		CHECK(stat_calls == 1 && read_calls == 0, "commit read after metadata failure");
		owned_closed(file);

		reset(file); stat_error = errors[e]; leave_stat_untouched = m == ST_ARRAY_LEN(modes);
		if (!leave_stat_untouched) failed_mode = modes[m];
		st_buf err = {0}; st_buf_puts(&err, "prefix: ");
		create_success = m%2 != 0;
		result = open_file_at(file, "item", "file", &err); saved = errno;
		snprintf(want, sizeof want, "prefix: item: %s", sb_errtext(errors[e], text));
		CHECK(result == -1 && saved == errors[e], "build metadata failure lost errno");
		CHECK(!strcmp(err.p, want), "build metadata failure misclassified diagnostic");
		CHECK(stat_calls == 1 && read_calls == 0 && openat_calls == 2, "build used failed metadata");
		CHECK((opened_flags & (O_PATH | O_NOFOLLOW | O_CLOEXEC)) == (O_PATH | O_NOFOLLOW | O_CLOEXEC), "build metadata opener protections changed");
		owned_closed(file); st_buf_free(&err);
	}
}

static void nonregular(int directory)
{
	reset(directory);
	st_buf out = {0}; st_buf_puts(&out, "unchanged");
	int result = read_rel(directory, "dir", &out, 64), saved = errno;
	CHECK(result == 0 && saved == 0, "agent nonregular skip changed");
	CHECK(out.n == 9 && !strcmp(out.p, "unchanged") && read_calls == 0, "agent read nonregular contents");
	owned_closed(directory); st_buf_free(&out);
	reset(directory);
	CHECK(open_regular(directory, "dir") == -1, "commit accepted nonregular file");
	CHECK(!strcmp(st_errmsg(), "sandbox: commit: open dir: not a regular file"), "commit nonregular diagnostic changed");
	CHECK(read_calls == 0, "commit read directory contents");
	owned_closed(directory);
	reset(directory); st_buf error = {0}; create_success = true;
	CHECK(open_file_at(directory, "dir", "dir", &error) == -1 && !strcmp(error.p, "dir: not a file"), "build accepted directory or changed diagnostic");
	CHECK(read_calls == 0, "build read directory contents");
	owned_closed(directory); st_buf_free(&error);
}

static void opener_failures(int file)
{
	const int errors[] = {ENOENT, ELOOP, EACCES};
	for (size_t i = 0; i < ST_ARRAY_LEN(errors); i++) {
		reset(file); opener_error = errors[i];
		st_buf out = {0}; st_buf_puts(&out, "unchanged");
		int result = read_rel(file, "file", &out, 64), saved = errno;
		CHECK(result == (errors[i] == EACCES ? -1 : 0) && saved == errors[i], "agent opener error changed");
		CHECK(stat_calls == 0 && read_calls == 0 && close_calls == 0, "agent used unopened descriptor");
		CHECK(out.n == 9 && !strcmp(out.p, "unchanged"), "opener failure changed output");
		st_buf_free(&out);
		reset(file); opener_error = errors[i];
		result = open_regular(file, "file"); saved = errno;
		CHECK(result == -1 && saved == errors[i] && !strcmp(st_errmsg(), "fixture opener failure"), "commit opener error changed");
		CHECK(stat_calls == 0 && close_calls == 0, "commit used unopened descriptor");
	}
}

static void contents(int file)
{
	const size_t caps[] = {0, 3, 6, 64};
	for (size_t i = 0; i < ST_ARRAY_LEN(caps); i++) {
		reset(file); st_buf out = {0}; st_buf_puts(&out, "unchanged");
		int result = read_rel(file, "file", &out, caps[i]);
		size_t want = caps[i] < 6 ? caps[i] : 6;
		CHECK(result == 1 && out.n == want && !memcmp(out.p, "abcdef", want) && out.p[out.n] == 0, "regular capped content changed");
		CHECK(caps[i] || read_calls == 0, "zero cap performed a read");
		owned_closed(file); st_buf_free(&out);
	}
	reset(file); interrupted_reads = 2;
	st_buf out = {0};
	CHECK(read_rel(file, "file", &out, 64) == 1 && out.n == 6 && !memcmp(out.p, "abcdef", 6), "EINTR read retry changed");
	CHECK(read_calls == 4, "EINTR/EOF read count changed");
	owned_closed(file); st_buf_free(&out);
	for (int after = 0; after <= 1; after++) {
		reset(file); read_error_after = after; read_chunk = 3;
		st_buf_puts(&out, "unchanged");
		int result = read_rel(file, "file", &out, 64), saved = errno;
		CHECK(result == -1 && saved == EIO, "read failure lost errno during cleanup");
		CHECK(out.n == (after ? 3u : 0u) && !memcmp(out.p, "abc", out.n), "read failure prefix handling changed");
		owned_closed(file); st_buf_free(&out);
	}
	reset(file);
	int fd = open_regular(file, "file");
	CHECK(fd >= 0 && close_calls == 0 && stat_calls == 1, "commit did not transfer regular fd");
	if (fd >= 0) { char buf[8]; CHECK(read(fd, buf, sizeof buf) == 6 && !memcmp(buf, "abcdef", 6), "commit returned wrong regular fd"); close(fd); }
	CHECK(fcntl(file, F_GETFD) >= 0, "commit closed borrowed root on success");
	st_buf error = {0};
	for (int created = 0; created <= 1; created++) {
		reset(file); create_success = created != 0; st_buf_puts(&error, "unchanged");
		fd = open_file_at(file, "file", "file", &error);
		CHECK(fd >= 0 && close_calls == created && stat_calls == 1 && openat_calls == 2, "build did not transfer regular fd");
		CHECK(!create_success || created_closed_before_metadata, "build retained creation fd on success");
		CHECK(!strcmp(error.p, "unchanged"), "build success changed error buffer");
		if (fd >= 0) close(fd);
		st_buf_free(&error);
	}
	reset(file); create_error = EACCES;
	CHECK(open_file_at(file, "item", "file", &error) == -1 && openat_calls == 1 && stat_calls == 0 && close_calls == 0, "build ignored create error");
	char want[256], text[128]; snprintf(want, sizeof want, "create item: %s", sb_errtext(EACCES, text));
	CHECK(!strcmp(error.p, want), "build create diagnostic changed"); st_buf_free(&error);
	reset(file); opener_error = EACCES; create_success = true;
	CHECK(open_file_at(file, "item", "file", &error) == -1 && openat_calls == 2 && stat_calls == 0 && close_calls == 1 && created_closed_before_metadata, "build used unopened fd or leaked creation fd");
	snprintf(want, sizeof want, "open item: %s", sb_errtext(EACCES, text));
	CHECK(!strcmp(error.p, want), "build open diagnostic changed"); st_buf_free(&error);
}

int main(int argc, char **argv)
{
	if (argc != 2) return 2;
	int directory = open(argv[1], O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (directory < 0) return 2;
	int file = openat(directory, "data", O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	if (file < 0 || write(file, "abcdef", 6) != 6) return 2;
	stat_failures(file); nonregular(directory); opener_failures(file); contents(file);
	close(file); unlinkat(directory, "data", 0); close(directory);
	if (failures) { fprintf(stderr, "test_file_errors: %d/%d checks failed\n", failures, checks); return 1; }
	printf("test_file_errors: ok (%d checks: poisoned/untouched fstat errors, errno, descriptor ownership, bounded reads)\n", checks);
	return 0;
}
