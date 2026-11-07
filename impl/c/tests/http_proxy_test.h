/* Local CONNECT relay and verified TLS origin; no external network or API calls. */
#ifndef ST_HTTP_PROXY_TEST_H
#define ST_HTTP_PROXY_TEST_H
#include "proxy_env.h"
#include "openssl_platform.h"
#include "sting/fetch.h"
#include <dlfcn.h>
#include <dirent.h>
#include <fcntl.h>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <openssl/ssl.h>
#include <signal.h>
#include <sys/wait.h>

#define SERVER_FN(name) static __typeof__(name) *srv_##name
SERVER_FN(TLS_server_method);
SERVER_FN(SSL_CTX_new);
SERVER_FN(SSL_CTX_free);
SERVER_FN(SSL_CTX_use_certificate_file);
SERVER_FN(SSL_CTX_use_PrivateKey_file);
SERVER_FN(SSL_new);
SERVER_FN(SSL_set_fd);
SERVER_FN(SSL_accept);
SERVER_FN(SSL_read);
SERVER_FN(SSL_write);
SERVER_FN(SSL_free);
#undef SERVER_FN

static bool proxy_server_ssl(void)
{
	void *lib = dlopen(ST_OPENSSL_SSL, RTLD_NOW | RTLD_LOCAL);
	if (!lib)
		return false;
#define SERVER_LOAD(name) do { *(void **)&srv_##name = dlsym(lib, #name); if (!srv_##name) return false; } while (0)
	SERVER_LOAD(TLS_server_method);
	SERVER_LOAD(SSL_CTX_new);
	SERVER_LOAD(SSL_CTX_free);
	SERVER_LOAD(SSL_CTX_use_certificate_file);
	SERVER_LOAD(SSL_CTX_use_PrivateKey_file);
	SERVER_LOAD(SSL_new);
	SERVER_LOAD(SSL_set_fd);
	SERVER_LOAD(SSL_accept);
	SERVER_LOAD(SSL_read);
	SERVER_LOAD(SSL_write);
	SERVER_LOAD(SSL_free);
#undef SERVER_LOAD
	return true;
}

typedef struct {
	fake_server proxy, origin;
	pthread_t relay, server;
	SSL_CTX *ctx;
	char connect_head[4096], origin_head[4096];
	bool handshake;
} tunnel_fixture;

static int fixture_accept(int lfd)
{
	struct pollfd p = {.fd = lfd, .events = POLLIN};
	return poll(&p, 1, 5000) > 0 ? accept(lfd, NULL, NULL) : -1;
}

static void *tls_origin(void *ud)
{
	tunnel_fixture *f = ud;
	int fd = fixture_accept(f->origin.lfd);
	if (fd < 0)
		return NULL;
	struct timeval tv = {.tv_sec = 5};
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
	setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
	SSL *ssl = srv_SSL_new(f->ctx);
	if (ssl && srv_SSL_set_fd(ssl, fd) && srv_SSL_accept(ssl) == 1) {
		f->handshake = true;
		size_t n = 0;
		while (n + 1 < sizeof f->origin_head) {
			int k = srv_SSL_read(ssl, f->origin_head + n, (int)(sizeof f->origin_head - n - 1));
			if (k <= 0)
				break;
			n += (size_t)k;
			f->origin_head[n] = 0;
			if (strstr(f->origin_head, "\r\n\r\n"))
				break;
		}
		const char reply[] = "HTTP/1.1 200 OK\r\nContent-Length: 9\r\nConnection: close\r\n\r\nTLS works";
		srv_SSL_write(ssl, reply, sizeof reply - 1);
	}
	if (ssl)
		srv_SSL_free(ssl);
	close(fd);
	return NULL;
}

