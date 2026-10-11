/* test_apk.c - apk-tools port (spec/env.md 3.5): every line of the pinned
 * AT/test/unit/version.data, version comparison, dependency parsing and
 * printing, index records and headers, and small solver runs (install
 * order, pinning, missing tags, error analysis). The apk-tools clone lives
 * in the main checkout's reference/ram-env/repos (STING_RAM_ENV_REPOS
 * overrides); a missing file fails the test. */
#include "sting/apk.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures;
#define CHECK(c)                                                                          \
	do {                                                                              \
		if (!(c)) {                                                               \
			fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); \
			failures++;                                                       \
		}                                                                         \
	} while (0)

#define REPOS_DEFAULT "../../reference/ram-env/repos"

static const char *repos(void)
{
	const char *r = getenv("STING_RAM_ENV_REPOS");
	return r && *r ? r : REPOS_DEFAULT;
}

static void isolate_env(void)
{
	char tmpl[] = "/tmp/sting-test-apk-XXXXXX";
	char *d = mkdtemp(tmpl);
	if (!d) {
		perror("mkdtemp");
		exit(1);
	}
	setenv("XDG_RUNTIME_DIR", d, 1);
	setenv("XDG_CACHE_HOME", d, 1);
	setenv("HOME", d, 1);
	rmdir(d);
}

static void test_version_data(void)
{
	char path[1024];
	snprintf(path, sizeof path, "%s/alpine__apk-tools/test/unit/version.data", repos());
	FILE *f = fopen(path, "r");
	CHECK(f != NULL);
	if (!f)
		return;
	char line[4096];
	int n = 0;
	while (fgets(line, sizeof line, f)) {
		size_t len = strlen(line), tl;
		if (len && line[len - 1] == '\n')
			len--;
		bool ok = st_apk_version_test_line(line, len, &tl);
		if (!ok)
			fprintf(stderr, "version.data: FAIL: %.*s\n", (int)tl, line);
		CHECK(ok);
		n++;
	}
	fclose(f);
	CHECK(n > 100);
}

static void test_version(void)
{
	CHECK(st_apk_version_compare("1.0", "1.0") == ST_APK_VERSION_EQUAL);
	CHECK(st_apk_version_compare("1.0", "1.1") == ST_APK_VERSION_LESS);
	CHECK(st_apk_version_compare("1.0_rc1", "1.0") == ST_APK_VERSION_LESS);
	CHECK(st_apk_version_compare("1.0_p1", "1.0") == ST_APK_VERSION_GREATER);
	CHECK(st_apk_version_compare("1.0-r1", "1.0-r0") == ST_APK_VERSION_GREATER);
	CHECK(st_apk_version_compare("1.01", "1.1") == ST_APK_VERSION_LESS);
	CHECK(st_apk_version_validate("1.2.3_alpha4-r5"));
	CHECK(!st_apk_version_validate("1.2_foo"));
	CHECK(!st_apk_version_validate(""));
	CHECK(st_apk_version_match("2.4.1", ST_APK_VERSION_EQUAL | ST_APK_VERSION_FUZZY, "2.4"));
	CHECK(!st_apk_version_match("2.5", ST_APK_VERSION_EQUAL | ST_APK_VERSION_FUZZY, "2.4"));
	CHECK(!strcmp(st_apk_version_op_string(ST_APK_VERSION_GREATER | ST_APK_VERSION_EQUAL), ">="));
	size_t tl;
	CHECK(st_apk_version_test_line("1.0 < 2.0  # comment", 20, &tl) && tl == 9);
	CHECK(!st_apk_version_test_line("2.0 < 1.0", 9, &tl));
	CHECK(st_apk_version_test_line("!1.x", 4, &tl));
}

