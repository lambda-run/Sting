/* Shared environment proxy selection for blocking and asynchronous HTTP. */
#ifndef ST_PROXY_ENV_H
#define ST_PROXY_ENV_H
#include "sting/http.h"

typedef struct {
	bool set;
	char host[256];
	char port[8];
	char *auth; /* "Basic <base64>" or NULL; immutable after initialization */
	bool bad;
	char bad_scheme[32];
} proxy_conf;

/* Process environment is snapshotted once, matching package fetch semantics. */
const proxy_conf *st_proxy_for(const st_url *u);
int st_proxy_check(const proxy_conf *pc);
#endif
