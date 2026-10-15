/* test_store.c - the environment store (spec/env.md section 2): every
 * family of spec/vectors/env/store (esc, fmtsize, duration, ref names, RAM
 * names, manifests, apply, env texts, ids and build keys) byte for byte,
 * then a store in temporary tiers ($HOME, $XDG_CACHE_HOME and a tmpfs
 * $XDG_RUNTIME_DIR under /dev/shm): objects (small, streamed, unreadable
 * modes, duplicates), write-behind, manifests, keys, refs and rollback,
 * materialization and loading, verify and gc.
 */
#include "sting/store.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "sting/http.h"

static int failures;
#define CHECK(c)                                                                          \
	do {                                                                              \
		if (!(c)) {                                                               \
			fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
			failures++;                                                       \
		}                                                                         \
	} while (0)

#define VEC "../../spec/vectors/env/store/"

static char *slurp(const char *path, size_t *n)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	st_buf b = {0};
	char buf[4096];
	size_t r;
	while ((r = fread(buf, 1, sizeof buf, f)) > 0)
		st_buf_put(&b, buf, r);
	st_buf_put(&b, "", 0);
	fclose(f);
	*n = b.n;
	return b.p;
}

static void expect_file(const char *path, const char *got, size_t n)
{
	size_t wn;
	char *want = slurp(path, &wn);
	if (!want || wn != n || memcmp(want, got, n)) {
		fprintf(stderr, "%s differs:\n--- got\n%.*s--- want\n%s\n", path, (int)n, got, want ? want : "(missing)");
		failures++;
	}
	free(want);
}