static void test_parse_dep(void)
{
	st_apk_db *db = st_apk_db_new("x86_64");
	struct {
		const char *spec;
		bool ok;
		const char *name;
		int op;
		const char *version, *tag;
	} cases[] = {
		{"a", true, "a", ST_APK_DEPMASK_ANY, "", ""},
		{"!b", true, "b", ST_APK_DEPMASK_ANY | ST_APK_VERSION_CONFLICT, "", ""},
		{"a>=2.1", true, "a", ST_APK_VERSION_GREATER | ST_APK_VERSION_EQUAL, "2.1", ""},
		{"a~2.4", true, "a", ST_APK_VERSION_EQUAL | ST_APK_VERSION_FUZZY, "2.4", ""},
		{"a@testing", true, "a", ST_APK_DEPMASK_ANY, "", "@testing"},
		{"c@testing>=3", true, "c", ST_APK_VERSION_GREATER | ST_APK_VERSION_EQUAL, "3", "@testing"},
		{"so:libc.musl-x86_64.so.1", true, "so:libc.musl-x86_64.so.1", ST_APK_DEPMASK_ANY, "", ""},
		{"foo=", false, NULL, 0, NULL, NULL},
		{"foo==", false, NULL, 0, NULL, NULL},
		{"foo=invalid", false, NULL, 0, NULL, NULL},
		{"a b", false, NULL, 0, NULL, NULL},
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
		st_apk_dep dep;
		bool ok = st_apk_db_parse_dep(db, cases[i].spec, true, &dep);
		CHECK(ok == cases[i].ok);
		if (!ok || !cases[i].ok)
			continue;
		CHECK(!strcmp(st_apk_name_str(dep.name), cases[i].name));
		CHECK(dep.op == cases[i].op);
		CHECK(!strcmp(dep.version, cases[i].version));
		CHECK(!strcmp(st_apk_db_tag_name(db, dep.repository_tag), cases[i].tag));
		st_buf b = {0};
		st_apk_push_dep(db, &dep, &b);
		CHECK(!strcmp(b.p, cases[i].spec));
		st_buf_free(&b);
	}
	st_apk_dep dep;
	CHECK(!st_apk_db_parse_dep(db, "samever@testing=10", false, &dep));
	CHECK(st_apk_parse_world_dep("a@tag>1") == ST_APK_OK);
	CHECK(st_apk_parse_world_dep("a=x") == ST_APK_EDEPFORMAT);
	CHECK(st_apk_parse_world_dep("") == ST_APK_EDEPFORMAT);

	st_apk_dep *deps;
	size_t n;
	const char *s = "a b>1  !c\nd<=2";
	CHECK(st_apk_db_parse_deps(db, s, strlen(s), &deps, &n) == ST_APK_OK && n == 4);
	st_buf b = {0};
	st_apk_push_deps(NULL, deps, n, &b);
	CHECK(!strcmp(b.p, "a b>1 !c d<=2"));
	st_buf_free(&b);
	s = "a b=bad";
	CHECK(st_apk_db_parse_deps(db, s, strlen(s), &deps, &n) == ST_APK_EPKGVERSION && n == 2 && deps[1].broken);
	st_apk_db_free(db);
}

static void test_record(void)
{
	const char *lines[] = {"C:Q1EyN5AdpAOBJWKMR89pp/C66o+OE=", "P:a", "V:1", "A:x86_64", "S:1",
			       "I:2", "T:desc", "D:b so:c.so", "p:cmd:a=1", "k:10"};
	size_t nl = sizeof lines / sizeof lines[0];
	st_apk_pkg *p = st_apk_parse_record(lines, nl);
	CHECK(p != NULL);
	if (!p)
		return;
	size_t nd;
	st_apk_pkg_depends(p, &nd);
	CHECK(!strcmp(st_apk_pkg_name_str(p), "a") && !strcmp(st_apk_pkg_version(p), "1"));
	CHECK(nd == 2 && st_apk_pkg_provider_priority(p) == 10);
	CHECK(st_apk_pkg_record_count(p) == nl);
	size_t i = 0;
	for (const char *l = st_apk_pkg_record_next(p, NULL); l; l = st_apk_pkg_record_next(p, l), i++)
		CHECK(i < nl && !strcmp(l, lines[i]));
	CHECK(i == nl);
	CHECK(!strcmp(st_apk_pkg_identity_text(p), "Q1EyN5AdpAOBJWKMR89pp/C66o+OE="));
	st_buf b = {0};
	st_apk_index_header(p, &b);
	CHECK(!strcmp(b.p, "C:Q1EyN5AdpAOBJWKMR89pp/C66o+OE=\nP:a\nV:1\nA:x86_64\nS:1\nI:2\nT:desc\nU:\nL:\nk:10\n"
			   "D:b so:c.so\np:cmd:a=1\n"));
	st_buf_free(&b);
	st_apk_record_free(p);
	const char *bad[] = {"P:a", "V:1"};
	CHECK(st_apk_parse_record(bad, 2) == NULL);
}

static const char index_main[] = "C:Q1AAAAAAAAAAAAAAAAAAAAAAAAAAA=\nP:app\nV:1.0-r0\nA:x86_64\nS:10\nI:100\nD:lib so:libx.so\n\n"
				 "C:Q1AQAAAAAAAAAAAAAAAAAAAAAAAAA=\nP:lib\nV:2.0-r0\nA:x86_64\nS:20\nI:200\np:so:libx.so=2\n\n"
				 "C:Q1AgAAAAAAAAAAAAAAAAAAAAAAAAA=\nP:other\nV:1-r0\nA:x86_64\nS:1\nI:1\n\n";