static void *connect_relay(void *ud)
{
	tunnel_fixture *f = ud;
	int client = fixture_accept(f->proxy.lfd);
	if (client < 0)
		return NULL;
	/* Read exactly the CONNECT head; TLS bytes must remain for the relay. */
	size_t n = 0;
	while (n + 1 < sizeof f->connect_head) {
		struct pollfd p = {.fd = client, .events = POLLIN};
		if (poll(&p, 1, 5000) <= 0 || read(client, f->connect_head + n, 1) != 1)
			goto out;
		f->connect_head[++n] = 0;
		if (strstr(f->connect_head, "\r\n\r\n"))
			break;
	}
	int origin = socket(AF_INET, SOCK_STREAM, 0);
	struct sockaddr_in sa = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK),
				 .sin_port = htons((uint16_t)f->origin.port)};
	if (origin < 0)
		goto out;
	if (connect(origin, (struct sockaddr *)&sa, sizeof sa) < 0) {
		close(origin);
		goto out;
	}
	/* Exercise interim and fragmented proxy response heads. */
	const char head[] = "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 Connection established\r\n\r\n";
	for (size_t i = 0; i < sizeof head - 1; i++)
		if (send(client, head + i, 1, MSG_NOSIGNAL) != 1) {
			close(origin);
			goto out;
		}
	struct pollfd p[2] = {{client, POLLIN, 0}, {origin, POLLIN, 0}};
	for (;;) {
		if (poll(p, 2, 5000) <= 0)
			break;
		bool stop = false;
		for (int i = 0; i < 2; i++) {
			if (!(p[i].revents & (POLLIN | POLLHUP | POLLERR)))
				continue;
			char buf[4096];
			ssize_t k = read(p[i].fd, buf, sizeof buf);
			if (k <= 0) { stop = true; break; }
			size_t off = 0;
			while (off < (size_t)k) {
				ssize_t w = send(p[1-i].fd, buf + off, (size_t)k - off, MSG_NOSIGNAL);
				if (w <= 0) { stop = true; break; }
				off += (size_t)w;
			}
		}
		if (stop)
			break;
	}
	close(origin);
out:
	close(client);
	return NULL;
}

static void set_proxy_env(int port)
{
	char value[128];
	snprintf(value, sizeof value, "http://user:p%%40ss@127.0.0.1:%d", port);
	setenv("HTTP_PROXY", value, 1);
	setenv("HTTPS_PROXY", value, 1);
	unsetenv("http_proxy");
	unsetenv("https_proxy");
	unsetenv("NO_PROXY");
	unsetenv("no_proxy");
	unsetenv("REQUEST_METHOD");
}

static void test_proxy_tls_case(const char *dir, bool trusted, bool hostname_ok, bool file_only)
{
	CHECK(proxy_server_ssl());
	if (!srv_SSL_CTX_new)
		return;
	tunnel_fixture f = {0};
	f.ctx = srv_SSL_CTX_new(srv_TLS_server_method());
	char cert[512], key[512];
	snprintf(cert, sizeof cert, "%s/cert.pem", dir);
	snprintf(key, sizeof key, "%s/key.key", dir);
	CHECK(f.ctx && srv_SSL_CTX_use_certificate_file(f.ctx, cert, SSL_FILETYPE_PEM) == 1 &&
	      srv_SSL_CTX_use_PrivateKey_file(f.ctx, key, SSL_FILETYPE_PEM) == 1);
	if (!f.ctx)
		return;
	CHECK(fs_listen(&f.proxy) == 0 && fs_listen(&f.origin) == 0);
	set_proxy_env(f.proxy.port);
	unsetenv("SSL_CERT_FILE");
	if (file_only) {
		unsetenv("SSL_CERT_DIR");
		setenv("SSL_CERT_FILE", cert, 1);
	} else
		setenv("SSL_CERT_DIR", trusted ? dir : "/nonexistent-sting-test-ca", 1);
	CHECK(pthread_create(&f.server, NULL, tls_origin, &f) == 0);
	CHECK(pthread_create(&f.relay, NULL, connect_relay, &f) == 0);
	run r = {0};
	go(&r, hostname_ok ? "https://origin.test:443/model?q=1" : "https://wrong.test:443/model?q=1", "GET", NULL, 0);
	pthread_join(f.relay, NULL);
	pthread_join(f.server, NULL);
	close(f.proxy.lfd);
	close(f.origin.lfd);
	CHECK(strstr(f.connect_head, "CONNECT ") == f.connect_head);
	CHECK(strstr(f.connect_head, "Proxy-Authorization: Basic dXNlcjpwQHNz\r\n"));
	if (trusted && hostname_ok) {
		CHECK(r.done == 1 && !r.err[0] && r.status == 200 && r.body.n == 9);
		CHECK(f.handshake && !strncmp(f.origin_head, "GET /model?q=1 HTTP/1.1\r\n", 25));
		CHECK(!strstr(f.origin_head, "Proxy-Authorization") && !strstr(f.origin_head, "dXNlcjpwQHNz"));
	} else {
		CHECK(r.done == 1 && strstr(r.err, "certificate verify failed") && r.stage == ST_HTTP_STAGE_CONNECT);
		CHECK(!f.origin_head[0]);
	}
	st_buf_free(&r.body);
	srv_SSL_CTX_free(f.ctx);
}