static int unhex1(char c)
{
	return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* hex (or "=" for empty) -> bytes, NUL-terminated; *n = length. */
static char *unhex(const char *s, size_t len, size_t *n)
{
	char *out = malloc(len / 2 + 1);
	size_t k = 0;
	if (!(len == 1 && s[0] == '='))
		for (size_t i = 0; i + 1 < len; i += 2)
			out[k++] = (char)(unhex1(s[i]) << 4 | unhex1(s[i + 1]));
	out[k] = 0;
	if (n)
		*n = k;
	return out;
}

/* Rows of a TSV vector (comment lines skipped): fields split at TAB. */
typedef void (*row_fn)(char **f, size_t nf);

static void tsv(const char *name, row_fn fn)
{
	char path[256];
	snprintf(path, sizeof path, VEC "%s", name);
	size_t n;
	char *text = slurp(path, &n);
	CHECK(text != NULL);
	if (!text)
		return;
	int rows = 0;
	for (char *line = text; *line;) {
		char *nl = strchr(line, '\n');
		if (nl)
			*nl = 0;
		if (*line != '#') {
			char *f[8];
			size_t nf = 0;
			for (char *p = line;;) {
				char *t = strchr(p, '\t');
				if (t)
					*t = 0;
				if (nf < 8)
					f[nf++] = p;
				if (!t)
					break;
				p = t + 1;
			}
			fn(f, nf);
			rows++;
		}
		if (!nl)
			break;
		line = nl + 1;
	}
	CHECK(rows > 0);
	free(text);
}

static void esc_row(char **f, size_t nf)
{
	size_t in_n, want_n;
	char *in = unhex(f[0], strlen(f[0]), &in_n), *want = unhex(nf > 1 ? f[1] : "", nf > 1 ? strlen(f[1]) : 0, &want_n);
	st_buf b = {0};
	st_esc(&b, in, in_n);
	if (b.n != want_n || memcmp(b.p, want, want_n)) {
		fprintf(stderr, "esc(%s) differs\n", f[0]);
		failures++;
	}
	st_buf back = {0};
	CHECK(st_unesc(&back, b.p, b.n) == 0 && back.n == in_n && !memcmp(back.p, in, in_n));
	st_buf_free(&back);
	st_buf_free(&b);
	free(in);
	free(want);
}

static void fmtsize_row(char **f, size_t nf)
{
	char out[ST_FMT_MAX];
	st_fmtsize(strtoll(f[0], NULL, 10), out);
	if (strcmp(out, f[1])) {
		fprintf(stderr, "fmtsize(%s) = %s, want %s\n", f[0], out, f[1]);
		failures++;
	}
}

static void duration_row(char **f, size_t nf)
{
	char out[ST_FMT_MAX];
	st_fmtduration(strtoll(f[0], NULL, 10), out);
	if (strcmp(out, f[1])) {
		fprintf(stderr, "duration(%s) = %s, want %s\n", f[0], out, f[1]);
		failures++;
	}
}

static void refname_row(char **f, size_t nf)
{
	const char *got = st_valid_ref_name(f[0]) == 0 ? "ok" : st_errmsg();
	if (strcmp(got, f[1])) {
		fprintf(stderr, "ref name %s: %s, want %s\n", f[0], got, f[1]);
		failures++;
	}
}

static void ramname_row(char **f, size_t nf)
{
	char out[17];
	st_ram_name(f[0], out);
	if (strcmp(out, f[1])) {
		fprintf(stderr, "ramname(%s) = %s, want %s\n", f[0], out, f[1]);
		failures++;
	}
}

/* A .in file: manifests separated by "---" lines. */
static size_t read_vec(const char *path, st_manifest **out, size_t max)
{
	size_t n;
	char *text = slurp(path, &n);
	CHECK(text != NULL);
	if (!text)
		return 0;
	size_t k = 0;
	st_manifest *m = NULL;
	for (char *line = text; *line;) {
		char *nl = strchr(line, '\n');
		if (nl)
			*nl = 0;
		char *f[16];
		size_t nf = 0;
		for (char *p = line; nf < 16;) {
			f[nf++] = p;
			char *sp = strchr(p, ' ');
			if (!sp)
				break;
			*sp = 0;
			p = sp + 1;
		}
		if (!strcmp(f[0], "---")) {
			m = NULL;
		} else if (!strcmp(f[0], "kind")) {
			st_manifest_kind kind = !strcmp(f[1], "layer") ? ST_KIND_LAYER
						: !strcmp(f[1], "tree") ? ST_KIND_TREE
									: ST_KIND_PKG;
			CHECK(k < max);
			m = out[k++] = st_manifest_new(kind);
		} else if (!strcmp(f[0], "meta") && m) {
			char *fields[16];
			for (size_t i = 2; i < nf; i++)
				fields[i - 2] = unhex(f[i], strlen(f[i]), NULL);
			st_manifest_add_meta(m, f[1], (const char *const *)fields, nf - 2);
			for (size_t i = 2; i < nf; i++)
				free(fields[i - 2]);
		} else if (!strcmp(f[0], "entry") && m) {
			st_entry e = {.type = f[1][0]};
			e.mode = (uint32_t)strtoul(f[2], NULL, 8);
			if (strcmp(f[3], "-")) {
				e.size = strtoll(f[3], NULL, 10);
				for (int i = 0; i < 32; i++)
					e.sum[i] = (uint8_t)(unhex1(f[4][2 * i]) << 4 | unhex1(f[4][2 * i + 1]));
			}
			char *epath = unhex(f[5], strlen(f[5]), NULL), *target = nf > 6 ? unhex(f[6], strlen(f[6]), NULL) : NULL;
			e.path = epath;
			e.target = target;
			st_manifest_add(m, &e);
			free(epath);
			free(target);
		} else if (*f[0]) {
			fprintf(stderr, "%s: bad line %s\n", path, f[0]);
			failures++;
		}
		if (!nl)
			break;
		line = nl + 1;
	}
	free(text);
	return k;
}

static void with_ext(char *out, size_t cap, const char *in, const char *ext)
{
	snprintf(out, cap, "%.*s%s", (int)(strlen(in) - 3), in, ext);
}

static void check_id_file(const char *in, const char *ext, const char *id)
{
	char path[512], line[66];
	with_ext(path, sizeof path, in, ext);
	snprintf(line, sizeof line, "%s\n", id);
	expect_file(path, line, 65);
}

static void vec_manifests(void)
{
	glob_t g;
	CHECK(glob(VEC "manifests/*.in", 0, NULL, &g) == 0 && g.gl_pathc > 0);
	for (size_t i = 0; i < g.gl_pathc; i++) {
		st_manifest *ms[4];
		size_t n = read_vec(g.gl_pathv[i], ms, 4);
		CHECK(n >= 1);
		st_buf b = {0};
		if (st_manifest_encode(ms[0], &b) < 0) {
			fprintf(stderr, "%s: %s\n", g.gl_pathv[i], st_errmsg());
			failures++;
		} else {
			char path[512], id[65];
			with_ext(path, sizeof path, g.gl_pathv[i], ".txt");
			expect_file(path, b.p, b.n);
			st_text_id(b.p, b.n, id);
			check_id_file(g.gl_pathv[i], ".id", id);
			st_manifest *back = st_manifest_parse(b.p, b.n);
			CHECK(back != NULL);
			if (back) {
				st_buf again = {0};
				CHECK(st_manifest_encode(back, &again) == 0 && again.n == b.n && !memcmp(again.p, b.p, b.n));
				st_buf_free(&again);
				st_manifest_free(back);
			}
		}
		st_buf_free(&b);
		for (size_t j = 0; j < n; j++)
			st_manifest_free(ms[j]);
	}
	globfree(&g);
}

static void vec_apply(void)
{
	glob_t g;
	CHECK(glob(VEC "apply/*.in", 0, NULL, &g) == 0 && g.gl_pathc > 0);
	for (size_t i = 0; i < g.gl_pathc; i++) {
		st_manifest *ms[8];
		size_t n = read_vec(g.gl_pathv[i], ms, 8);
		st_tree *t = st_tree_new();
		for (size_t j = 0; j < n; j++) {
			st_buf b = {0};
			CHECK(st_manifest_encode(ms[j], &b) == 0);
			CHECK(st_tree_apply(t, ms[j]) == 0);
			st_buf_free(&b);
		}
		st_manifest *tm = st_tree_manifest(t);
		st_buf b = {0};
		CHECK(st_manifest_encode(tm, &b) == 0);
		char path[512], id[65];
		with_ext(path, sizeof path, g.gl_pathv[i], ".txt");
		expect_file(path, b.p, b.n);
		st_text_id(b.p, b.n, id);
		check_id_file(g.gl_pathv[i], ".id", id);
		CHECK(st_tree_len(t) == tm->n_ent);
		st_buf_free(&b);
		st_manifest_free(tm);
		st_tree_free(t);
		for (size_t j = 0; j < n; j++)
			st_manifest_free(ms[j]);
	}
	globfree(&g);
}

static void vec_env(void)
{
	glob_t g;
	CHECK(glob(VEC "env/*.in", 0, NULL, &g) == 0 && g.gl_pathc > 0);
	for (size_t i = 0; i < g.gl_pathc; i++) {
		st_manifest *ms[2];
		size_t n = read_vec(g.gl_pathv[i], ms, 2);
		CHECK(n == 1);
		st_buf text = {0};
		st_buf_puts(&text, "sting-env-v1\n");
		for (size_t j = 0; j < ms[0]->n_meta; j++) {
			st_buf_puts(&text, ms[0]->meta[j].key);
			for (size_t k = 0; k < ms[0]->meta[j].n; k++) {
				st_buf_putc(&text, ' ');
				st_esc(&text, ms[0]->meta[j].fields[k], strlen(ms[0]->meta[j].fields[k]));
			}
			st_buf_putc(&text, '\n');
		}
		st_env *e = st_env_parse(text.p, text.n);
		if (!e) {
			fprintf(stderr, "%s: %s\n", g.gl_pathv[i], st_errmsg());
			failures++;
		} else {
			st_buf b = {0};
			CHECK(st_env_encode(e, &b) == 0);
			char path[512], id[65], key[65];
			with_ext(path, sizeof path, g.gl_pathv[i], ".txt");
			expect_file(path, b.p, b.n);
			st_text_id(b.p, b.n, id);
			check_id_file(g.gl_pathv[i], ".id", id);
			st_env_build_key(e, key);
			check_id_file(g.gl_pathv[i], ".key", key);
			st_buf_free(&b);
			st_env_free(e);
		}
		st_buf_free(&text);
		st_manifest_free(ms[0]);
	}
	globfree(&g);
}

static void text_rules(void)
{
	/* parse rejects non-canonical texts */
	static const char *const bad[] = {
		"sting-tree-v1\n",                                /* no empty line */
		"sting-tree-v1\n\nd 0755 - - b\nd 0755 - - a\n",  /* unsorted */
		"sting-tree-v1\n\nd 0755 - - a/b\n",              /* parent missing */
		"sting-tree-v1\n\nw 0000 - - a\n",                /* w outside a layer */
		"sting-tree-v1\n\nd 0755 - - a%20\n",             /* fine */
		"sting-pkg-v1\n\nf 0644 05 2cf24dba5fb0a30e26e83b2ac5b9e29e1b161e5c1fa7425e73043362938b9824 a\n",
		"sting-pkg-v1\n\nd 0755 - - a%2f\n",              /* lowercase escape */
		"sting-pkg-v1\n\nd 0755 - - %41\n",               /* escaped plain byte */
		"sting-tree-v1\nx y\n\n",                         /* tree with metadata */
	};
	for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
		st_manifest *m = st_manifest_parse(bad[i], strlen(bad[i]));
		CHECK((m != NULL) == (i == 4));
		st_manifest_free(m);
	}
	/* tree diff */
	st_manifest *a = st_manifest_parse("sting-tree-v1\n\nd 0755 - - a\nd 0755 - - b\nl 0777 - - c x\n",
					   strlen("sting-tree-v1\n\nd 0755 - - a\nd 0755 - - b\nl 0777 - - c x\n"));
	st_manifest *b = st_manifest_parse("sting-tree-v1\n\nd 0700 - - b\nl 0777 - - c x\nd 0755 - - d\n",
					   strlen("sting-tree-v1\n\nd 0700 - - b\nl 0777 - - c x\nd 0755 - - d\n"));
	CHECK(a && b);
	if (a && b) {
		st_tree_change *c;
		size_t n = st_diff_trees(a, b, &c);
		CHECK(n == 3 && c[0].op == 'D' && !strcmp(c[0].path, "a") && c[1].op == 'M' && !strcmp(c[1].path, "b") &&
		      c[2].op == 'A' && !strcmp(c[2].path, "d"));
		free(c);
	}
	st_manifest_free(a);
	st_manifest_free(b);
}

/* ---- a store in temporary tiers ---- */

static char tmp_home[64], tmp_run[64];

static void rm_rf(const char *p)
{
	char cmd[256];
	snprintf(cmd, sizeof cmd, "chmod -R u+rwx '%s' 2>/dev/null; rm -rf '%s'", p, p);
	if (system(cmd) != 0)
		fprintf(stderr, "cleanup of %s failed\n", p);
}

static char *capture(int (*fn)(st_store *, FILE *, void *), st_store *s, void *ud, int *rc)
{
	char *buf = NULL;
	size_t n = 0;
	FILE *f = open_memstream(&buf, &n);
	*rc = fn(s, f, ud);
	fclose(f);
	return buf;
}

static int do_verify(st_store *s, FILE *f, void *ud)
{
	int problems = -1;
	int rc = st_store_verify(s, f, &problems);
	*(int *)ud = problems;
	return rc;
}

static int do_gc(st_store *s, FILE *f, void *ud)
{
	return st_store_gc(s, f);
}

static st_store *open_store(const char *mode)
{
	st_store_opts o = {.store = mode, .ram_store_max_percent = 25, .keep = 1, .index_ttl = 3600};
	st_store *s = st_store_open(&o, stderr);
	if (!s)
		fprintf(stderr, "open: %s\n", st_errmsg());
	return s;
}

static size_t tmp_entries(st_store *s, st_tier t)
{
	char p[512];
	snprintf(p, sizeof p, "%s/tmp", st_store_root(s, t));
	DIR *d = opendir(p);
	size_t n = 0;
	struct dirent *de;
	while (d && (de = readdir(d)))
		n += strcmp(de->d_name, ".") && strcmp(de->d_name, "..");
	if (d)
		closedir(d);
	return n;
}

