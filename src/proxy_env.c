/* Environment proxy configuration shared by both HTTP clients. */
#include "proxy_env.h"
#include "sting/json.h"
#include <arpa/inet.h>
#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
static struct {
	proxy_conf http, https;
	char *no_proxy;
} proxies;
static pthread_once_t proxy_once = PTHREAD_ONCE_INIT;

static const char *env2(const char *upper, const char *lower)
{
	const char *v = getenv(upper);
	if (!v || !*v)
		v = getenv(lower);
	return v && *v ? v : NULL;
}

static void parse_proxy(const char *v, proxy_conf *pc)
{
	if (!v)
		return;
	pc->set = true;
	st_buf u = {0};
	const char *sep = strstr(v, "://");
	if (!sep) {
		st_buf_puts(&u, "http://");
		st_buf_puts(&u, v);
	} else {
		size_t sn = (size_t)(sep - v);
		if (!(sn == 4 && !strncasecmp(v, "http", 4))) {
			pc->bad = true;
			snprintf(pc->bad_scheme, sizeof pc->bad_scheme, "unsupported");
			return;
		}
		st_buf_puts(&u, "http://");
		st_buf_puts(&u, sep + 3);
	}
	for (const char *q = v; *q; q++)
		if (isspace((unsigned char)*q) || iscntrl((unsigned char)*q))
			pc->bad = true;
	/* userinfo */
	char *hostpart = u.p + 7;
	char *slash = hostpart + strcspn(hostpart, "/?#");
	char *at = NULL;
	for (char *q = hostpart; q < slash; q++)
		if (*q == '@')
			at = q;
	if (at) {
		st_buf cred = {0};
		/* percent-decoding of user:password */
		for (char *q = hostpart; q < at; q++) {
			if (*q == '%' && (q + 2 >= at || !isxdigit((unsigned char)q[1]) ||
					 !isxdigit((unsigned char)q[2])))
				pc->bad = true;
			if (*q == '%' && q + 2 < at && isxdigit((unsigned char)q[1]) && isxdigit((unsigned char)q[2])) {
				char hx[3] = {q[1], q[2], 0};
				st_buf_putc(&cred, (char)strtol(hx, NULL, 16));
				q += 2;
			} else {
				st_buf_putc(&cred, *q);
			}
		}
		st_buf a = {0};
		st_buf_puts(&a, "Basic ");
		st_b64_encode(&a, (const uint8_t *)cred.p, cred.n);
		pc->auth = a.p;
		st_buf_free(&cred);
		memmove(hostpart, at + 1, strlen(at + 1) + 1);
	}
	if (*hostpart == '[') {
		char *close = strchr(hostpart, ']');
		if (!close || (close[1] && close[1] != ':' && close[1] != '/'))
			pc->bad = true;
	} else if (strchr(hostpart, '[') || strchr(hostpart, ']')) {
		pc->bad = true;
	}
	st_url url;
	if (pc->bad || st_url_parse(u.p, &url) < 0 || !url.port[0] || strtoul(url.port, NULL, 10) == 0 ||
	    strtoul(url.port, NULL, 10) > 65535 || strcmp(url.path, "/") ||
	    strpbrk(url.host, " \t\r\n?#%") || strchr(hostpart, '#') || strchr(hostpart, '?')) {
		pc->bad = true;
		snprintf(pc->bad_scheme, sizeof pc->bad_scheme, "?");
	} else {
		snprintf(pc->host, sizeof pc->host, "%s", url.host);
		snprintf(pc->port, sizeof pc->port, "%s", url.port);
	}
	st_buf_free(&u);
}

static void load_proxies(void)
{
	/* Under CGI, HTTP_PROXY may come from a request header: ignored. */
	if (!getenv("REQUEST_METHOD"))
		parse_proxy(env2("HTTP_PROXY", "http_proxy"), &proxies.http);
	parse_proxy(env2("HTTPS_PROXY", "https_proxy"), &proxies.https);
	const char *np = env2("NO_PROXY", "no_proxy");
	if (np)
		proxies.no_proxy = st_xstrndup(np, strlen(np));
}

static bool host_is_loopback(const char *host)
{
	if (!strcasecmp(host, "localhost"))
		return true;
	struct in_addr a4;
	struct in6_addr a6;
	if (inet_pton(AF_INET, host, &a4) == 1)
		return (ntohl(a4.s_addr) >> 24) == 127;
	if (inet_pton(AF_INET6, host, &a6) == 1)
		return IN6_IS_ADDR_LOOPBACK(&a6);
	return false;
}

