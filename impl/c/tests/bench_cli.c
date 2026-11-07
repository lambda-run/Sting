/* Focused production benchmark entry point, not a complete Sting application.
 * All workloads, model/auth adapters and metrics are the production sources. */
#include "cmd.h"
#include "sting/config.h"
#include <stdio.h>

int main(int argc, char **argv)
{
	st_config *config = NULL;
	if (st_config_load(NULL, &config) < 0) {
		fprintf(stderr, "%s\n", st_errmsg());
		return 1;
	}
	st_config_set_current(config);
	int rc = cmd_bench(argc, argv);
	st_config_set_current(NULL);
	st_config_free(config);
	return rc;
}