struct group_arg {
	st_store *s;
	int i, created;
	bool failed;
};

/* One batch of 20 objects, half of them shared with every other batch. */
static void *group_writer(void *p)
{
	struct group_arg *a = p;
	st_batch *b = st_store_batch(a->s, ST_TIER_DISK);
	if (!b) {
		a->failed = true;
		return NULL;
	}
	for (int j = 0; j < 20; j++) {
		char c[64];
		if (j % 2)
			snprintf(c, sizeof c, "own%d-%d", a->i, j);
		else
			snprintf(c, sizeof c, "shared%d", j);
		st_object o;
		if (st_batch_put(b, c, strlen(c), 0644, &o) < 0)
			a->failed = true;
	}
	if (st_batch_commit(b, &a->created, NULL) < 0)
		a->failed = true;
	return NULL;
}

/* Batches (spec/env.md 2.7: one syncfs per batch before its renames). */
static void batch_tests(void)
{
	st_store *s = open_store("ram");
	CHECK(s != NULL);
	if (!s)
		return;
	size_t big_n = 200000;
	char *big = malloc(big_n + 1);
	memset(big, 'b', big_n);
	big[big_n] = 'x';
	st_batch *b = st_store_batch(s, ST_TIER_DISK);
	CHECK(b != NULL);
	const char *data[] = {"one", "two", "one", big, ""};
	size_t lens[] = {3, 3, 3, big_n, 0};
	st_object o[5];
	for (int i = 0; i < 5; i++) {
		CHECK(st_batch_put(b, data[i], lens[i], 0644, &o[i]) == 0 && !o[i].created &&
		      o[i].size == (int64_t)lens[i]);
		uint8_t sum[32];
		CHECK(st_sha256(data[i], lens[i], sum) == 0 && !memcmp(sum, o[i].sum, 32));
	}
	CHECK(!st_store_has_object(s, o[0].sum, 0644, NULL)); /* invisible until commit */
	int created = -1;
	int64_t bytes = -1;
	CHECK(st_batch_commit(b, &created, &bytes) == 0 && created == 4 && bytes == (int64_t)(3 + 3 + big_n));
	for (int i = 0; i < 5; i++) {
		st_tier where;
		CHECK(st_store_has_object(s, o[i].sum, 0644, &where) && where == ST_TIER_DISK);
	}
	/* the same objects again create nothing */
	b = st_store_batch(s, ST_TIER_DISK);
	CHECK(st_batch_put(b, big, big_n, 0644, NULL) == 0 && st_batch_put(b, "one", 3, 0644, NULL) == 0);
	CHECK(st_batch_commit(b, &created, NULL) == 0 && created == 0);
	/* abort leaves nothing behind */
	b = st_store_batch(s, ST_TIER_DISK);
	st_object ab;
	CHECK(st_batch_put(b, big, big_n + 1, 0600, &ab) == 0);
	st_batch_abort(b);
	CHECK(!st_store_has_object(s, ab.sum, 0600, NULL) && tmp_entries(s, ST_TIER_DISK) == 0);
	/* RAM batches publish at once and still count */
	b = st_store_batch(s, ST_TIER_RAM);
	st_object ro;
	CHECK(st_batch_put(b, "ram", 3, 04111, &ro) == 0 && st_store_has_object(s, ro.sum, 04111, NULL));
	CHECK(st_batch_commit(b, &created, NULL) == 0 && created == 1);
	free(big);
	/* the store lock was released: gc can take it exclusively */
	char *out = NULL;
	size_t on = 0;
	FILE *f = open_memstream(&out, &on);
	CHECK(st_store_gc(s, f) == 0);
	fclose(f);
	free(out);
	CHECK(st_store_close(s) == 0);

	/* 16 concurrent batches share syncfs calls; shared objects are
	 * created once */
	s = open_store("disk");
	CHECK(s != NULL);
	if (!s)
		return;
	pthread_t th[16];
	struct group_arg args[16];
	for (int i = 0; i < 16; i++) {
		args[i] = (struct group_arg){s, i, 0, false};
		CHECK(pthread_create(&th[i], NULL, group_writer, &args[i]) == 0);
	}
	int total = 0;
	for (int i = 0; i < 16; i++) {
		pthread_join(th[i], NULL);
		CHECK(!args[i].failed);
		total += args[i].created;
	}
	CHECK(total == 10 + 16 * 10);
	int problems = -1, rc;
	out = capture(do_verify, s, &problems, &rc);
	CHECK(rc == 0 && problems == 0);
	free(out);
	CHECK(tmp_entries(s, ST_TIER_DISK) == 0);
	CHECK(st_store_close(s) == 0);
}

/* Object head growth, spill boundaries and failed disk publication. */
static void pipeline_tests(void)
{
	char *cache = strdup(getenv("XDG_CACHE_HOME"));
	char isolated[128];
	snprintf(isolated, sizeof isolated, "%s/pipeline", tmp_home);
	setenv("XDG_CACHE_HOME", isolated, 1);
	st_store *s = open_store("ram");
	CHECK(s != NULL);
	if (!s) {
		setenv("XDG_CACHE_HOME", cache, 1);
		free(cache);
		return;
	}
	const size_t sizes[] = {0, 65535, 65536, 65537, 196625};
	const size_t chunks[] = {1, 1024, 65535, 65536};
	char *data = malloc(sizes[4]);
	for (size_t i = 0; i < sizes[4]; i++)
		data[i] = (char)(i * 29 ^ (i >> 8));
	for (int tier = 0; tier < 2; tier++) {
		for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
			uint8_t sum[32];
			CHECK(st_sha256(data, sizes[i], sum) == 0);
			for (size_t j = 0; j < sizeof chunks / sizeof chunks[0]; j++) {
				st_objw *w = st_objw_begin(s, (st_tier)tier, 0755);
				CHECK(w != NULL);
				if (!w)
					continue;
				for (size_t off = 0; off < sizes[i];) {
					size_t n = sizes[i] - off;
					if (n > chunks[j])
						n = chunks[j];
					CHECK(st_objw_write(w, data + off, n) == 0);
					off += n;
				}
				st_object o;
				CHECK(st_objw_commit(w, &o) == 0);
				CHECK(o.size == (int64_t)sizes[i] && !memcmp(o.sum, sum, 32));
				CHECK(st_store_flush(s, NULL, NULL) == 0);
				char *path = st_store_object_path(s, (st_tier)tier, sum, 0755);
				size_t got_n;
				char *got = slurp(path, &got_n);
				struct stat st;
				CHECK(got && got_n == sizes[i] && !memcmp(got, data, got_n));
				CHECK(stat(path, &st) == 0 && (st.st_mode & 07777) == 0755);
				free(got);
				free(path);
			}
		}
	}
	free(data);
	/* A recovered empty RAM object still persists from memory, not fd -1. */
	uint8_t empty_sum[32];
	CHECK(st_sha256("", 0, empty_sum) == 0);
	char *empty_path = st_store_object_path(s, ST_TIER_DISK, empty_sum, 0755);
	CHECK(unlink(empty_path) == 0);
	st_object empty;
	CHECK(st_store_put_object(s, ST_TIER_RAM, NULL, 0, 0755, &empty) == 0);
	CHECK(!empty.created && empty.size == 0 && !memcmp(empty.sum, empty_sum, 32));
	struct stat empty_st;
	CHECK(stat(empty_path, &empty_st) == 0 && empty_st.st_size == 0 && (empty_st.st_mode & 07777) == 0755);
	free(empty_path);
	CHECK(st_store_close(s) == 0);
	for (int fail_sync = 0; fail_sync < 2; fail_sync++) {
		snprintf(isolated, sizeof isolated, "%s/pipeline-failure-%d", tmp_home, fail_sync);
		setenv("XDG_CACHE_HOME", isolated, 1);
		s = open_store("disk");
		CHECK(s != NULL);
		if (!s)
			continue;
		int bad_source = open(st_store_root(s, ST_TIER_DISK), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
		CHECK(bad_source >= 0);
		CHECK(st_store_put_object_fd(s, ST_TIER_DISK, bad_source, 0644, NULL) < 0);
		CHECK(tmp_entries(s, ST_TIER_DISK) == 0);
		close(bad_source);
		st_batch *b = st_store_batch(s, ST_TIER_DISK);
		CHECK(b != NULL);
		const char *content = fail_sync ? "pipeline sync failure" : "pipeline rename failure";
		st_object o;
		CHECK(st_batch_put(b, content, strlen(content), 0644, &o) == 0);
		CHECK(!st_store_has_object(s, o.sum, o.mode, NULL));
		int objfd = st_store_objects_fd(s, ST_TIER_DISK), saved = -1;
		char shard[512];
		if (fail_sync) {
			saved = dup(objfd);
			int pathfd = open(st_store_root(s, ST_TIER_DISK), O_PATH | O_CLOEXEC);
			CHECK(saved >= 0 && pathfd >= 0);
			CHECK(dup2(pathfd, objfd) == objfd);
			close(pathfd);
		} else {
			char hex[65];
			st_hex(o.sum, 32, hex);
			snprintf(shard, sizeof shard, "%s/objects/%.2s", st_store_root(s, ST_TIER_DISK), hex);
			int fd = open(shard, O_WRONLY | O_CREAT | O_EXCL, 0600);
			CHECK(fd >= 0);
			if (fd >= 0)
				close(fd);
		}
		CHECK(st_batch_commit(b, NULL, NULL) < 0);
		CHECK(strstr(st_errmsg(), fail_sync ? "syncfs " : "rename ") != NULL);
		if (fail_sync) {
			CHECK(dup2(saved, objfd) == objfd);
			close(saved);
		} else {
			unlink(shard);
		}
		CHECK(!st_store_has_object(s, o.sum, o.mode, NULL));
		CHECK(tmp_entries(s, ST_TIER_DISK) == 0);
		CHECK(st_store_close(s) == 0);
	}
	setenv("XDG_CACHE_HOME", cache, 1);
	free(cache);
}