static const char index_edge[] = "C:Q1AwAAAAAAAAAAAAAAAAAAAAAAAAA=\nP:lib\nV:3.0-r0\nA:x86_64\nS:30\nI:300\np:so:libx.so=3\n\n";

static st_apk_db *open_db(void)
{
	st_apk_db *db = st_apk_db_new("x86_64");
	char *err = NULL;
	int r0 = st_apk_db_add_repo(db, "https://example/main", NULL, true);
	int r1 = st_apk_db_add_repo(db, "https://example/edge", "@edge", true);
	CHECK(r0 == 0 && r1 == 1);
	CHECK(st_apk_db_load_index(db, r0, index_main, strlen(index_main), &err) == 0 && !err);
	CHECK(st_apk_db_load_index(db, r1, index_edge, strlen(index_edge), &err) == 0 && !err);
	st_apk_lines w = st_apk_db_finish_open(db);
	CHECK(w.n == 0);
	st_apk_lines_free(&w);
	return db;
}

static void test_solver(void)
{
	/* Untagged: lib 2.0 from main, installed before app. */
	st_apk_db *db = open_db();
	const char *world[] = {"app"};
	st_apk_install_result res;
	st_apk_install_world(db, world, 1, &res);
	CHECK(res.ok && res.nchanges == 2);
	if (res.nchanges == 2) {
		CHECK(!strcmp(st_apk_pkg_name_str(res.changes[0].new_pkg), "lib"));
		CHECK(!strcmp(st_apk_pkg_version(res.changes[0].new_pkg), "2.0-r0"));
		CHECK(!strcmp(st_apk_pkg_name_str(res.changes[1].new_pkg), "app"));
	}
	CHECK(res.out.n == 3 && !strcmp(res.out.v[0], "(1/2) Installing lib (2.0-r0)") &&
	      !strcmp(res.out.v[2], "OK: 300 B in 2 packages"));
	char *ww = st_apk_write_world(db, res.world, res.nworld);
	CHECK(!strcmp(ww, "app\n"));
	free(ww);
	st_apk_install_result_free(&res);
	st_apk_db_free(db);

	/* Pinned: lib@edge pulls 3.0 tagged @edge. */
	db = open_db();
	const char *world2[] = {"app", "lib@edge"};
	st_apk_install_world(db, world2, 2, &res);
	CHECK(res.ok && res.nchanges == 2);
	if (res.nchanges == 2) {
		CHECK(!strcmp(st_apk_pkg_version(res.changes[0].new_pkg), "3.0-r0"));
		CHECK(!strcmp(st_apk_db_tag_name(db, res.changes[0].new_repository_tag), "@edge"));
	}
	ww = st_apk_write_world(db, res.world, res.nworld);
	CHECK(!strcmp(ww, "app\nlib@edge\n"));
	free(ww);
	st_apk_install_result_free(&res);
	st_apk_db_free(db);

	/* Missing tag and unknown package. */
	db = open_db();
	const char *world3[] = {"app@nope"};
	st_apk_install_world(db, world3, 1, &res);
	CHECK(!res.ok && res.nchanges == 0 && res.err.n == 2);
	CHECK(res.err.n == 2 && !strcmp(res.err.v[0], "WARNING: The repository tag for world dependency 'app@nope' does not exist"));
	st_apk_install_result_free(&res);
	const char *world4[] = {"missing"};
	st_apk_install_world(db, world4, 1, &res);
	CHECK(!res.ok && res.err.n == 3);
	CHECK(res.err.n == 3 && !strcmp(res.err.v[0], "ERROR: unable to select packages:") &&
	      !strcmp(res.err.v[1], "  missing (no such package):") &&
	      !strcmp(res.err.v[2], "    required by: world[missing]"));
	st_apk_install_result_free(&res);
	const char *world5[] = {"bad name"};
	st_apk_install_world(db, world5, 1, &res);
	CHECK(!res.ok && res.err.n == 1);
	st_apk_install_result_free(&res);
	st_apk_db_free(db);
}

int main(void)
{
	isolate_env();
	test_version_data();
	test_version();
	test_parse_dep();
	test_record();
	test_solver();
	if (failures) {
		fprintf(stderr, "test_apk: %d failure(s)\n", failures);
		return 1;
	}
	printf("test_apk: ok\n");
	return 0;
}