/* host inside CIDR "a.b.c.d/n" or "x::/n". */
static bool in_cidr(const char *host, const char *cidr)
{
	const char *slash = strchr(cidr, '/');
	if (!slash)
		return false;
	char net[64];
	size_t nn = (size_t)(slash - cidr);
	if (nn >= sizeof net)
		return false;
	memcpy(net, cidr, nn);
	net[nn] = 0;
	char *end;
	long bits = strtol(slash + 1, &end, 10);
	if (end == slash + 1 || *end)
		return false;
	uint8_t a[16], b[16];
	int len;
	if (inet_pton(AF_INET, net, b) == 1 && inet_pton(AF_INET, host, a) == 1)
		len = 4;
	else if (inet_pton(AF_INET6, net, b) == 1 && inet_pton(AF_INET6, host, a) == 1)
		len = 16;
	else
		return false;
	if (bits < 0 || bits > len * 8)
		return false;
	for (int i = 0; i < bits; i++)
		if (((a[i / 8] ^ b[i / 8]) >> (7 - i % 8)) & 1)
			return false;
	return true;
}

/* Whether NO_PROXY exempts host:port. */
static bool no_proxy_match(const char *host, const char *port)
{
	if (!proxies.no_proxy)
		return false;
	bool match = false;
	const char *next = proxies.no_proxy;
	while (*next && !match) {
		const char *end = strchr(next, ',');
		if (!end)
			end = next + strlen(next);
		const char *start = next;
		next = *end ? end + 1 : end;
		while (start < end && isspace((unsigned char)*start))
			start++;
		while (end > start && isspace((unsigned char)end[-1]))
			end--;
		size_t tn = (size_t)(end - start);
		char token[512];
		if (tn >= sizeof token)
			continue;
		memcpy(token, start, tn);
		token[tn] = 0;
		char *tok = token;
		if (!tn)
			continue;
		for (char *q = tok; *q; q++)
			*q = (char)tolower((unsigned char)*q);
		if (!strcmp(tok, "*")) {
			match = true;
			break;
		}
		if (strchr(tok, '/')) {
			match = in_cidr(host, tok);
			continue;
		}
		struct in6_addr a6;
		struct in_addr a4;
		if (inet_pton(AF_INET, tok, &a4) == 1) {
			struct in_addr target;
			match = inet_pton(AF_INET, host, &target) == 1 && !memcmp(&a4, &target, sizeof a4);
			continue;
		}
		if (inet_pton(AF_INET6, tok, &a6) == 1) {
			struct in6_addr target;
			match = inet_pton(AF_INET6, host, &target) == 1 && !memcmp(&a6, &target, sizeof a6);
			continue;
		}
		/* host[:port] */
		const char *mport = NULL;
		if (*tok == '[') {
			char *close = strchr(tok, ']');
			if (!close || (close[1] && close[1] != ':'))
				continue;
			if (close[1] == ':')
				mport = close + 2;
			*close = 0;
			tok++;
		} else {
			char *colon = strrchr(tok, ':');
			if (colon) {
				*colon = 0;
				mport = colon + 1;
			}
		}
		if (mport && strcmp(mport, port))
			continue;
		if (inet_pton(AF_INET6, tok, &a6) == 1) {
			struct in6_addr target;
			match = inet_pton(AF_INET6, host, &target) == 1 && !memcmp(&a6, &target, sizeof a6);
			continue;
		}
		if (!strncmp(tok, "*.", 2))
			tok++;
		char lhost[256];
		snprintf(lhost, sizeof lhost, "%s", host);
		for (char *q = lhost; *q; q++)
			*q = (char)tolower((unsigned char)*q);
		size_t hn = strlen(lhost), dn = strlen(tok);
		if (tok[0] == '.') {
			/* ".example.com" matches example.com and its subdomains */
			if ((hn >= dn && !strcmp(lhost + hn - dn, tok)) || !strcmp(lhost, tok + 1))
				match = true;
		} else if (!strcmp(lhost, tok) || (hn > dn && lhost[hn - dn - 1] == '.' && !strcmp(lhost + hn - dn, tok))) {
			match = true;
		}
	}
	return match;
}

/* The proxy for a URL, NULL for a direct connection. */
const proxy_conf *st_proxy_for(const st_url *u)
{
	pthread_once(&proxy_once, load_proxies);
	const proxy_conf *pc = u->tls ? &proxies.https : &proxies.http;
	if (!pc->set || host_is_loopback(u->host) || no_proxy_match(u->host, u->port))
		return NULL;
	return pc;
}

int st_proxy_check(const proxy_conf *pc)
{
	if (!pc || !pc->bad)
		return 0;
	if (!strcmp(pc->bad_scheme, "?"))
		st_seterr("proxyconnect: malformed proxy URL");
	else
		st_seterr("proxyconnect: unsupported proxy scheme (only http is supported)");
	return -1;
}