static void put_file(const char *path, const char *content)
{
	FILE *f = fopen(path, "w");
	CHECK(f != NULL);
	if (f) {
		fputs(content, f);
		fclose(f);
	}
}

static bool exists(const char *path)
{
	struct stat st;
	return lstat(path, &st) == 0;
}

/* A fake RAM tier <tmp_run>/sting/<name> with objects/, roots/, a lock
 * and, when disk is not NULL, a `disk` file holding it verbatim. */
static void fake_tier(const char *name, const char *disk)
{
	char p[512];
	static const char *const sub[] = {"", "/objects", "/objects/ab", "/roots", "/tmp", "/trees"};
	for (size_t i = 0; i < sizeof sub / sizeof sub[0]; i++) {
		snprintf(p, sizeof p, "%s/sting/%s%s", tmp_run, name, sub[i]);
		CHECK(mkdir(p, 0700) == 0);
	}
	snprintf(p, sizeof p, "%s/sting/%s/objects/ab/cdef-0644", tmp_run, name);
	put_file(p, "content");
	snprintf(p, sizeof p, "%s/sting/%s/lock", tmp_run, name);
	put_file(p, "");
	if (disk) {
		snprintf(p, sizeof p, "%s/sting/%s/disk", tmp_run, name);
		put_file(p, disk);
	}
}

static bool tier_exists(const char *name)
{
	char p[512];
	snprintf(p, sizeof p, "%s/sting/%s", tmp_run, name);
	return exists(p);
}

/* spec/env.md 2.1: the RAM tier records its disk tier; opening a store
 * removes sibling RAM tiers whose disk tier is gone unless a root of
 * theirs is live or their lock is held. */
static void sweep_tests(void)
{
	char cache_a[256], cache_b[256], want[1100], p[1024];
	snprintf(cache_a, sizeof cache_a, "%s/cache-a", tmp_home);
	snprintf(cache_b, sizeof cache_b, "%s/cache-b", tmp_home);

	/* a real store whose disk tier is deleted afterwards */
	setenv("XDG_CACHE_HOME", cache_b, 1);
	st_store *s = open_store("ram");
	CHECK(s != NULL);
	if (!s)
		return;
	char ram_b[512];
	snprintf(ram_b, sizeof ram_b, "%s", st_store_root(s, ST_TIER_RAM));
	snprintf(p, sizeof p, "%s/disk", ram_b);
	size_t n;
	char *got = slurp(p, &n);
	snprintf(want, sizeof want, "%s/sting/store\n", cache_b);
	CHECK(got && !strcmp(got, want));
	free(got);
	CHECK(st_store_put_object(s, ST_TIER_RAM, "orphan", 6, 0444, NULL) == 0);
	CHECK(st_store_close(s) == 0);
	rm_rf(cache_b);

	/* hand-made siblings */
	char nowhere[512], self_root[512], stat_line[1024];
	snprintf(nowhere, sizeof nowhere, "%s/gone/sting/store\n", tmp_home);
	fake_tier("aaaaaaaaaaaaaaaa", nowhere);              /* disk tier gone: removed */
	fake_tier("bbbbbbbbbbbbbbbb", NULL);                 /* no disk file: removed */
	snprintf(p, sizeof p, "%s/sting/bbbbbbbbbbbbbbbb/trees/ro", tmp_run);
	CHECK(mkdir(p, 0500) == 0);                          /* read-only directory inside */
	fake_tier("cccccccccccccccc", NULL);                 /* live root: kept */
	FILE *f = fopen("/proc/self/stat", "r");
	CHECK(f && fgets(stat_line, sizeof stat_line, f));
	if (f)
		fclose(f);
	char *q = strrchr(stat_line, ')');
	char start[32] = "";
	for (int field = 2; q && field < 22; field++)
		q = strchr(q + 1, ' ');
	if (q)
		sscanf(q + 1, "%31s", start);
	snprintf(self_root, sizeof self_root, "%s/sting/cccccccccccccccc/roots/%d-%s-%064d", tmp_run, (int)getpid(),
		 start, 1);
	put_file(self_root, "");
	fake_tier("dddddddddddddddd", "");                   /* empty disk file, locked: kept */
	snprintf(p, sizeof p, "%s/sting/dddddddddddddddd/lock", tmp_run);
	int lockfd = open(p, O_RDWR | O_CLOEXEC);
	CHECK(lockfd >= 0 && flock(lockfd, LOCK_EX) == 0);
	snprintf(want, sizeof want, "%s\n", tmp_home);
	fake_tier("eeeeeeeeeeeeeeee", want);                 /* disk tier exists: kept */
	fake_tier("ffffffffffffffff", "/no/such/path");      /* no newline: removed */
	fake_tier("2222222222222222", ".\n");                /* relative path: removed */
	snprintf(p, sizeof p, "%s/link-to-home", tmp_home);
	CHECK(symlink(tmp_home, p) == 0);
	snprintf(want, sizeof want, "%s\n", p);
	fake_tier("3333333333333333", want);                 /* symlink to an existing path: kept */
	fake_tier("4444444444444444", NULL);                 /* no roots/ at all: removed */
	snprintf(p, sizeof p, "%s/sting/4444444444444444/roots", tmp_run);
	CHECK(rmdir(p) == 0);
	fake_tier("not-a-ram-tier00", NULL);                 /* other names: kept */
	fake_tier("AAAAAAAAAAAAAAAA", NULL);
	snprintf(p, sizeof p, "%s/sting/0123456789abcdef", tmp_run);
	put_file(p, "a file, not a tier");                   /* not a directory: kept */

	setenv("XDG_CACHE_HOME", cache_a, 1);
	s = open_store("ram");
	CHECK(s != NULL);
	CHECK(!exists(ram_b));
	CHECK(!tier_exists("aaaaaaaaaaaaaaaa"));
	CHECK(!tier_exists("bbbbbbbbbbbbbbbb"));
	CHECK(tier_exists("cccccccccccccccc"));
	CHECK(tier_exists("dddddddddddddddd"));
	CHECK(tier_exists("eeeeeeeeeeeeeeee"));
	CHECK(!tier_exists("ffffffffffffffff"));
	CHECK(!tier_exists("2222222222222222"));
	CHECK(tier_exists("3333333333333333"));
	CHECK(!tier_exists("4444444444444444"));
	CHECK(tier_exists("not-a-ram-tier00"));
	CHECK(tier_exists("AAAAAAAAAAAAAAAA"));
	CHECK(tier_exists("0123456789abcdef"));
	char ram_a[512];
	snprintf(ram_a, sizeof ram_a, "%s", st_store_root(s, ST_TIER_RAM));
	CHECK(st_store_close(s) == 0);

	/* the lock released and the root gone: both are removed next time */
	close(lockfd);
	unlink(self_root);
	/* a tier created before the rule gets its disk file, never a rewrite */
	snprintf(p, sizeof p, "%s/disk", ram_a);
	CHECK(unlink(p) == 0);
	s = open_store("ram");
	CHECK(s != NULL);
	CHECK(!tier_exists("cccccccccccccccc"));
	CHECK(!tier_exists("dddddddddddddddd"));
	CHECK(tier_exists("eeeeeeeeeeeeeeee"));
	got = slurp(p, &n);
	snprintf(want, sizeof want, "%s/sting/store\n", cache_a);
	CHECK(got && !strcmp(got, want));
	free(got);
	CHECK(st_store_close(s) == 0);
	put_file(p, "/kept/as/is\n");
	s = open_store("ram");
	CHECK(s != NULL);
	got = slurp(p, &n);
	CHECK(got && !strcmp(got, "/kept/as/is\n"));
	free(got);
	CHECK(st_store_close(s) == 0);

	/* a disk-only store writes nothing to and removes nothing from RAM */
	fake_tier("1111111111111111", NULL);
	s = open_store("disk");
	CHECK(s != NULL);
	CHECK(tier_exists("1111111111111111"));
	CHECK(st_store_close(s) == 0);
}