static void cancel_proxy(st_loop *l, void *ud)
{
	run *r = ud;
	st_http_cancel(r->h);
	r->done = 2;
	st_loop_stop(l);
}

static void test_proxy_boundary_case(int which)
{
	fake_server s = {.nresp = 1};
	char *large = NULL;
	bool plain = which == 0 || which == 5;
	if (plain) {
		s.nresp = 2;
		s.resp[0] = FS("HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nplain", 3, 100, false);
		s.resp[1] = s.resp[0];
	} else if (which == 1)
		s.resp[0] = FS("HTTP/1.1 407 Proxy Authentication Required\r\nContent-Length: 0\r\n\r\n", 1, 100, false);
	else if (which == 4) {
		large = malloc(70001);
		memset(large, 'x', 70000);
		memcpy(large, "HTTP/1.1 200 OK\r\nX: ", 20);
		large[70000] = 0;
		s.resp[0] = FS(large, 4096, 0, false);
	} else
		s.resp[0] = FS("", 0, 0, true);
	CHECK(fs_start(&s) == 0);
	set_proxy_env(s.port);
	if (which == 5) {
		setenv("http_proxy", getenv("HTTP_PROXY"), 1);
		unsetenv("HTTP_PROXY");
	}
	run r = {0};
	r.loop = st_loop_new();
	st_http_request rq = {.url = plain ? "http://origin.test:8080/model?q=1" : "https://origin.test/model",
		.connect_timeout_ns = 100LL * 1000000};
	st_http_handler hd = {.ud = &r, .on_head = r_head, .on_body = r_body, .on_done = r_done};
	r.h = st_http_start(r.loop, &rq, &hd);
	CHECK(r.h != NULL);
	uint64_t g = st_loop_timer(r.loop, 5LL * 1000000000, guard, &r);
	if (which == 3)
		st_loop_timer(r.loop, 50LL * 1000000, cancel_proxy, &r);
	if (r.h)
		st_loop_run(r.loop);
	st_loop_cancel_timer(r.loop, g);
	if (r.timed_out && r.h)
		st_http_cancel(r.h);
	st_loop_free(r.loop);
	if (plain) {
		st_buf body = {0};
		int status = 0;
		CHECK(st_fetch_doc("http://origin.test:8080/package", NULL, 0, NULL, &body, &status) == 0);
		CHECK(status == 200 && body.n == 5 && !memcmp(body.p, "plain", 5));
		st_buf_free(&body);
		st_fetch_reset();
	}
	shutdown(s.lfd, SHUT_RDWR);
	pthread_join(s.th, NULL);
	CHECK(!r.timed_out);
	CHECK(s.req[0] && strstr(s.req[0], "Proxy-Authorization: Basic dXNlcjpwQHNz\r\n"));
	if (plain) {
		CHECK(r.done == 1 && !r.err[0] && r.status == 200 && r.body.n == 5);
		CHECK(s.req[0] && strstr(s.req[0], "GET http://origin.test:8080/model?q=1 HTTP/1.1\r\n") == s.req[0]);
		CHECK(s.req[1] && strstr(s.req[1], "GET http://origin.test:8080/package HTTP/1.1\r\n") == s.req[1] &&
		      strstr(s.req[1], "Proxy-Authorization: Basic dXNlcjpwQHNz\r\n"));
	} else if (which == 1) {
		CHECK(r.done == 1 && strstr(r.err, "407") && r.stage == ST_HTTP_STAGE_CONNECT && r.status == 0);
		CHECK(!strstr(r.err, "p@ss") && !strstr(r.err, "dXNlcj"));
	} else if (which == 2) {
		CHECK(r.done == 1 && strstr(r.err, "no connection within") && r.stage == ST_HTTP_STAGE_CONNECT);
	} else if (which == 3) {
		CHECK(r.done == 2 && !r.err[0] && r.status == 0);
	} else {
		CHECK(r.done == 1 && strstr(r.err, "head too large") && r.stage == ST_HTTP_STAGE_CONNECT);
	}
	close(s.lfd);
	for (int i = 0; i < FS_MAX; i++)
		free(s.req[i]);
	free(large);
	st_buf_free(&r.body);
}

