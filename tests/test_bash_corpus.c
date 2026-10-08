/* test_bash_corpus - the C bash parser against Go's mvdan.cc/sh records.
 *
 * Each line of spec/vectors/bash/{core,corpus}.jsonl is the record Go's
 * `sting ast --recover` writes plus a leading "src"/"src_base64" key
 * (spec/vectors/bash/README.md). We rebuild every record from the source
 * and require byte equality. core.jsonl must pass 100%; corpus.jsonl too.
 * Extra jsonl files may be given as arguments. Run from the worktree root.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "sting/bash.h"
#include "sting/json.h"

static char *slurp(const char *path, size_t *n)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	st_buf b = {0};
	char chunk[65536];
	size_t got;
	while ((got = fread(chunk, 1, sizeof chunk, f)) > 0)
		st_buf_put(&b, chunk, got);
	fclose(f);
	*n = b.n;
	return b.p ? b.p : st_xcalloc(1, 1);
}

static int b64val(int c)
{
	if (c >= 'A' && c <= 'Z')
		return c - 'A';
	if (c >= 'a' && c <= 'z')
		return c - 'a' + 26;
	if (c >= '0' && c <= '9')
		return c - '0' + 52;
	if (c == '+')
		return 62;
	if (c == '/')
		return 63;
	return -1;
}

static void b64dec(st_buf *out, const char *s)
{
	unsigned acc = 0;
	int bits = 0;
	for (; *s && *s != '='; s++) {
		int v = b64val((unsigned char)*s);
		if (v < 0)
			continue;
		acc = (acc << 6) | (unsigned)v;
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			st_buf_putc(out, (char)((acc >> bits) & 0xFF));
		}
	}
}

typedef struct {
	size_t total, pass;
	double bytes, secs, parse_secs;
} result;

static result run_file(const char *path, int show)
{
	result r = {0};
	size_t n;
	char *text = slurp(path, &n);
	if (!text) {
		fprintf(stderr, "cannot read %s\n", path);
		exit(1);
	}
	int shown = 0;
	char *line = text;
	while (line < text + n) {
		char *nl = memchr(line, '\n', (size_t)(text + n - line));
		size_t ln = nl ? (size_t)(nl - line) : (size_t)(text + n - line);
		if (ln == 0)
			goto next;
		st_arena *a = st_arena_new(1 << 14);
		st_json *rec = st_json_parse_opts(a, line, ln, 4096, ln + 1);
		if (!rec) {
			fprintf(stderr, "%s: bad json line\n", path);
			exit(1);
		}
		st_buf src = {0};
		const char *s = st_json_get_str(rec, "src");
		const char *s64 = st_json_get_str(rec, "src_base64");
		st_json *sv = st_json_get(rec, "src");
		if (sv && s) {
			/* JSON strings may hold NUL bytes; take the decoded length */
			st_buf_put(&src, s, sv->n);
		} else if (s64) {
			b64dec(&src, s64);
		}
		st_buf got = {0};
		if (s64) {
			st_buf_puts(&got, "{\"src_base64\":");
			st_json_put_str(&got, s64, strlen(s64));
		} else {
			st_buf_puts(&got, "{\"src\":");
			st_json_put_str(&got, src.p ? src.p : "", src.n);
		}
		st_buf_putc(&got, ',');
		struct timespec t0, t1;
		{
			/* parse only: one plain parse, as the classifier does */
			st_arena *pa = st_arena_new(1 << 16);
			st_bash_opts po = {.keep_comments = true};
			st_bash_err pe;
			clock_gettime(CLOCK_MONOTONIC, &t0);
			st_bash_parse(pa, src.p ? src.p : "", src.n, &po, &pe);
			clock_gettime(CLOCK_MONOTONIC, &t1);
			st_arena_free(pa);
			r.parse_secs += (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
		}
		clock_gettime(CLOCK_MONOTONIC, &t0);
		st_bash_record(&got, src.p ? src.p : "", src.n, true);
		clock_gettime(CLOCK_MONOTONIC, &t1);
		st_buf_putc(&got, '}');
		r.secs += (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
		r.bytes += (double)src.n;
		r.total++;
		if (got.n == ln && !memcmp(got.p, line, ln)) {
			r.pass++;
		} else if (shown < show) {
			size_t i = 0;
			while (i < ln && i < got.n && got.p[i] == line[i])
				i++;
			size_t from = i > 80 ? i - 80 : 0;
			fprintf(stderr, "MISMATCH %s rec %zu at byte %zu\n  want: %.*s\n  got:  %.*s\n", path, r.total, i,
				(int)((ln - from) < 240 ? ln - from : 240), line + from,
				(int)((got.n - from) < 240 ? got.n - from : 240), got.p + from);
			shown++;
		}
		st_buf_free(&got);
		st_buf_free(&src);
		st_arena_free(a);
	next:
		if (!nl)
			break;
		line = nl + 1;
	}
	free(text);
	return r;
}

static const char *find_vec(const char *name, char *buf, size_t cap)
{
	static const char *dirs[] = {"spec/vectors/bash", "../go/spec/vectors/bash"};
	for (size_t i = 0; i < ST_ARRAY_LEN(dirs); i++) {
		snprintf(buf, cap, "%s/%s", dirs[i], name);
		FILE *f = fopen(buf, "rb");
		if (f) {
			fclose(f);
			return buf;
		}
	}
	return NULL;
}

int main(int argc, char **argv)
{
	int fail = 0;
	const char *show_env = getenv("STING_SHOW");
	int show = show_env ? atoi(show_env) : 5;
	char p1[256], p2[256];
	const char *core = find_vec("core.jsonl", p1, sizeof p1);
	const char *corpus = find_vec("corpus.jsonl", p2, sizeof p2);
	const char *files[64];
	int nf = 0;
	if (core)
		files[nf++] = core;
	if (corpus)
		files[nf++] = corpus;
	for (int i = 1; i < argc && nf < 64; i++)
		files[nf++] = argv[i];
	if (!core) {
		fprintf(stderr, "test_bash_corpus: spec/vectors/bash/core.jsonl not found\n");
		return 1;
	}
	for (int i = 0; i < nf; i++) {
		result r = run_file(files[i], show);
		printf("%s: %zu/%zu byte-identical (%.2f%%); parse %.1f MB/s, record (parse+recover+json) %.1f MB/s over %.0f bytes\n",
		       files[i], r.pass, r.total, r.total ? 100.0 * (double)r.pass / (double)r.total : 0.0,
		       r.parse_secs > 0 ? r.bytes / r.parse_secs / 1e6 : 0.0, r.secs > 0 ? r.bytes / r.secs / 1e6 : 0.0,
		       r.bytes);
		if (r.pass != r.total)
			fail = 1;
	}
	return fail;
}