/* Runs gc; returns its status, *out its stdout (free()) and err its
 * error text. */
static int run_gc(st_store *s, char **out, char *err, size_t errn)
{
	int rc;
	*out = capture(do_gc, s, NULL, &rc);
	snprintf(err, errn, "%s", rc < 0 ? st_errmsg() : "");
	return rc;
}

/* spec/env.md 2.10: marking is fail-safe. A missing file marks nothing;
 * any other read failure, or a corrupt ref, env object or manifest,
 * aborts gc before anything is deleted with "gc: <path>: <message>". */
static void gc_failsafe_tests(void)
{
	char cache[256], root[512], p[1024], q[1100], want[2048], err[2048];
	snprintf(cache, sizeof cache, "%s/cache-gc", tmp_home);
	setenv("XDG_CACHE_HOME", cache, 1);
	st_store *s = open_store("disk");
	CHECK(s != NULL);
	if (!s)
		return;
	snprintf(root, sizeof root, "%s", st_store_root(s, ST_TIER_DISK));
	st_object keep, junk;
	CHECK(st_store_put_object(s, ST_TIER_DISK, "kept", 4, 0644, &keep) == 0);
	CHECK(st_store_put_object(s, ST_TIER_DISK, "junk", 4, 0644, &junk) == 0);
	st_manifest *tm = st_manifest_new(ST_KIND_TREE);
	st_entry e = {.type = ST_ENT_FILE, .mode = 0644, .size = 4, .path = "k"};
	memcpy(e.sum, keep.sum, 32);
	st_manifest_add(tm, &e);
	char tree[65], layer[65], env[65];
	CHECK(st_store_put_manifest(s, tm, tree) == 0);
	st_manifest *lm = st_manifest_new(ST_KIND_LAYER);
	const char *kf[] = {"commit"}, *bf[] = {tree};
	st_manifest_add_meta(lm, "kind", kf, 1);
	st_manifest_add_meta(lm, "base", bf, 1);
	CHECK(st_store_put_manifest(s, lm, layer) == 0);
	st_env en = {.parent = tree, .layer = layer, .tree = tree}; /* parent: a missing env */
	CHECK(st_store_put_env(s, &en, env) == 0);
	CHECK(st_store_update_ref(s, "default", env, "build", NULL, NULL) == 0);
	st_manifest_free(tm);
	st_manifest_free(lm);
	char *out;

	struct {
		const char *what, *rel, *msg;
		int kind; /* 0 replace content, 1 chmod 000 */
		const char *content;
	} cases[] = {
		{"corrupt ref", "refs/bad", "corrupt ref", 0, "not an id\n"},
		{"corrupt env object", "envs/%s", "corrupt env object", 0, "garbage\n"},
		{"corrupt tree manifest", "trees/%s.manifest", "corrupt manifest", 0, "sting-tree-v1\n"},
		{"layer of the wrong kind", "pkgs/%s", "corrupt manifest", 0, "sting-tree-v1\n\n"},
		{"unreadable env", "envs/%s", "permission denied", 1, NULL},
		{"unreadable log", "refs/default.log", "permission denied", 1, NULL},
		{"unlistable roots/", "roots", "permission denied", 1, NULL},
		{"unlistable refs/", "refs", "permission denied", 1, NULL},
	};
	bool root_user = geteuid() == 0;
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
		if (cases[i].kind == 1 && root_user)
			continue; /* root reads anything */
		const char *id = strstr(cases[i].rel, "envs") ? env : strstr(cases[i].rel, "pkgs") ? layer : tree;
		char rel[256];
		snprintf(rel, sizeof rel, cases[i].rel, id);
		snprintf(p, sizeof p, "%s/%s", root, rel);
		snprintf(q, sizeof q, "%s.saved", p);
		struct stat st;
		bool existed = lstat(p, &st) == 0;
		if (cases[i].kind == 0) {
			if (existed)
				CHECK(rename(p, q) == 0);
			put_file(p, cases[i].content);
		} else {
			CHECK(existed && chmod(p, 0) == 0);
		}
		int rc = run_gc(s, &out, err, sizeof err);
		snprintf(want, sizeof want, "gc: %s: %s", p, cases[i].msg);
		if (rc != -1 || strcmp(err, want) || (out && *out)) {
			fprintf(stderr, "gc %s: rc %d err %s want %s out %s\n", cases[i].what, rc, err, want,
				out ? out : "");
			failures++;
		}
		free(out);
		CHECK(st_store_has_object(s, junk.sum, 0644, NULL)); /* nothing deleted */
		if (cases[i].kind == 0) {
			CHECK(unlink(p) == 0);
			if (existed)
				CHECK(rename(q, p) == 0);
		} else {
			CHECK(chmod(p, S_ISDIR(st.st_mode) ? 0700 : 0644) == 0);
		}
	}
	/* missing files mark nothing: a ref without its file, a missing
	 * parent env; gc then succeeds and sweeps */
	snprintf(p, sizeof p, "%s/refs/gone.log", root);
	put_file(p, "");
	int rc = run_gc(s, &out, err, sizeof err);
	const char *pre = "disk: removed 0 envs, 0 manifests, 0 trees, 1 objects, ";
	if (!(rc == 0 && out && !strncmp(out, pre, strlen(pre)))) {
		fprintf(stderr, "final gc: rc %d err %s out %s\n", rc, err, out ? out : "");
		failures++;
	}
	free(out);
	CHECK(!st_store_has_object(s, junk.sum, 0644, NULL) && st_store_has_object(s, keep.sum, 0644, NULL));
	CHECK(st_store_close(s) == 0);
}

struct usage_inode {
	dev_t dev;
	ino_t ino;
	int64_t blocks;
};

struct usage_reference {
	struct usage_inode *v;
	size_t n, cap;
};

/* Deliberately serial: stat every path, then sort and deduplicate. This
 * does not share the production scan's inode hints, hashes or phases. */