static void test_proxy_selection_case(int which)
{
	set_proxy_env(9);
	if (which == 0) {
		setenv("NO_PROXY", "example.com,.domain.test,host.test:8080,192.0.2.0/24,[2001:db8::1]:443", 1);
		const char *bypass[] = {"http://localhost/", "http://127.2.3.4/", "http://[::1]/", "http://example.com/",
			"http://a.example.com/", "http://domain.test/", "http://a.domain.test/", "http://host.test:8080/",
			"http://192.0.2.55/", "https://[2001:db8::1]/"};
		for (size_t i = 0; i < ST_ARRAY_LEN(bypass); i++) {
			st_url u;
			CHECK(st_url_parse(bypass[i], &u) == 0 && st_proxy_for(&u) == NULL);
		}
		const char *proxied[] = {"http://notexample.com/", "http://host.test:80/", "http://192.0.3.1/", "https://[2001:db8::2]/"};
		for (size_t i = 0; i < ST_ARRAY_LEN(proxied); i++) {
			st_url u;
			CHECK(st_url_parse(proxied[i], &u) == 0 && st_proxy_for(&u) != NULL);
		}
	} else if (which == 1 || which == 2) {
		fake_server s = {.nresp = 1};
		s.resp[0] = FS("HTTP/1.1 200 OK\r\nContent-Length: 6\r\n\r\nbypass", 0, 0, false);
		/* A local non-loopback address exercises NO_PROXY rather than the
		 * unconditional localhost bypass, without DNS or external traffic. */
		struct ifaddrs *interfaces = NULL;
		char host[INET_ADDRSTRLEN] = "";
		if (getifaddrs(&interfaces) == 0) {
			for (struct ifaddrs *it = interfaces; it; it = it->ifa_next) {
				if (!it->ifa_addr || it->ifa_addr->sa_family != AF_INET)
					continue;
				struct sockaddr_in *a = (struct sockaddr_in *)it->ifa_addr;
				if ((ntohl(a->sin_addr.s_addr) >> 24) != 127 &&
				    a->sin_addr.s_addr != INADDR_ANY &&
				    inet_ntop(AF_INET, &a->sin_addr, host, sizeof host))
					break;
			}
			freeifaddrs(interfaces);
		}
		CHECK(host[0] != 0);
		if (!host[0])
			return;
		s.lfd = st_socket_cloexec(AF_INET, SOCK_STREAM, 0, false);
		struct sockaddr_in sa = {.sin_family = AF_INET};
		inet_pton(AF_INET, host, &sa.sin_addr);
		socklen_t sl = sizeof sa;
		CHECK(s.lfd >= 0 && bind(s.lfd, (struct sockaddr *)&sa, sizeof sa) == 0 &&
		      listen(s.lfd, 8) == 0 && getsockname(s.lfd, (struct sockaddr *)&sa, &sl) == 0);
		s.port = ntohs(sa.sin_port);
		CHECK(fs_run(&s) == 0);
		if (which == 1) {
			unsetenv("NO_PROXY");
			setenv("no_proxy", "*", 1);
		} else {
			char bypass[64];
			snprintf(bypass, sizeof bypass, "%s/32", host);
			setenv("NO_PROXY", bypass, 1);
		}
		char url[128];
		snprintf(url, sizeof url, "http://%s:%d/direct", host, s.port);
		run r = {0};
		go(&r, url, "GET", NULL, 0);
		CHECK(r.done == 1 && !r.err[0] && r.body.n == 6);
		shutdown(s.lfd, SHUT_RDWR);
		pthread_join(s.th, NULL);
		CHECK(s.req[0] && strstr(s.req[0], "GET /direct HTTP/1.1\r\n") == s.req[0] && !strstr(s.req[0], "Proxy-Authorization"));
		close(s.lfd);
		free(s.req[0]);
		st_buf_free(&r.body);
	} else if (which == 3) {
		setenv("REQUEST_METHOD", "GET", 1);
		st_url u;
		CHECK(st_url_parse("http://origin.test/", &u) == 0 && st_proxy_for(&u) == NULL);
		CHECK(st_url_parse("https://origin.test/", &u) == 0 && st_proxy_for(&u) != NULL);
	} else {
		setenv("HTTP_PROXY", which == 4 ? "socks5://user:secret@127.0.0.1:9" : "http://user:secret@broken:bad", 1);
		st_loop *l = st_loop_new();
		st_http_request rq = {.url = "http://origin.test/"};
		st_http_handler hd = {0};
		CHECK(st_http_start(l, &rq, &hd) == NULL);
		CHECK(strstr(st_errmsg(), which == 4 ? "unsupported proxy scheme" : "malformed proxy URL"));
		CHECK(!strstr(st_errmsg(), "secret"));
		st_loop_free(l);
		st_buf body = {0};
		int status = 0;
		CHECK(st_fetch_doc("http://origin.test/package", NULL, 0, NULL, &body, &status) < 0);
		CHECK(strstr(st_errmsg(), which == 4 ? "unsupported proxy scheme" : "malformed proxy URL") &&
		      !strstr(st_errmsg(), "secret") && status == 0);
		st_buf_free(&body);
	}
}

