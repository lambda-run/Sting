/* test_vmenv: CommitSandbox/LoadSandbox round trip over the live guest —
 * create a sandbox, write a file, commit as a named env, load a fresh
 * sandbox from it and read the file back. Needs the sting-dev bridge. */
#include "sting/sandbox.h"
#include "sting/rt.h"
#include "sting/config.h"
#include "sting/base.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

int main(void)
{
	mkdir("/tmp/vmenv-src", 0755);
	unlink("/tmp/vmenv-src/seeded.txt");
	st_sandbox *sb = st_sandbox_new("/tmp/vmenv-src", NULL);
	if (!sb) { fprintf(stderr, "create: %s\n", st_errmsg()); return 1; }
	char *mk[] = {"/bin/sh", "-c", "echo smoke-content > kept.txt", NULL};
	if (st_sandbox_guest_exec(sb, mk, NULL, 0, NULL) != 0) {
		fprintf(stderr, "write exec failed\n"); return 1;
	}
	char *notice = NULL;
	if (st_rt_commit_sync(NULL, sb, "test-agent", "env-smoke", &notice) < 0) {
		fprintf(stderr, "commit: %s\n", st_errmsg()); return 1;
	}
	printf("commit: %s\n", notice);
	free(notice);
	st_sandbox_free(sb);

	st_config conf;
	memset(&conf, 0, sizeof conf);
	conf.sandbox.network = true;
	int rc = st_env_run(&conf, "env-smoke", 2,
		(char *[]){"/bin/cat", "kept.txt", NULL});
	if (rc != 0) { fprintf(stderr, "env run rc=%d\n", rc); return 1; }
	printf("load+exec ok\n");
	return 0;
}