static void reference_usage_at(struct usage_reference *r, int dirfd, const char *name)
{
	struct stat st;
	int rc = fstatat(dirfd, name, &st, AT_SYMLINK_NOFOLLOW);
	CHECK(rc == 0);
	if (rc < 0)
		return;
	if (r->n == r->cap)
		r->v = st_xrealloc(r->v, (r->cap = r->cap ? r->cap * 2 : 128) * sizeof *r->v);
	r->v[r->n++] = (struct usage_inode){st.st_dev, st.st_ino, (int64_t)st.st_blocks * 512};
	if (!S_ISDIR(st.st_mode))
		return;
	int fd = openat(dirfd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	CHECK(fd >= 0);
	if (fd < 0)
		return;
	DIR *d = fdopendir(fd);
	CHECK(d != NULL);
	if (!d) {
		close(fd);
		return;
	}
	struct dirent *de;
	while ((de = readdir(d)))
		if (strcmp(de->d_name, ".") && strcmp(de->d_name, ".."))
			reference_usage_at(r, fd, de->d_name);
	closedir(d);
}

static int usage_inode_cmp(const void *a, const void *b)
{
	const struct usage_inode *x = a, *y = b;
	if (x->dev != y->dev)
		return x->dev < y->dev ? -1 : 1;
	return x->ino < y->ino ? -1 : x->ino > y->ino;
}

static int64_t reference_usage(const char *root)
{
	struct usage_reference r = {0};
	reference_usage_at(&r, AT_FDCWD, root);
	qsort(r.v, r.n, sizeof *r.v, usage_inode_cmp);
	int64_t total = 0;
	for (size_t i = 0; i < r.n; i++)
		if (!i || usage_inode_cmp(&r.v[i - 1], &r.v[i]))
			total += r.v[i].blocks;
	free(r.v);
	return total;
}

static void check_usage(st_store *s)
{
	int64_t used, cap;
	CHECK(st_store_disk_usage(s) == reference_usage(st_store_root(s, ST_TIER_DISK)));
	st_store_ram_usage(s, &used, &cap);
	CHECK(used == reference_usage(st_store_root(s, ST_TIER_RAM)));
	CHECK(cap >= 0);
}

/* Also used after fork: only descriptor/path syscalls, no store locks
 * or allocator state inherited from the write-behind thread. */
static int accounting_write(const char *path, size_t n)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	if (fd < 0)
		return -1;
	char b[4096] = {1};
	while (n) {
		size_t want = n < sizeof b ? n : sizeof b;
		ssize_t written = write(fd, b, want);
		if (written < 0 && errno == EINTR)
			continue;
		if (written <= 0) {
			close(fd);
			return -1;
		}
		n -= (size_t)written;
	}
	return close(fd);
}