static int fixture_command(char *const argv[])
{
	pid_t pid = fork();
	if (!pid) {
		int fd = open("/dev/null", O_WRONLY);
		if (fd >= 0) { dup2(fd, 1); dup2(fd, 2); close(fd); }
		execvp(argv[0], argv);
		_exit(127);
	}
	int status;
	return pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

/* Each case gets a fresh environment snapshot and TLS context. Parent must
 * invoke this before other HTTP requests initialize process-wide settings. */
static void test_http_proxies(void)
{
	char dir[] = "/tmp/sting-http-proxy-XXXXXX";
	CHECK(mkdtemp(dir) != NULL);
	char cert[512], key[512];
	snprintf(cert, sizeof cert, "%s/cert.pem", dir);
	/* rehash scans .pem/.crt/.cer files; the private key is not a CA. */
	snprintf(key, sizeof key, "%s/key.key", dir);
	char *gen[] = {ST_OPENSSL_TOOL, "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
		"-subj", "/CN=origin.test", "-addext", "subjectAltName=DNS:origin.test", "-addext",
		"basicConstraints=critical,CA:TRUE", "-keyout", key, "-out", cert, NULL};
	CHECK(fixture_command(gen) == 0);
	char *rehash[] = {ST_OPENSSL_TOOL, "rehash", dir, NULL};
	CHECK(fixture_command(rehash) == 0);
	for (int i = 0; i < 16; i++) {
		pid_t pid = fork();
		if (!pid) {
			failures = 0;
			if (i == 15) {
				test_proxy_tls_case(dir, true, true, true);
				_exit(failures ? 1 : 0);
			}
			if (i == 14) {
				test_proxy_boundary_case(5);
				_exit(failures ? 1 : 0);
			}
			if (i < 3)
				test_proxy_tls_case(dir, i != 1, i != 2, false);
			else if (i < 8)
				test_proxy_boundary_case(i - 3);
			else
				test_proxy_selection_case(i - 8);
			_exit(failures ? 1 : 0);
		}
		int status = 0;
		CHECK(pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
	}
	DIR *d = opendir(dir);
	if (d) {
		struct dirent *e;
		while ((e = readdir(d))) {
			if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
				continue;
			char path[1024];
			snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
			unlink(path);
		}
		closedir(d);
	}
	rmdir(dir);
}
#endif