static void accounting_mutate(const char *path, const char *alias, const char *replacement, int op)
{
	pid_t pid = fork();
	CHECK(pid >= 0);
	if (pid == 0) {
		int rc;
		if (op == 0)
			rc = accounting_write(path, 8192) || link(path, alias);
		else if (op == 1)
			rc = accounting_write(replacement, 16384) || rename(replacement, path);
		else if (op == 2)
			rc = truncate(path, 0) || unlink(alias);
		else
			rc = unlink(path);
		_exit(rc ? 1 : 0);
	}
	if (pid > 0) {
		int status = 0;
		pid_t waited;
		do {
			waited = waitpid(pid, &status, 0);
		} while (waited < 0 && errno == EINTR);
		CHECK(waited == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
	}
}

/* Accounting includes metadata/tmp/roots and uses allocated blocks,
 * not logical length. Object aliases and tree-only aliases are counted
 * once; independent copies with identical bytes are counted separately. */
static void accounting_tests(void)
{
	char cache[256], p[1024], q[1024], source[1024];
	snprintf(cache, sizeof cache, "%s/cache-accounting", tmp_home);
	setenv("XDG_CACHE_HOME", cache, 1);
	st_store *s = open_store("ram");
	CHECK(s && st_store_has_ram(s));
	if (!s)
		return;
	if (!st_store_has_ram(s)) {
		CHECK(st_store_close(s) == 0);
		return;
	}
	for (int t = 0; t < 2; t++) {
		const char *root = st_store_root(s, (st_tier)t);
		for (int i = 0; i < 8; i++) {
			snprintf(p, sizeof p, "%s/objects/%02x", root, i);
			CHECK(mkdir(p, 0700) == 0);
			snprintf(p, sizeof p, "%s/trees/scan-%d", root, i);
			CHECK(mkdir(p, 0700) == 0);
			snprintf(p, sizeof p, "%s/trees/scan-%d/copy", root, i);
			CHECK(accounting_write(p, 1) == 0);
		}
		/* Enough distinct inodes to grow the accounting hash tables. */
		for (int i = 0; i < 2560; i++) {
			snprintf(source, sizeof source, "%s/objects/%02x/object-%d", root, i % 8, i);
			CHECK(accounting_write(source, 1) == 0);
			snprintf(p, sizeof p, "%s/trees/scan-%d/object-%d", root, i % 8, i);
			CHECK(link(source, p) == 0);
			if (i < 8)
				for (int j = 0; j < 8; j++) {
					snprintf(p, sizeof p, "%s/trees/scan-%d/shared-object-%d", root, j, i);
					CHECK(link(source, p) == 0);
				}
		}
		snprintf(source, sizeof source, "%s/trees/scan-0/tree-only", root);
		CHECK(accounting_write(source, 4096) == 0);
		for (int i = 1; i < 8; i++) {
			snprintf(p, sizeof p, "%s/trees/scan-%d/tree-only", root, i);
			CHECK(link(source, p) == 0);
		}
		snprintf(source, sizeof source, "%s/tmp/pending", root);
		CHECK(accounting_write(source, 12288) == 0);
		snprintf(p, sizeof p, "%s/roots/pending-alias", root);
		CHECK(link(source, p) == 0);
		snprintf(p, sizeof p, "%s/tmp/empty", root);
		CHECK(accounting_write(p, 0) == 0);
		snprintf(p, sizeof p, "%s/tmp/sparse", root);
		CHECK(accounting_write(p, 0) == 0);
		int fd = open(p, O_WRONLY | O_CLOEXEC);
		CHECK(fd >= 0);
		if (fd >= 0) {
			CHECK(ftruncate(fd, 1 << 20) == 0);
			CHECK(pwrite(fd, "x", 1, (1 << 20) - 1) == 1);
			CHECK(close(fd) == 0);
		}
		snprintf(p, sizeof p, "%s/tmp/not-followed", root);
		CHECK(symlink(tmp_home, p) == 0);
		char target[600];
		memset(target, 'x', sizeof target - 1);
		target[sizeof target - 1] = 0;
		snprintf(p, sizeof p, "%s/tmp/long-symlink", root);
		CHECK(symlink(target, p) == 0);
	}
	check_usage(s);
	/* A different process publishes/replaces files, retains an old inode
	 * through a tree alias, truncates it and removes the last links. */
	for (int t = 0; t < 2; t++) {
		const char *root = st_store_root(s, (st_tier)t);
		snprintf(p, sizeof p, "%s/tmp/external", root);
		snprintf(q, sizeof q, "%s/trees/scan-0/external-alias", root);
		snprintf(source, sizeof source, "%s/tmp/replacement", root);
		for (int op = 0; op < 4; op++) {
			accounting_mutate(p, q, source, op);
			check_usage(s);
		}
	}
	int64_t used, cap;
	st_store_ram_usage(s, &used, &cap);
	st_store_opts opts = {.store = "ram", .ram_store_max_bytes = used + 4096, .keep = 1, .index_ttl = 3600};
	CHECK(st_store_close(s) == 0);
	s = st_store_open(&opts, stderr);
	CHECK(s != NULL);
	if (!s)
		return;
	bool fits = false;
	CHECK(st_store_make_room(s, 4096, &fits) == 0 && fits);
	const char *root = st_store_root(s, ST_TIER_RAM);
	snprintf(p, sizeof p, "%s/tmp/external", root);
	snprintf(q, sizeof q, "%s/trees/scan-0/external-alias", root);
	snprintf(source, sizeof source, "%s/tmp/replacement", root);
	accounting_mutate(p, q, source, 0);
	CHECK(st_store_make_room(s, 4096, &fits) == 0 && !fits);
	check_usage(s);
	accounting_mutate(p, q, source, 1);
	CHECK(st_store_make_room(s, 4096, &fits) == 0 && !fits);
	check_usage(s);
	accounting_mutate(p, q, source, 2);
	CHECK(st_store_make_room(s, 4096, &fits) == 0 && fits);
	accounting_mutate(p, q, source, 3);
	check_usage(s);

	/* Eviction frees a copy plus an object's last RAM links. The next
	 * admission must scan again; the durable disk object is retained. */
	st_object object;
	CHECK(st_store_put_object(s, ST_TIER_RAM, "accounting-eviction", 19, 0644, &object) == 0);
	CHECK(st_store_flush(s, NULL, NULL) == 0);
	char id[65];
	memset(id, 'a', sizeof id - 1);
	id[sizeof id - 1] = 0;
	char *tree = st_store_tree_path(s, ST_TIER_RAM, id);
	CHECK(mkdir(tree, 0700) == 0);
	char *op = st_store_object_path(s, ST_TIER_RAM, object.sum, object.mode);
	snprintf(p, sizeof p, "%s/object", tree);
	CHECK(link(op, p) == 0);
	snprintf(p, sizeof p, "%s/copy", tree);
	CHECK(accounting_write(p, 8192) == 0);
	CHECK(st_store_make_room(s, 4096, &fits) == 0 && fits);
	CHECK(!exists(tree) && !exists(op));
	free(tree);
	free(op);
	op = st_store_object_path(s, ST_TIER_DISK, object.sum, object.mode);
	CHECK(exists(op));
	free(op);
	check_usage(s);
	CHECK(st_store_close(s) == 0);
}

static void store_tests(void)
{
	snprintf(tmp_home, sizeof tmp_home, "/tmp/sting-store-test-XXXXXX");
	snprintf(tmp_run, sizeof tmp_run, "/dev/shm/sting-store-test-XXXXXX");
	CHECK(mkdtemp(tmp_home) != NULL);
	CHECK(mkdtemp(tmp_run) != NULL);
	setenv("HOME", tmp_home, 1);
	char cache[128];
	snprintf(cache, sizeof cache, "%s/cache", tmp_home);
	setenv("XDG_CACHE_HOME", cache, 1);
	setenv("XDG_RUNTIME_DIR", tmp_run, 1);

	st_buf d = {0};
	CHECK(st_store_disk_dir(&d) == 0);
	char want[256];
	snprintf(want, sizeof want, "%s/cache/sting/store", tmp_home);
	CHECK(!strcmp(d.p, want));
	st_store *s = open_store("ram");
	CHECK(s != NULL);
	if (!s)
		return;
	CHECK(st_store_has_ram(s));
	char name[17];
	st_ram_name(d.p, name);
	char ramdir[256];
	snprintf(ramdir, sizeof ramdir, "%s/sting/%s", tmp_run, name);
	CHECK(!strcmp(st_store_root(s, ST_TIER_RAM), ramdir));

	/* objects */
	st_object o1, o2, o3, o4;
	CHECK(st_store_put_object(s, ST_TIER_RAM, "hello", 5, 0644, &o1) == 0 && o1.created && o1.size == 5);
	CHECK(st_store_put_object(s, ST_TIER_RAM, "hello", 5, 0644, &o2) == 0 && !o2.created);
	size_t big = 300000;
	char *bigbuf = malloc(big);
	for (size_t i = 0; i < big; i++)
		bigbuf[i] = (char)(i * 7);
	st_objw *w = st_objw_begin(s, ST_TIER_RAM, 0755);
	CHECK(w != NULL);
	for (size_t off = 0; off < big; off += 1000)
		CHECK(st_objw_write(w, bigbuf + off, 1000) == 0);
	CHECK(st_objw_commit(w, &o3) == 0 && o3.created && o3.size == (int64_t)big);
	uint8_t sum[32];
	CHECK(st_sha256(bigbuf, big, sum) == 0 && !memcmp(sum, o3.sum, 32));
	free(bigbuf);
	CHECK(st_store_put_object(s, ST_TIER_RAM, "setuid", 6, 04111, &o4) == 0 && o4.created);
	int objects = 0;
	int64_t bytes = 0;
	CHECK(st_store_flush(s, &objects, &bytes) == 0);
	CHECK(objects == 3 && bytes == (int64_t)(5 + big + 6));
	char *p = st_store_object_path(s, ST_TIER_DISK, o4.sum, 04111);
	struct stat st;
	CHECK(stat(p, &st) == 0 && (st.st_mode & 07777) == 04111);
	free(p);

	/* manifests, env, refs */
	st_manifest *tm = st_manifest_new(ST_KIND_TREE);
	st_entry e = {.type = ST_ENT_DIR, .mode = 0755, .path = "bin"};
	st_manifest_add(tm, &e);
	e = (st_entry){.type = ST_ENT_FILE, .mode = 0644, .size = 5, .path = "bin/hello"};
	memcpy(e.sum, o1.sum, 32);
	st_manifest_add(tm, &e);
	e = (st_entry){.type = ST_ENT_FILE, .mode = 0755, .size = (int64_t)big, .path = "bin/big"};
	memcpy(e.sum, o3.sum, 32);
	st_manifest_add(tm, &e);
	e = (st_entry){.type = ST_ENT_FILE, .mode = 04111, .size = 6, .path = "bin/su"};
	memcpy(e.sum, o4.sum, 32);
	st_manifest_add(tm, &e);
	e = (st_entry){.type = ST_ENT_SYMLINK, .mode = 0777, .path = "bin/sh", .target = "hello"};
	st_manifest_add(tm, &e);
	e = (st_entry){.type = ST_ENT_DIR, .mode = 0555, .path = "ro"};
	st_manifest_add(tm, &e);
	e = (st_entry){.type = ST_ENT_DIR, .mode = 0700, .path = "ro/x y"};
	st_manifest_add(tm, &e);
	char tree[65], layer[65], envid[65], envid2[65];
	CHECK(st_store_put_manifest(s, tm, tree) == 0);
	st_manifest *lm = st_manifest_new(ST_KIND_LAYER);
	const char *kf[] = {"scripts"}, *bf[] = {tree};
	st_manifest_add_meta(lm, "kind", kf, 1);
	st_manifest_add_meta(lm, "base", bf, 1);
	CHECK(st_store_put_manifest(s, lm, layer) == 0);
	st_env_repo repo = {"-", "v2", "https://example.org/main"};
	const char *world[] = {"bash"};
	st_env env = {.arch = "x86_64",
		      .alpine = "v3.24",
		      .mirror = "https://example.org",
		      .repos = &repo,
		      .n_repos = 1,
		      .world = world,
		      .n_world = 1,
		      .scripts = true,
		      .layer = layer,
		      .tree = tree};
	CHECK(st_store_put_env(s, &env, envid) == 0);
	char bk[65], keyname[80], got[65];
	st_env_build_key(&env, bk);
	snprintf(keyname, sizeof keyname, "build-%s", bk);
	CHECK(st_store_key(s, keyname, got) == 0);
	CHECK(st_store_set_key(s, keyname, envid) == 0);
	CHECK(st_store_key(s, keyname, got) == 1 && !strcmp(got, envid));
	snprintf(keyname, sizeof keyname, "resolve-%s", tree);
	CHECK(st_store_set_key(s, keyname, bk) == 0);
	CHECK(st_store_key(s, keyname, got) == 1 && !strcmp(got, bk));
	CHECK(st_store_key(s, "bogus-1", got) < 0);

	int gen = 0;
	bool changed = false;
	CHECK(st_store_update_ref(s, "default", envid, "build", &gen, &changed) == 0 && gen == 1 && changed);
	CHECK(st_store_update_ref(s, "default", envid, "build", &gen, &changed) == 0 && gen == 1 && !changed);
	st_env env2 = {.parent = envid, .layer = layer, .tree = tree};
	CHECK(st_store_put_env(s, &env2, envid2) == 0);
	CHECK(st_store_update_ref(s, "default", envid2, "commit a1", &gen, &changed) == 0 && gen == 2 && changed);
	char rid[65];
	CHECK(st_store_resolve(s, NULL, rid) == 0 && !strcmp(rid, envid2));
	char prefix[9];
	memcpy(prefix, envid, 8);
	prefix[8] = 0;
	CHECK(st_store_resolve(s, prefix, rid) == 0 && !strcmp(rid, envid));
	CHECK(st_store_resolve(s, "nope", rid) < 0 && !strcmp(st_errmsg(), "no environment named \"nope\""));
	CHECK(st_store_rollback(s, "default", &gen, rid) == 0 && gen == 1 && !strcmp(rid, envid));
	CHECK(st_store_rollback(s, "default", &gen, rid) < 0 &&
	      !strcmp(st_errmsg(), "default has no generation before 1"));
	st_generation g;
	CHECK(st_store_current(s, "default", &g) == 1 && g.n == 1 && !strcmp(g.env_id, envid));
	char **refs;
	size_t nrefs;
	CHECK(st_store_refs(s, &refs, &nrefs) == 0 && nrefs == 1 && !strcmp(refs[0], "default"));
	st_store_strv_free(refs, nrefs);

	/* load: materialized in RAM */
	st_use *u = st_store_load(s, envid);
	CHECK(u != NULL);
	if (u) {
		CHECK(u->tier == ST_TIER_RAM);
		char f[1024];
		snprintf(f, sizeof f, "%s/bin/hello", u->path);
		struct stat fs, os;
		char *op = st_store_object_path(s, ST_TIER_RAM, o1.sum, 0644);
		CHECK(stat(f, &fs) == 0 && stat(op, &os) == 0 && fs.st_ino == os.st_ino);
		snprintf(f, sizeof f, "%s/ro", u->path);
		CHECK(stat(f, &fs) == 0 && (fs.st_mode & 07777) == 0555);
		free(op);
	}

	/* verify: clean, then a tampered object */
	int problems = -1, rc;
	char *out = capture(do_verify, s, &problems, &rc);
	CHECK(rc == 0 && problems == 0);
	CHECK(strstr(out, "checked 6 objects, 4 manifests, 1 trees: 0 problems\n") != NULL);
	if (problems)
		fputs(out, stderr);
	free(out);
	p = st_store_object_path(s, ST_TIER_DISK, o1.sum, 0644);
	chmod(p, 0600);
	FILE *tf = fopen(p, "w");
	fputs("HELLO", tf);
	fclose(tf);
	out = capture(do_verify, s, &problems, &rc);
	CHECK(problems == 1);
	char line[256];
	char hex[65];
	st_hex(o1.sum, 32, hex);
	snprintf(line, sizeof line, "disk: objects/%.2s/%s-0644: content does not match its id\n", hex, hex + 2);
	CHECK(out && !strncmp(out, line, strlen(line)));
	free(out);
	unlink(p);
	free(p);

	/* gc: the RAM tree is held by u; unreferenced objects go */
	st_object junk;
	CHECK(st_store_put_object(s, ST_TIER_RAM, "junk", 4, 0644, &junk) == 0);
	CHECK(st_store_flush(s, NULL, NULL) == 0);
	out = capture(do_gc, s, NULL, &rc);
	CHECK(rc == 0 && out && strstr(out, "disk: removed 0 envs, 0 manifests, 0 trees, 1 objects, ") == out);
	CHECK(out && strstr(out, "\nram: removed 0 envs, 0 manifests, 0 trees, 1 objects, "));
	free(out);
	CHECK(!st_store_has_object(s, junk.sum, 0644, NULL));
	st_use_release(u);

	/* a result tree held by a tree root survives gc while held */
	{
		st_use *tu = st_store_load_tree(s, tree, envid);
		CHECK(tu && tu->tier == ST_TIER_RAM && !strcmp(tu->tree_id, tree));
		if (tu) {
			struct stat rs;
			CHECK(tu->root && strstr(tu->root, "-tree-") && stat(tu->root, &rs) == 0);
		}
		st_use_release(tu);
	}
	CHECK(st_store_disk_usage(s) > 0);
	int64_t used, cap;
	st_store_ram_usage(s, &used, &cap);
	CHECK(used > 0 && cap > used);

	/* rollback to an env that is gone */
	{
		char logp[512], line2[200];
		snprintf(logp, sizeof logp, "%s/refs/x.log", st_store_root(s, ST_TIER_DISK));
		FILE *lf = fopen(logp, "w");
		fprintf(lf, "1 %064d 1 build\n2 %s 2 build\n", 0, envid);
		fclose(lf);
		snprintf(logp, sizeof logp, "%s/refs/x", st_store_root(s, ST_TIER_DISK));
		lf = fopen(logp, "w");
		fprintf(lf, "%s\n", envid);
		fclose(lf);
		CHECK(st_store_rollback(s, "x", &gen, rid) < 0);
		snprintf(line2, sizeof line2, "env %064d is missing", 0);
		CHECK(!strcmp(st_errmsg(), line2));
	}
	CHECK(st_store_close(s) == 0);

	/* the disk-only store materializes from disk objects (the deleted
	 * object comes back from the RAM tier through load) */
	s = open_store("disk");
	CHECK(s && !st_store_has_ram(s));
	if (s) {
		st_use *du = st_store_load(s, envid2);
		CHECK(du == NULL); /* bin/hello's disk object was deleted, no source */
		CHECK(strstr(st_errmsg(), "is missing (needed by env ") != NULL);
		st_use_release(du);
		CHECK(st_store_close(s) == 0);
	}
	st_manifest_free(tm);
	st_manifest_free(lm);
	st_buf_free(&d);
	snprintf(cache, sizeof cache, "%s/cache2", tmp_home);
	setenv("XDG_CACHE_HOME", cache, 1);
	batch_tests();
	pipeline_tests();
	sweep_tests();
	gc_failsafe_tests();
	accounting_tests();
	rm_rf(tmp_home);
	rm_rf(tmp_run);
}

static void farm_top_level_directories(void)
{
	char root[] = "/tmp/sting-farm-dirs-XXXXXX";
	CHECK(mkdtemp(root));
	st_entry entries[] = {
		{.type = ST_ENT_DIR, .mode = 0751, .path = "nix"},
		{.type = ST_ENT_DIR, .mode = 0710, .path = "nix/store"},
		{.type = ST_ENT_SYMLINK, .mode = 0777, .path = "nix/current", .target = "store"},
	};
	st_manifest m = {.kind = ST_KIND_TREE, .ent = entries, .n_ent = ST_ARRAY_LEN(entries)};
	CHECK(st_farm(&m, -1, root) == 0);
	for (size_t i = 0; i < 2; i++) {
		char path[128];
		snprintf(path, sizeof path, "%s/%s", root, entries[i].path);
		struct stat st = {0};
		CHECK(stat(path, &st) == 0);
		CHECK(S_ISDIR(st.st_mode) && (st.st_mode & 0777) == entries[i].mode);
	}
	char path[128], target[32];
	snprintf(path, sizeof path, "%s/nix/current", root);
	ssize_t n = readlink(path, target, sizeof target);
	CHECK(n == 5 && !memcmp(target, "store", 5));
	rm_rf(root);
}

int main(void)
{
	tsv("esc.tsv", esc_row);
	tsv("fmtsize.tsv", fmtsize_row);
	tsv("duration.tsv", duration_row);
	tsv("refnames.tsv", refname_row);
	tsv("ramname.tsv", ramname_row);
	vec_manifests();
	vec_apply();
	vec_env();
	text_rules();
	farm_top_level_directories();
	store_tests();
	if (failures) {
		fprintf(stderr, "test_store: %d failures\n", failures);
		return 1;
	}
	puts("test_store: ok");
	return 0;
}
