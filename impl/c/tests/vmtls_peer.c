/* Private socketpair peer for Go/C interoperability tests, never a broker. */
#include "sting/vmtls.h"
#include "sting/vmtls_loop.h"
#include "sting/vmwire.h"
#include "sting/vmhello.h"
#include "sting/vmready.h"
#include "sting/vmready2.h"
#include "vmready2_private.h"
#include "sting/vmchannels2.h"
#include "vmchannels2_private.h"
#include "sting/vmreceive2.h"
#include "sting/vmadmission2.h"
#include "sting/vmdata2.h"
#include "sting/vmrequest.h"
#include "sting/vmreceive.h"
#include "sting/vmreply.h"
#include "sting/vmexchange.h"
#include "sting/vmrespond.h"
#include "sting/vmwire2.h"
#include "sting/base.h"
#include "sting/loop.h"
#include "platform.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <unistd.h>

#ifdef STING_VMRECEIVE_TEST_FAULTS
void st_test_vmreceive_watch_fault(unsigned call);
#endif
#ifdef STING_VMREADY2_TEST_FAULTS
void st_test_vmready2_fault(unsigned watch, unsigned write, bool random);
void st_test_vmready2_final_expiry(void);
unsigned st_test_vmready2_write_observed(bool error);
void st_test_vmready2_final_phase(bool write_pressure, st_timer_cb blocked, void *ud);
bool st_test_vmready2_final_observed(void);
#endif
#ifdef STING_VMEXCHANGE_TEST_FAULTS
void st_test_vmexchange_fault(unsigned watch, unsigned write);
void st_test_vmexchange_exhaust(st_vmexchange *exchange, unsigned field);
void st_test_vmexchange_final(st_vmexchange *exchange, unsigned field);
#endif
#ifdef STING_VMRESPOND_TEST_FAULTS
void st_test_vmrespond_fault(unsigned watch, unsigned write);
void st_test_vmrespond_counter(st_vmrespond *server, unsigned field);
#endif

static void *read_pem(const char *path, size_t *n)
{
	int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0) return NULL;
	struct stat st;
	if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_size > ST_VMTLS_MAX_PEM) {
		close(fd); return NULL;
	}
	unsigned char *p = st_xmalloc(ST_VMTLS_MAX_PEM+1);
	*n = 0;
	while (*n <= ST_VMTLS_MAX_PEM) {
		ssize_t r = read(fd, p+*n, ST_VMTLS_MAX_PEM+1-*n);
		if (r < 0 && errno == EINTR) continue;
		if (r < 0) { free(p); p = NULL; break; }
		if (!r) break;
		*n += (size_t)r;
	}
	close(fd);
	if (*n > ST_VMTLS_MAX_PEM) { free(p); return NULL; }
	return p;
}

static int wait_for(st_vmtls *t, int64_t deadline)
{
	struct pollfd p = {.fd = 3, .events = st_vmtls_want(t) == ST_EV_WRITE ? POLLOUT : POLLIN};
	for (;;) {
		int64_t remaining = deadline - st_mono_ns();
		if (remaining <= 0) return 0;
		int ms = (int)((remaining+999999)/1000000);
		int n = poll(&p, 1, ms);
		if (n >= 0 || errno != EINTR) return n;
	}
}

static int write_all(st_vmtls *t, const void *p, size_t n)
{
	int64_t deadline = st_mono_ns() + 3000000000LL;
	while (n) {
		ssize_t k = st_vmtls_write(t, p, n);
		if (k == ST_VMTLS_AGAIN) {
			if (wait_for(t, deadline) <= 0) return -1;
			continue;
		}
		if (k <= 0) return -1;
		p = (const unsigned char *)p + k; n -= (size_t)k;
	}
	return 0;
}

static int read_exact(st_vmtls *t, void *p, size_t n)
{
	int64_t deadline = st_mono_ns() + 3000000000LL;
	while (n) {
		ssize_t k = st_vmtls_read(t, p, n);
		if (k == ST_VMTLS_AGAIN) {
			if (wait_for(t, deadline) <= 0) return -1;
			continue;
		}
		if (k <= 0) return -1;
		p = (unsigned char *)p+k; n -= (size_t)k;
	}
	return 0;
}

/* Synthetic capability metadata for protocol tests, NOT VM enforcement or a
 * production capability provider. No guest resources are launched here. */
static int negotiate(st_vmtls *t, bool server)
{
	st_vmhello_binding binding;
	memset(binding.session, 0x11, 16); memset(binding.incarnation, 0x22, 16);
	st_vmhello_contract contract = {ST_VM_REQUIRED, server ? 2<<20 : 1<<20, server ? 256 : 128};
	uint8_t nonce[32];
	if (st_random_bytes(nonce, sizeof nonce) < 0) return -1;
	st_vmhello h;
	if ((server ? st_vmhello_server(&h, &binding, &contract, nonce) :
		st_vmhello_client(&h, &binding, &contract, nonce)) < 0) return -1;
	st_vmwire_decoder decoder = {0};
	int result = -1;
	while (!st_vmhello_ready(&h)) {
		uint8_t payload[ST_VMHELLO_SIZE], header[ST_VMWIRE_HEADER];
		st_vmwire_header decoded;
		int next = st_vmhello_next(&h, &decoded, payload);
		if (next < 0) break;
		if (next) {
			if (st_vmwire_encode(header, &decoded) < 0 || write_all(t, header, sizeof header) < 0 ||
			    write_all(t, payload, sizeof payload) < 0 || st_vmhello_sent(&h) < 0) break;
			if (st_vmhello_ready(&h)) break;
		}
		if (read_exact(t, header, sizeof header) < 0 || st_vmwire_decode(&decoded, header, sizeof header) < 0 ||
		    decoded.kind != ST_VMWIRE_HELLO || decoded.length != ST_VMHELLO_SIZE) break;
		size_t used;
		if (st_vmwire_feed(&decoder, header, sizeof header, &used) < 0 || used != sizeof header ||
		    read_exact(t, payload, sizeof payload) < 0 ||
		    st_vmwire_feed(&decoder, payload, sizeof payload, &used) != 1 || used != sizeof payload ||
		    st_vmhello_receive(&h, &decoder.header, decoder.payload, decoder.header.length) < 0) break;
	}
	if (st_vmhello_ready(&h)) { puts("ready"); fflush(stdout); result = 0; }
	st_vmwire_free(&decoder);
	return result;
}

typedef struct { const st_vmtls_identity *id; int failed; bool version2; } init_job;

static void *initialize(void *ud)
{
	init_job *job = ud;
	int fd = fcntl(3, F_DUPFD_CLOEXEC, 4);
	if (fd < 0) { job->failed = 1; return NULL; }
	st_vmtls *t = job->version2 ? st_vmtls2_new(fd, false, job->id) : st_vmtls_new(fd, false, job->id);
	job->failed = t == NULL;
	st_vmtls_free(t);
	return NULL;
}

typedef struct {
	st_vmtls_pending *pending;
	st_vmtls *tls;
	int calls, reused;
	bool retain;
	enum st_vmtls_result result;
} loop_job;

static void loop_done(st_loop *loop, enum st_vmtls_result result, st_vmtls *tls, void *ud)
{
	loop_job *job = ud;
	job->calls++; job->result = result; job->tls = tls;
	/* Exercise freeing from completion, after all watches/timers detach. */
	if (!job->retain) { st_vmtls_pending_free(job->pending); job->pending = NULL; }
	st_loop_stop(loop);
}

static void stop_loop(st_loop *loop, void *ud) { (void)ud; st_loop_stop(loop); }

static void reuse_ready(st_loop *loop, int fd, uint32_t events, void *ud)
{
	(void)events;
	loop_job *job = ud; char c;
	if (read(fd, &c, 1) == 1 && c == 'x') job->reused++;
	st_loop_del_fd(loop, fd);
}

static void cancel_loop(st_loop *loop, void *ud)
{
	(void)loop;
	loop_job *job = ud;
	st_vmtls_cancel(job->pending); st_vmtls_cancel(job->pending);
	st_vmtls_pending_free(job->pending); job->pending = NULL;
}

static st_vmtls *loop_handshake(bool server, const st_vmtls_identity *id, const char *mode, int *result, bool version2)
{
	st_loop *loop = st_loop_new();
	loop_job job = {.retain = !strcmp(mode, "loop-echo")};
	job.pending = version2 ? st_vmtls2_start(loop, 3, server, id, loop_done, &job) : st_vmtls_start(loop, 3, server, id, loop_done, &job);
	if (!job.pending) {
		/* Darwin can reject an already-disconnected socket during TLS setup,
		 * before a pending handle exists. It still must close the owned fd. */
		*result = !strcmp(mode, "loop-reject") && job.calls == 0 &&
			fcntl(3, F_GETFD) == -1 && errno == EBADF ? 0 : 1;
		st_loop_free(loop);
		return NULL;
	}
	if (!strcmp(mode, "loop-cancel")) cancel_loop(loop, &job);
	if (!strcmp(mode, "loop-cancel-pending")) {
		st_loop_timer(loop, 20000000, cancel_loop, &job);
		st_loop_timer(loop, 40000000, stop_loop, NULL);
		st_loop_run(loop);
	}
	if (!strncmp(mode, "loop-cancel", 11)) {
		bool closed = fcntl(3, F_GETFD) == -1 && errno == EBADF;
		int pair[2] = {-1, -1};
		bool reused = socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0 && pair[0] == 3;
		if (reused) {
			reused = st_loop_add_fd(loop, pair[0], ST_EV_READ, reuse_ready, &job) == 0 && write(pair[1], "x", 1) == 1;
		}
		/* Wait beyond the cancelled deadline: any orphan timer uses freed memory.
		 * Also exercise an fd number recycled before stale readiness is delivered. */
		st_loop_timer(loop, 5100000000LL, stop_loop, NULL);
		int ran = st_loop_run(loop);
		if (pair[0] >= 0) { st_loop_del_fd(loop, pair[0]); close(pair[0]); close(pair[1]); }
		*result = ran == 0 && closed && reused && job.reused == 1 && job.calls == 0 ? 0 : 1;
		st_loop_free(loop);
		return NULL;
	}
	int ran = st_loop_run(loop);
	if (!strcmp(mode, "loop-deadline") || !strcmp(mode, "loop-reject")) {
		enum st_vmtls_result expected = !strcmp(mode, "loop-deadline") ? ST_VMTLS_EXPIRED : ST_VMTLS_REJECTED;
		*result = ran == 0 && job.calls == 1 && job.result == expected && !job.tls &&
			fcntl(3, F_GETFD) == -1 && errno == EBADF ? 0 : 1;
	} else {
		*result = ran == 0 && job.calls == 1 && job.result == ST_VMTLS_AUTHENTICATED && job.tls ? 0 : 1;
		/* Cancelling/freeing a completed handle must not close transferred TLS. */
		st_vmtls_cancel(job.pending); st_vmtls_cancel(job.pending);
		st_vmtls_pending_free(job.pending); job.pending = NULL;
		if (!*result) {
			/* Transfer must leave no registration, allowing the application to own it. */
			*result = st_loop_add_fd(loop, 3, ST_EV_READ, reuse_ready, &job) == 0 ? 0 : 1;
			st_loop_del_fd(loop, 3);
		}
		if (!*result && !strcmp(mode, "loop-echo-cleanup")) {
			/* Completion freed pending. Its deadline must not survive while the
			 * same loop and transferred transport remain live. */
			st_loop_timer(loop, 5100000000LL, stop_loop, NULL);
			if (st_loop_run(loop) != 0 || job.calls != 1) *result = 1;
		}
	}
	st_vmtls_pending_free(job.pending);
	st_loop_free(loop);
	return job.tls;
}

typedef struct {
	st_vmready_pending *pending;
	st_vmready_stream *stream;
	int calls;
	bool retain;
	enum st_vmready_result result;
} ready_job;

static void hello_done(st_loop *loop, enum st_vmready_result result, st_vmready_stream *stream, void *ud)
{
	ready_job *job = ud;
	job->calls++; job->result = result; job->stream = stream;
	if (!job->retain) { st_vmready_pending_free(job->pending); job->pending = NULL; }
	st_loop_stop(loop);
}

static void cancel_hello(st_loop *loop, void *ud)
{
	(void)loop;
	ready_job *job = ud;
	st_vmready_cancel(job->pending); st_vmready_cancel(job->pending);
	st_vmready_pending_free(job->pending); job->pending = NULL;
}

static int ready_application(st_vmready_stream *stream, bool server)
{
	uint8_t raw[ST_VMWIRE_HEADER], payload = 'x';
	st_vmwire_header h = {server ? ST_VMWIRE_REPLY : ST_VMWIRE_REQUEST, 1, 0, 1, stream->next_sequence};
	if (st_vmwire_encode(raw, &h) < 0) return -1;
	if (!server && (write_all(stream->tls, raw, sizeof raw) < 0 || write_all(stream->tls, &payload, 1) < 0)) return -1;
	uint8_t incoming[ST_VMWIRE_HEADER], data;
	size_t used;
	if (read_exact(stream->tls, incoming, sizeof incoming) < 0 ||
	    st_vmwire_feed(&stream->decoder, incoming, sizeof incoming, &used) != 0 || used != sizeof incoming ||
	    stream->decoder.header.kind != (server ? ST_VMWIRE_REQUEST : ST_VMWIRE_REPLY) || stream->decoder.header.length != 1 ||
	    stream->decoder.header.request != 1 || stream->decoder.header.channel != 0 ||
	    read_exact(stream->tls, &data, 1) < 0 || data != payload ||
	    st_vmwire_feed(&stream->decoder, &data, 1, &used) != 1 || used != 1) return -1;
	return server ? (write_all(stream->tls, raw, sizeof raw) < 0 || write_all(stream->tls, &payload, 1) < 0 ? -1 : 0) : 0;
}

/* Synthetic typed requests through the real codec and transferred TLS stream.
 * First frame is byte-fragmented; second plus replay are coalesced. */
static int send_requests(st_vmready_stream *stream, bool server)
{
	if (server) return -1;
	st_vmrequest request = {.operation = ST_VMREQUEST_DESTROY};
	memset(request.binding.session, 0x11, 16);
	memset(request.binding.incarnation, 0x22, 16);
	memset(request.target, 0x33, 16);
	st_buf payload = {0}, pending = {0};
	int result = -1;
	if (st_vmrequest_encode(&payload, &request) < 0) goto done;
	for (unsigned i = 0; i < 3; i++) {
		uint8_t raw[ST_VMWIRE_HEADER];
		st_vmwire_header h = {ST_VMWIRE_REQUEST, (uint32_t)payload.n, 0, i ? 7 : 1, stream->next_sequence++};
		if (st_vmwire_encode(raw, &h) < 0) goto done;
		st_buf_put(&pending, raw, sizeof raw); st_buf_put(&pending, payload.p, payload.n);
		if (!i) {
			for (size_t j = 0; j < pending.n; j++) if (write_all(stream->tls, pending.p+j, 1) < 0) goto done;
			st_buf_reset(&pending);
		}
	}
	result = write_all(stream->tls, pending.p, pending.n);
done:
	st_buf_free(&payload); st_buf_free(&pending);
	return result;
}

typedef struct {
	st_vmreceive_pending *pending;
	st_vmreceive_grant grant;
	st_vmreceived *first;
	const char *mode;
	int calls, accepted, failed;
	enum st_vmreceive_result result;
} receive_job;

static void request_done(st_loop *loop, enum st_vmreceive_result result,
	st_vmreceive *receiver, st_vmreceived *request, void *ud)
{
	receive_job *job = ud;
	job->calls++; job->result = result;
	st_vmreceive_pending_free(job->pending); job->pending = NULL;
	if (result == ST_VMRECEIVE_REQUEST) {
		job->accepted++;
		if (!receiver || !request || request->header.sequence != (uint64_t)job->accepted+2 ||
		    request->header.request != (job->accepted == 1 ? 1u : 7u) ||
		    request->request.operation != ST_VMREQUEST_EXEC) job->failed = 1;
		if (!job->first) job->first = request;
		else st_vmreceived_free(request);
		if (strncmp(job->mode, "loop-ready-receive-many", 23) || job->accepted > 2) job->failed = 1;
		if (!job->failed) {
			/* Test immediate reentry after watches/timer and old pending detach. */
			job->pending = st_vmreceive_start(loop, receiver, &job->grant, 0, request_done, job);
			if (job->pending) return;
			job->failed = 1;
		} else st_vmreceive_free(receiver);
	} else if (receiver || request) job->failed = 1;
	st_loop_stop(loop);
}
static void cancel_request(st_loop *loop, void *ud)
{
	(void)loop; receive_job *job = ud;
	st_vmreceive_cancel(job->pending); st_vmreceive_cancel(job->pending);
	st_vmreceive_pending_free(job->pending); job->pending = NULL;
}
static int receive_requests(st_loop *loop, st_vmready_stream *stream, const char *mode)
{
	receive_job job = {.mode = mode};
	st_vmready_stream fabricated = {0};
	if (st_vmreceive_new(&fabricated)) { st_vmready_stream_free(stream); return 1; }
	memset(job.grant.policy.binding.session, 0x11, 16);
	memset(job.grant.policy.binding.incarnation, 0x22, 16);
	memset(job.grant.policy.target, 0x33, 16);
	job.grant.policy.allowed = ST_VMREQUEST_ALL;
	job.grant.policy.contract = (st_vmhello_contract){ST_VM_REQUIRED, 1<<20, 128};
	job.grant.expires = st_mono_ns()+60000000000LL;
	st_vmready_stream copy = *stream;
	st_vmreceive *bad = st_vmreceive_new(&copy);
	if (bad) return 1; /* a copied live stream cannot claim the original token */
	st_vmreceive *r = st_vmreceive_new(stream);
	if (!r) { st_vmready_stream_free(stream); return 1; }
	if (st_vmreceive_new(stream)) { st_vmreceive_free(r); return 1; }
	int64_t deadline = 0;
	if (!strcmp(mode, "loop-ready-receive-grant-expire")) job.grant.expires = st_mono_ns()+30000000;
	if (!strcmp(mode, "loop-ready-receive-expired")) job.grant.expires = st_mono_ns()-1;
	if (!strcmp(mode, "loop-ready-receive-deadline")) deadline = st_mono_ns()+30000000;
	bool invalid = strstr(mode, "loop-ready-receive-invalid") == mode;
	if (!strcmp(mode, "loop-ready-receive-invalid")) job.grant.policy.contract.memory++;
	if (!strcmp(mode, "loop-ready-receive-invalid-expiry")) job.grant.expires = 0;
	if (!strcmp(mode, "loop-ready-receive-invalid-binding")) job.grant.policy.binding.session[0] ^= 1;
	if (!strcmp(mode, "loop-ready-receive-invalid-target")) memset(job.grant.policy.target, 0, 16);
	if (!strcmp(mode, "loop-ready-receive-invalid-mask")) job.grant.policy.allowed = 0x80;
	if (!strcmp(mode, "loop-ready-receive-invalid-default")) memset(&job.grant.policy, 0, sizeof job.grant.policy);
	bool setup_fault = !strcmp(mode, "loop-ready-receive-watch-setup");
#ifdef STING_VMRECEIVE_TEST_FAULTS
	if (setup_fault) st_test_vmreceive_watch_fault(1);
	if (!strcmp(mode, "loop-ready-receive-watch-again")) st_test_vmreceive_watch_fault(2);
#else
	if (setup_fault || !strcmp(mode, "loop-ready-receive-watch-again")) { st_vmreceive_free(r); return 1; }
#endif
	job.pending = st_vmreceive_start(loop, r, &job.grant, deadline, request_done, &job);
	if (invalid || setup_fault) return !job.pending && job.calls == 0 && fcntl(3, F_GETFD) < 0 && errno == EBADF ? 0 : 1;
	if (!job.pending) return 1;
	bool cancel = !strcmp(mode, "loop-ready-receive-cancel");
	if (cancel) {
		st_loop_timer(loop, 20000000, cancel_request, &job);
		st_loop_timer(loop, 5100000000LL, stop_loop, NULL);
	}
	int64_t start = st_mono_ns();
	int ran = st_loop_run(loop);
	bool closed = fcntl(3, F_GETFD) < 0 && errno == EBADF;
	int result = ran || job.failed || !closed;
	if (cancel) result |= job.calls != 0;
	else if (!strncmp(mode, "loop-ready-receive-many", 23)) result |= job.accepted != 2 || job.calls != 3 || job.result != ST_VMRECEIVE_REJECTED;
	else if (strstr(mode, "expire") || strstr(mode, "deadline") || strstr(mode, "cap")) {
		result |= job.calls != 1 || job.result != ST_VMRECEIVE_EXPIRED;
		if (strstr(mode, "cap")) result |= st_mono_ns()-start < 4900000000LL;
		else result |= st_mono_ns()-start > 1000000000LL;
	} else result |= job.calls != 1 || job.result != ST_VMRECEIVE_REJECTED;
	if (job.first) {
		/* Views must survive decoder reuse and full transport cleanup. */
		st_vmrequest_exec *e = &job.first->request.body.exec;
		if (!strcmp(mode, "loop-ready-receive-many-large")) {
			result |= e->argc != 5 || e->argv[0].size != 1 || e->argv[0].data[0] != 'x' ||
				e->argv[4].size != 32719 || e->argv[4].data[32718] != 'x' || e->envc != 0 ||
				job.first->header.length != ST_VMREQUEST_PREFIX+ST_VMREQUEST_EXEC_MAX;
		} else result |= e->argc != 3 || e->argv[0].size != 9 || memcmp(e->argv[0].data, "/bin/echo", 9) ||
			e->envc != 2 || e->env[0].value.size != 3 || memcmp(e->env[0].value.data, "one", 3);
		st_buf encoded = {0};
		result |= st_vmrequest_encode(&encoded, &job.first->request) < 0 || encoded.n != job.first->header.length ||
			memcmp(encoded.p, job.first->payload, encoded.n);
		st_buf_free(&encoded); st_vmreceived_free(job.first);
	}
	st_vmreceive_pending_free(job.pending);
	/* Reuse the closed descriptor and run beyond the old receive deadline.
	 * A leaked watch/timer would touch freed pending or steal this event. */
	int pair[2]; loop_job reuse = {0};
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) < 0) return 1;
	if (pair[0] != 3 || st_loop_add_fd(loop, pair[0], ST_EV_READ, reuse_ready, &reuse) < 0 || write(pair[1], "x", 1) != 1) result = 1;
	st_loop_timer(loop, !strcmp(mode, "loop-ready-receive-many") ? 5100000000LL : 1000000, stop_loop, NULL);
	if (st_loop_run(loop) < 0 || reuse.reused != 1) result = 1;
	st_loop_del_fd(loop, pair[0]); close(pair[0]); close(pair[1]);
	return result;
}

typedef struct {
	st_vmreceive_pending *pending;
	st_vmreceive *receiver;
	st_vmreceived *request;
} control_job;
static void control_received(st_loop *loop, enum st_vmreceive_result result,
	st_vmreceive *receiver, st_vmreceived *request, void *ud)
{
	control_job *job = ud;
	st_vmreceive_pending_free(job->pending); job->pending = NULL;
	if (result == ST_VMRECEIVE_REQUEST) { job->receiver = receiver; job->request = request; }
	st_loop_stop(loop);
}
/* Synthetic results only, through the actual request owner and reply codec.
 * This private blocking fixture is NOT a production reply sender/dispatcher. */
static int control_application(st_loop *loop, st_vmready_stream *stream, bool server, const char *mode)
{
	if (!server) { st_vmready_stream_free(stream); return 1; }
	st_vmtls *tls = stream->tls;
	control_job job = {.receiver = st_vmreceive_new(stream)};
	if (!job.receiver) { st_vmready_stream_free(stream); return 1; }
	st_vmreceive_grant grant = {.policy = {.allowed = ST_VMREQUEST_ALL, .contract = {ST_VM_REQUIRED, 1<<20, 128}}, .expires = st_mono_ns()+60000000000LL};
	memset(grant.policy.binding.session, 0x11, 16); memset(grant.policy.binding.incarnation, 0x22, 16);
	memset(grant.policy.target, 0x33, 16); memset(grant.policy.baseline, 0x66, 32);
	memset(grant.policy.project, 0x44, 32); memset(grant.policy.environment, 0x55, 32);
	unsigned rounds = !strcmp(mode, "loop-ready-control-twice") ? 2 : 1;
	uint64_t sequence = 2;
	int result = 1;
	for (unsigned round = 0; round < rounds; round++) {
		st_vmreceive *r = job.receiver; job.receiver = NULL;
		job.pending = st_vmreceive_start(loop, r, &grant, 0, control_received, &job);
		if (!job.pending || st_loop_run(loop) < 0 || !job.request || !job.receiver) goto done;
		if (job.request->header.request != round+1 || job.request->header.sequence != round+3) goto done;
		st_vmreply reply = {.binding = grant.policy.binding, .operation = job.request->request.operation, .phase = ST_VMREPLY_ACCEPTED};
		memcpy(reply.target, grant.policy.target, 16);
		uint8_t frames[2*(ST_VMWIRE_HEADER+ST_VMREPLY_SIZE)]; size_t off = 0;
		for (unsigned phase = 0; phase < 2; phase++) {
			if (phase) {
				reply.phase = ST_VMREPLY_COMPLETED; reply.outcome = ST_VMREPLY_SUCCESS;
				if (reply.operation == ST_VMREQUEST_DIFF) { memset(reply.manifest, 0x44, 32); reply.files = 3; reply.bytes = 4096; }
				if (!strcmp(mode, "loop-ready-control-duplicate")) { reply.phase = ST_VMREPLY_ACCEPTED; reply.outcome = 0; }
			}
			st_vmwire_header h = {ST_VMWIRE_REPLY, ST_VMREPLY_SIZE, 0, job.request->header.request, sequence++};
			if (st_vmwire_encode(frames+off, &h) < 0 || st_vmreply_encode(frames+off+ST_VMWIRE_HEADER, &reply) < 0) goto done;
			off += ST_VMWIRE_HEADER+ST_VMREPLY_SIZE;
		}
		if (!strcmp(mode, "loop-ready-control-fragment")) {
			for (size_t i = 0; i < off; i++) if (write_all(tls, frames+i, 1) < 0) goto done;
		} else if (write_all(tls, frames, off) < 0) goto done;
		st_vmreceived_free(job.request); job.request = NULL;
	}
	result = 0;
done:
	st_vmreceive_pending_free(job.pending); st_vmreceive_free(job.receiver); st_vmreceived_free(job.request);
	return result;
}

typedef struct {
	st_vmexchange_pending *pending;
	st_vmexchange_grant grant;
	st_vmrequest request;
	st_vmreply *first;
	const char *mode;
	int calls, completed, failed;
	uint8_t expected_operation;
	enum st_vmexchange_result result;
} exchange_job;
static void exchange_done(st_loop *loop, enum st_vmexchange_result result,
	st_vmexchange *exchange, st_vmreply *reply, void *ud)
{
	exchange_job *job = ud;
	job->calls++; job->result = result;
	st_vmexchange_pending *retained = !strcmp(job->mode, "loop-ready-exchange-retained") ? job->pending : NULL;
	if (!retained) st_vmexchange_pending_free(job->pending);
	job->pending = NULL;
	if (result == ST_VMEXCHANGE_COMPLETED) {
		job->completed++;
		if (!exchange || !reply || reply->phase != ST_VMREPLY_COMPLETED || reply->operation != job->expected_operation) job->failed = 1;
		if (!job->first) job->first = reply;
		else st_vmexchange_reply_free(reply);
		if (strstr(job->mode, "loop-ready-exchange-final-") == job->mode && !job->failed) {
			job->pending = st_vmexchange_start(loop, exchange, &job->grant, &job->request, 0, exchange_done, job);
			if (job->pending) {
				job->failed = 1; st_vmexchange_pending_free(job->pending); job->pending = NULL;
			}
			st_loop_stop(loop); return;
		}
		if ((!strcmp(job->mode, "loop-ready-exchange-twice") || !strcmp(job->mode, "loop-ready-exchange-late") || retained) && job->completed < 2 && !job->failed) {
			job->pending = st_vmexchange_start(loop, exchange, &job->grant, &job->request, 0, exchange_done, job);
			st_vmexchange_cancel(retained); st_vmexchange_cancel(retained); st_vmexchange_pending_free(retained); retained = NULL;
			if (job->pending) return;
			job->failed = 1;
		} else st_vmexchange_free(exchange);
	} else if (exchange || reply) job->failed = 1;
	st_vmexchange_cancel(retained); st_vmexchange_cancel(retained); st_vmexchange_pending_free(retained);
	st_loop_stop(loop);
}
static void cancel_exchange(st_loop *loop, void *ud)
{
	(void)loop; exchange_job *job = ud;
	st_vmexchange_cancel(job->pending); st_vmexchange_cancel(job->pending);
	st_vmexchange_pending_free(job->pending); job->pending = NULL;
}
static int client_exchange_application(st_loop *loop, st_vmready_stream *stream, bool server, const char *mode)
{
	if (server) { st_vmready_stream_free(stream); return 1; }
	if (stream->decoder.version != 1) { st_vmready_stream_free(stream); return 1; }
	const uint8_t versions[] = {0, 2, 255};
	for (size_t i = 0; i < sizeof versions; i++) {
		stream->decoder.version = versions[i];
		st_vmexchange *bad = st_vmexchange_new(stream);
		if (bad) { st_vmexchange_free(bad); return 1; }
	}
	stream->decoder.version = 1;
	st_vmready_stream copy = *stream, fabricated = {0};
	if (st_vmexchange_new(&copy) || st_vmexchange_new(&fabricated)) return 1;
	st_vmexchange *c = st_vmexchange_new(stream);
	if (!c) { st_vmready_stream_free(stream); return 1; }
	if (st_vmexchange_new(stream)) { st_vmexchange_free(c); return 1; }
	exchange_job job = {.mode = mode};
	st_vmrequest_policy *p = &job.grant.request.policy;
	memset(p->binding.session, 0x11, 16); memset(p->binding.incarnation, 0x22, 16);
	memset(p->target, 0x33, 16); memset(p->project, 0x44, 32); memset(p->environment, 0x55, 32); memset(p->baseline, 0x66, 32);
	p->allowed = ST_VMREQUEST_ALL; p->contract = (st_vmhello_contract){ST_VM_REQUIRED, 1<<20, 128};
	job.grant.request.expires = st_mono_ns()+60000000000LL; job.grant.max_files = 3; job.grant.max_bytes = 4096;
	job.request.binding = p->binding; memcpy(job.request.target, p->target, 16); job.request.operation = ST_VMREQUEST_DESTROY;
	if (!strcmp(mode, "loop-ready-exchange-create")) {
		job.request.operation = ST_VMREQUEST_CREATE;
		memcpy(job.request.body.create.project, p->project, 32); memcpy(job.request.body.create.environment, p->environment, 32);
		job.request.body.create.contract = p->contract;
	}
	if (!strcmp(mode, "loop-ready-exchange-diff") || !strcmp(mode, "loop-ready-exchange-budget")) {
		job.request.operation = ST_VMREQUEST_DIFF; memcpy(job.request.body.baseline, p->baseline, 32);
		if (!strcmp(mode, "loop-ready-exchange-budget")) job.grant.max_files = 2;
	}
	bool invalid = !strncmp(mode, "loop-ready-exchange-invalid", 27);
	if (!strcmp(mode, "loop-ready-exchange-invalid")) p->binding.session[0] ^= 1;
	if (!strcmp(mode, "loop-ready-exchange-invalid-expiry")) job.grant.request.expires = 0;
	if (!strcmp(mode, "loop-ready-exchange-invalid-exec")) {
		job.request.operation = ST_VMREQUEST_EXEC;
		job.request.body.exec = (st_vmrequest_exec){.input = 1, .output = 2, .error = 3, .argc = 1};
		job.request.body.exec.argv[0] = (st_vmrequest_bytes){(const uint8_t *)"/bin/sh", 7};
	}
	if (!strcmp(mode, "loop-ready-exchange-invalid-budget")) job.grant.max_bytes = UINT64_MAX;
	job.expected_operation = job.request.operation;
	int64_t deadline = 0;
	if (!strcmp(mode, "loop-ready-exchange-expired")) job.grant.request.expires = st_mono_ns()-1;
	if (!strcmp(mode, "loop-ready-exchange-expiry")) job.grant.request.expires = st_mono_ns()+100000000;
	if (!strcmp(mode, "loop-ready-exchange-deadline")) deadline = st_mono_ns()+100000000;
	bool write_stall = !strcmp(mode, "loop-ready-exchange-write-stall") || !strcmp(mode, "loop-ready-exchange-write-cancel");
	if (write_stall) {
		/* Test-only kernel saturation after hello. Go deliberately never reads
		 * this stream again; no plaintext preamble is treated as a VM frame.
		 * Filling raw fd avoids creating an unrelated pending SSL_write retry. */
		uint8_t junk[8192] = {0}; bool full = false;
		int flags = 0;
#ifdef MSG_NOSIGNAL
		flags |= MSG_NOSIGNAL;
#endif
		for (size_t total = 0; total < 64u*1024u*1024u;) {
			ssize_t n = send(3, junk, sizeof junk, flags);
			if (n < 0 && errno == EINTR) continue;
			if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) { full = true; break; }
			if (n <= 0) break;
			total += (size_t)n;
		}
		if (!full) { st_vmexchange_free(c); return 1; }
	}
	bool setup_fault = !strcmp(mode, "loop-ready-exchange-watch-setup") || strstr(mode, "loop-ready-exchange-exhaust-") == mode;
#ifdef STING_VMEXCHANGE_TEST_FAULTS
	if (!strcmp(mode, "loop-ready-exchange-watch-setup")) st_test_vmexchange_fault(1, 0);
	if (!strcmp(mode, "loop-ready-exchange-watch-again")) st_test_vmexchange_fault(2, 0);
	if (!strcmp(mode, "loop-ready-exchange-write-partial")) st_test_vmexchange_fault(0, 1);
	if (!strcmp(mode, "loop-ready-exchange-write-zero")) st_test_vmexchange_fault(0, 2);
	if (!strcmp(mode, "loop-ready-exchange-write-over")) st_test_vmexchange_fault(0, 3);
	if (!strcmp(mode, "loop-ready-exchange-write-error")) st_test_vmexchange_fault(0, 4);
	if (!strcmp(mode, "loop-ready-exchange-exhaust-id")) st_test_vmexchange_exhaust(c, 1);
	if (!strcmp(mode, "loop-ready-exchange-exhaust-tx")) st_test_vmexchange_exhaust(c, 2);
	if (!strcmp(mode, "loop-ready-exchange-exhaust-rx")) st_test_vmexchange_exhaust(c, 3);
	if (!strcmp(mode, "loop-ready-exchange-final-id")) st_test_vmexchange_final(c, 1);
	if (!strcmp(mode, "loop-ready-exchange-final-tx")) st_test_vmexchange_final(c, 2);
	if (!strcmp(mode, "loop-ready-exchange-final-rx")) st_test_vmexchange_final(c, 3);
#else
	if (setup_fault || strstr(mode, "loop-ready-exchange-final-") == mode || (strstr(mode, "loop-ready-exchange-write-") == mode && !write_stall) || !strcmp(mode, "loop-ready-exchange-watch-again")) {
		st_vmexchange_free(c); return 1;
	}
#endif
	job.pending = st_vmexchange_start(loop, c, &job.grant, &job.request, deadline, exchange_done, &job);
	if (invalid || setup_fault) {
		bool ok = !job.pending && job.calls == 0 && fcntl(3, F_GETFD) < 0 && errno == EBADF;
		st_vmexchange_pending_free(job.pending); return ok ? 0 : 1;
	}
	if (!job.pending) return 1;
	if (!strcmp(mode, "loop-ready-exchange-input-owned")) {
		/* Production start must already have copied/encoded every borrowed
		 * request/grant field; poison the caller's entire objects before IO. */
		memset(&job.request, 0xa5, sizeof job.request); memset(&job.grant, 0xa5, sizeof job.grant);
	}
	bool immediate = !strcmp(mode, "loop-ready-exchange-cancel-immediate");
	bool cancel = !strcmp(mode, "loop-ready-exchange-cancel") || !strcmp(mode, "loop-ready-exchange-write-cancel") || immediate;
	if (cancel) {
		if (immediate) cancel_exchange(loop, &job);
		else st_loop_timer(loop, 20000000, cancel_exchange, &job);
		st_loop_timer(loop, immediate ? 1000000 : 5100000000LL, stop_loop, NULL);
	}
	int64_t start = st_mono_ns();
	int ran = st_loop_run(loop), result = ran || job.failed || fcntl(3, F_GETFD) >= 0 || errno != EBADF;
	if (cancel) result |= job.calls != 0;
	else if (strstr(mode, "expired") || strstr(mode, "expiry") || strstr(mode, "deadline") || strstr(mode, "cap") || write_stall) {
		result |= job.calls != 1 || job.completed != 0 || job.result != ST_VMEXCHANGE_EXPIRED;
		if (strstr(mode, "cap") || write_stall) result |= st_mono_ns()-start < 4900000000LL;
		else result |= st_mono_ns()-start > 1000000000LL;
	} else if (!strcmp(mode, "loop-ready-exchange-late")) {
		result |= job.calls != 2 || job.completed != 1 || job.result != ST_VMEXCHANGE_REJECTED;
	} else {
		bool ok = !strcmp(mode, "loop-ready-exchange-twice") || !strcmp(mode, "loop-ready-exchange-retained") || !strcmp(mode, "loop-ready-exchange-direct") ||
			!strcmp(mode, "loop-ready-exchange-fragment") || !strcmp(mode, "loop-ready-exchange-create") ||
			!strcmp(mode, "loop-ready-exchange-diff") || !strcmp(mode, "loop-ready-exchange-rejected") || !strcmp(mode, "loop-ready-exchange-input-owned") || !strcmp(mode, "loop-ready-exchange-write-partial") || strstr(mode, "loop-ready-exchange-final-") == mode;
		result |= job.result != (ok ? ST_VMEXCHANGE_COMPLETED : ST_VMEXCHANGE_REJECTED);
		result |= job.completed != (ok ? ((!strcmp(mode, "loop-ready-exchange-twice") || !strcmp(mode, "loop-ready-exchange-retained")) ? 2 : 1) : 0);
	}
	if (job.first) {
		result |= job.first->phase != ST_VMREPLY_COMPLETED || job.first->operation != job.expected_operation;
		if (!strcmp(mode, "loop-ready-exchange-diff")) result |= job.first->files != 3 || job.first->bytes != 4096 || job.first->manifest[0] != 0x44;
		if (!strcmp(mode, "loop-ready-exchange-rejected")) result |= job.first->outcome != ST_VMREPLY_REJECTED;
		st_vmexchange_reply_free(job.first);
	}
	st_vmexchange_pending_free(job.pending);
	int pair[2]; loop_job reuse = {0};
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) < 0) return 1;
	if (pair[0] != 3 || st_loop_add_fd(loop, pair[0], ST_EV_READ, reuse_ready, &reuse) < 0 || write(pair[1], "x", 1) != 1) result = 1;
	st_loop_timer(loop, !strcmp(mode, "loop-ready-exchange-twice") ? 5100000000LL : 1000000, stop_loop, NULL);
	if (st_loop_run(loop) < 0 || reuse.reused != 1) result = 1;
	st_loop_del_fd(loop, pair[0]); close(pair[0]); close(pair[1]);
	return result;
}

typedef struct {
	st_vmrespond_pending *pending;
	st_vmrespond *idle;
	st_vmrespond_grant grant;
	st_vmreceived *first;
	st_vmreply reply;
	const char *mode;
	uint8_t operation;
	int stage, requests, sent, completed, failed, calls;
	bool setup_rejected, final_fenced;
	enum st_vmrespond_result result;
} respond_job;
static void respond_done(st_loop *, enum st_vmrespond_result, st_vmrespond *, st_vmreceived *, void *);
static void cancel_response(st_loop *loop, void *ud)
{
	(void)loop; respond_job *job = ud;
	st_vmrespond_cancel(job->pending); st_vmrespond_cancel(job->pending);
	st_vmrespond_pending_free(job->pending); job->pending = NULL;
}
static bool saturate_response(void)
{
	uint8_t junk[8192] = {0}; int flags = 0;
#ifdef MSG_NOSIGNAL
	flags |= MSG_NOSIGNAL;
#endif
	for (size_t total = 0; total < 64u*1024u*1024u;) {
		ssize_t n = send(3, junk, sizeof junk, flags);
		if (n < 0 && errno == EINTR) continue;
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return true;
		if (n <= 0) return false;
		total += (size_t)n;
	}
	return false;
}
static void make_response(respond_job *job, bool completed)
{
	job->reply = (st_vmreply){.operation = job->operation, .phase = completed ? ST_VMREPLY_COMPLETED : ST_VMREPLY_ACCEPTED,
		.outcome = completed ? ST_VMREPLY_SUCCESS : 0};
	memset(job->reply.binding.session, 0x11, 16); memset(job->reply.binding.incarnation, 0x22, 16); memset(job->reply.target, 0x33, 16);
	if (completed && job->operation == ST_VMREQUEST_DIFF) { memset(job->reply.manifest, 0x44, 32); job->reply.files = 3; job->reply.bytes = 4096; }
	if (completed && !strcmp(job->mode, "loop-ready-respond-rejected")) job->reply.outcome = ST_VMREPLY_REJECTED;
}
static bool start_response(st_loop *loop, st_vmrespond *server, respond_job *job, bool completed)
{
	make_response(job, completed); job->stage = completed ? 2 : 1;
	if (!strcmp(job->mode, "loop-ready-respond-target")) job->reply.target[0] ^= 1;
	if (!strcmp(job->mode, "loop-ready-respond-binding")) job->reply.binding.incarnation[0] ^= 1;
	if (!strcmp(job->mode, "loop-ready-respond-operation")) job->reply.operation = ST_VMREQUEST_CREATE;
	if (completed && !strcmp(job->mode, "loop-ready-respond-budget")) job->reply.files++;
	int64_t deadline = !strcmp(job->mode, "loop-ready-respond-send-deadline") ? st_mono_ns()+100000000 : 0;
	job->pending = st_vmrespond_send(loop, server, &job->reply, deadline, respond_done, job);
	if (!job->pending) { job->setup_rejected = true; st_loop_stop(loop); return false; }
	if (!strcmp(job->mode, "loop-ready-respond-input-owned")) memset(&job->reply, 0xa5, sizeof job->reply);
	return true;
}
static void delayed_response(st_loop *loop, void *ud)
{
	respond_job *job = ud; st_vmrespond *s = job->idle; job->idle = NULL;
	/* A caller cannot renew the private expiry by changing its grant object. */
	job->grant.request.expires = st_mono_ns()+60000000000LL;
	start_response(loop, s, job, true);
}
static void respond_done(st_loop *loop, enum st_vmrespond_result result,
	st_vmrespond *server, st_vmreceived *request, void *ud)
{
	respond_job *job = ud; job->result = result; job->calls++;
	st_vmrespond_pending *retained = !strcmp(job->mode, "loop-ready-respond-retained") ? job->pending : NULL;
	if (!retained) st_vmrespond_pending_free(job->pending);
	job->pending = NULL;
	if (result == ST_VMRESPOND_REQUEST) {
		job->requests++;
		uint64_t id = !strcmp(job->mode, "loop-ready-respond-final-id") ? UINT64_MAX : (uint64_t)job->requests;
		uint64_t sequence = !strcmp(job->mode, "loop-ready-respond-final-rx") ? UINT64_MAX : (uint64_t)job->requests+2;
		if (!server || !request || request->header.request != id || request->header.sequence != sequence ||
		    request->request.operation != job->operation) job->failed = 1;
		if (!job->first && strcmp(job->mode, "loop-ready-respond-input-owned")) job->first = request;
		else st_vmreceived_free(request);
		if (job->failed) { st_vmrespond_free(server); st_vmrespond_pending_free(retained); st_loop_stop(loop); return; }
		if (!strcmp(job->mode, "loop-ready-respond-send-expired")) {
			job->idle = server; st_loop_timer(loop, 150000000, delayed_response, job); return;
		}
		bool stalled = !strcmp(job->mode, "loop-ready-respond-send-cap") || !strcmp(job->mode, "loop-ready-respond-send-cancel") || !strcmp(job->mode, "loop-ready-respond-watch-again") ||
			!strcmp(job->mode, "loop-ready-respond-send-deadline") || !strcmp(job->mode, "loop-ready-respond-send-expiry");
		if (stalled) {
			/* Test-only raw kernel saturation; the Go peer deliberately stops
			 * reading this stream after its valid request. No preamble is parsed. */
			if (!saturate_response()) { job->failed = 1; st_vmrespond_free(server); st_loop_stop(loop); return; }
			if (!start_response(loop, server, job, true)) return;
			if (!strcmp(job->mode, "loop-ready-respond-send-cancel")) {
				st_loop_timer(loop, 20000000, cancel_response, job); st_loop_timer(loop, 5100000000LL, stop_loop, NULL);
			}
			return;
		}
		if (!strcmp(job->mode, "loop-ready-respond-next-before-completed")) {
			job->pending = st_vmrespond_receive(loop, server, &job->grant, 0, respond_done, job);
			job->setup_rejected = !job->pending;
			if (job->pending) { job->failed = 1; st_vmrespond_pending_free(job->pending); job->pending = NULL; }
			st_loop_stop(loop); return;
		}
		start_response(loop, server, job, !strcmp(job->mode, "loop-ready-respond-direct") || !strcmp(job->mode, "loop-ready-respond-input-owned") || !strcmp(job->mode, "loop-ready-respond-extra-completed") || strstr(job->mode, "loop-ready-respond-final-") == job->mode);
		st_vmrespond_cancel(retained); st_vmrespond_cancel(retained); st_vmrespond_pending_free(retained);
		return;
	}
	if (result == ST_VMRESPOND_SENT) {
		job->sent++;
		if (!server || request) job->failed = 1;
		if (!job->failed && job->stage == 1) {
			if (!strcmp(job->mode, "loop-ready-respond-duplicate")) { start_response(loop, server, job, false); return; }
			start_response(loop, server, job, true);
			st_vmrespond_cancel(retained); st_vmrespond_cancel(retained); st_vmrespond_pending_free(retained); return;
		}
		job->completed++;
		if (!job->failed && !strcmp(job->mode, "loop-ready-respond-extra-completed")) {
			make_response(job, true);
			job->pending = st_vmrespond_send(loop, server, &job->reply, 0, respond_done, job);
			job->setup_rejected = !job->pending;
			if (job->pending) { job->failed = 1; st_vmrespond_pending_free(job->pending); job->pending = NULL; }
			st_loop_stop(loop); return;
		}
		if (!job->failed && strstr(job->mode, "loop-ready-respond-final-") == job->mode) {
			job->pending = st_vmrespond_receive(loop, server, &job->grant, 0, respond_done, job);
			job->final_fenced = !job->pending;
			if (job->pending) { job->failed = 1; st_vmrespond_pending_free(job->pending); job->pending = NULL; }
			st_loop_stop(loop); return;
		}
		if (!job->failed && (!strcmp(job->mode, "loop-ready-respond-twice") || retained) && job->completed < 2) {
			job->stage = 0; job->pending = st_vmrespond_receive(loop, server, &job->grant, 0, respond_done, job);
			st_vmrespond_cancel(retained); st_vmrespond_cancel(retained); st_vmrespond_pending_free(retained); retained = NULL;
			if (job->pending) return;
			job->failed = 1;
		} else st_vmrespond_free(server);
	} else if (server || request) job->failed = 1;
	st_vmrespond_cancel(retained); st_vmrespond_cancel(retained); st_vmrespond_pending_free(retained);
	st_loop_stop(loop);
}
static int respond_application(st_loop *loop, st_vmready_stream *stream, bool server, const char *mode)
{
	if (!server) {
		st_vmrespond *bad = st_vmrespond_new(stream);
		bool ok = !bad && st_vmtls_authenticated_fd(stream->tls) >= 0;
		if (bad) st_vmrespond_free(bad); else st_vmready_stream_free(stream);
		return !strcmp(mode, "loop-ready-respond-wrong-role") && ok ? 0 : 1;
	}
	if (stream->decoder.version != 1) { st_vmready_stream_free(stream); return 1; }
	const uint8_t versions[] = {0, 2, 255};
	for (size_t i = 0; i < sizeof versions; i++) {
		stream->decoder.version = versions[i];
		st_vmrespond *bad = st_vmrespond_new(stream);
		if (bad) { st_vmrespond_free(bad); return 1; }
	}
	stream->decoder.version = 1;
	st_vmready_stream copy = *stream, fabricated = {0};
	if (st_vmrespond_new(&copy) || st_vmrespond_new(&fabricated)) return 1;
	st_vmrespond *s = st_vmrespond_new(stream);
	if (!s) { st_vmready_stream_free(stream); return 1; }
	if (st_vmrespond_new(stream)) { st_vmrespond_free(s); return 1; }
	respond_job job = {.mode = mode, .operation = ST_VMREQUEST_DESTROY};
	st_vmrequest_policy *p = &job.grant.request.policy;
	memset(p->binding.session, 0x11, 16); memset(p->binding.incarnation, 0x22, 16); memset(p->target, 0x33, 16);
	memset(p->project, 0x44, 32); memset(p->environment, 0x55, 32); memset(p->baseline, 0x66, 32);
	p->allowed = ST_VMREQUEST_ALL; p->contract = (st_vmhello_contract){ST_VM_REQUIRED, 1<<20, 128};
	job.grant.request.expires = st_mono_ns()+60000000000LL; job.grant.max_files = 3; job.grant.max_bytes = 4096;
	if (!strcmp(mode, "loop-ready-respond-create")) job.operation = ST_VMREQUEST_CREATE;
	if (!strcmp(mode, "loop-ready-respond-diff") || !strcmp(mode, "loop-ready-respond-budget")) job.operation = ST_VMREQUEST_DIFF;
	if (!strcmp(mode, "loop-ready-respond-no-request")) {
		make_response(&job, true);
		job.pending = st_vmrespond_send(loop, s, &job.reply, 0, respond_done, &job);
		bool ok = !job.pending && job.calls == 0 && fcntl(3, F_GETFD) < 0 && errno == EBADF;
		st_vmrespond_pending_free(job.pending); return ok ? 0 : 1;
	}
	bool invalid = strstr(mode, "loop-ready-respond-invalid") == mode;
	if (!strcmp(mode, "loop-ready-respond-invalid-expiry")) job.grant.request.expires = 0;
	if (!strcmp(mode, "loop-ready-respond-invalid-contract")) p->contract.memory++;
	if (!strcmp(mode, "loop-ready-respond-invalid-budget")) job.grant.max_files = UINT64_MAX;
	if (!strcmp(mode, "loop-ready-respond-invalid-mask")) p->allowed = 0;
#ifdef STING_VMRESPOND_TEST_FAULTS
	if (!strcmp(mode, "loop-ready-respond-watch-setup")) st_test_vmrespond_fault(1, 0);
	if (!strcmp(mode, "loop-ready-respond-watch-again")) st_test_vmrespond_fault(2, 0);
	if (!strcmp(mode, "loop-ready-respond-write-partial")) st_test_vmrespond_fault(0, 1);
	if (!strcmp(mode, "loop-ready-respond-write-zero")) st_test_vmrespond_fault(0, 2);
	if (!strcmp(mode, "loop-ready-respond-write-over")) st_test_vmrespond_fault(0, 3);
	if (!strcmp(mode, "loop-ready-respond-write-error")) st_test_vmrespond_fault(0, 4);
	if (!strcmp(mode, "loop-ready-respond-exhaust-tx")) st_test_vmrespond_counter(s, 1);
	if (!strcmp(mode, "loop-ready-respond-exhaust-id")) st_test_vmrespond_counter(s, 2);
	if (!strcmp(mode, "loop-ready-respond-exhaust-rx")) st_test_vmrespond_counter(s, 3);
	if (!strcmp(mode, "loop-ready-respond-final-tx") || !strcmp(mode, "loop-ready-respond-accepted-final")) st_test_vmrespond_counter(s, 4);
	if (!strcmp(mode, "loop-ready-respond-final-rx")) st_test_vmrespond_counter(s, 5);
#endif
	if (!strcmp(mode, "loop-ready-respond-send-expired") || !strcmp(mode, "loop-ready-respond-send-expiry") || !strcmp(mode, "loop-ready-respond-receive-expiry")) job.grant.request.expires = st_mono_ns()+100000000;
	int64_t deadline = !strcmp(mode, "loop-ready-respond-receive-deadline") ? st_mono_ns()+100000000 : 0;
	job.pending = st_vmrespond_receive(loop, s, &job.grant, deadline, respond_done, &job);
	if (invalid || strstr(mode, "loop-ready-respond-exhaust-") == mode) {
		bool ok = !job.pending && job.calls == 0 && fcntl(3, F_GETFD) < 0 && errno == EBADF;
		st_vmrespond_pending_free(job.pending); return ok ? 0 : 1;
	}
	if (!job.pending) return 1;
	if (!strcmp(mode, "loop-ready-respond-input-owned")) memset(&job.grant, 0xa5, sizeof job.grant);
	bool receive_cancel = !strcmp(mode, "loop-ready-respond-receive-cancel") || !strcmp(mode, "loop-ready-respond-cancel-immediate");
	if (receive_cancel) {
		if (!strcmp(mode, "loop-ready-respond-cancel-immediate")) cancel_response(loop, &job);
		else st_loop_timer(loop, 20000000, cancel_response, &job);
		st_loop_timer(loop, !strcmp(mode, "loop-ready-respond-cancel-immediate") ? 1000000 : 5100000000LL, stop_loop, NULL);
	}
	int64_t start = st_mono_ns();
	int ran = st_loop_run(loop);
	bool bad = !strcmp(mode, "loop-ready-respond-target") || !strcmp(mode, "loop-ready-respond-binding") || !strcmp(mode, "loop-ready-respond-operation") ||
		!strcmp(mode, "loop-ready-respond-budget") || !strcmp(mode, "loop-ready-respond-next-before-completed") || !strcmp(mode, "loop-ready-respond-duplicate") ||
		!strcmp(mode, "loop-ready-respond-watch-setup") || !strcmp(mode, "loop-ready-respond-accepted-final");
	int result = ran || job.failed || !((fcntl(3, F_GETFD) < 0) && errno == EBADF);
	if (receive_cancel || !strcmp(mode, "loop-ready-respond-send-cancel")) result |= job.completed != 0 || job.result == ST_VMRESPOND_SENT || job.calls != (receive_cancel ? 0 : 1);
	else if (strstr(mode, "-expiry") || strstr(mode, "-expired") || strstr(mode, "-deadline") || strstr(mode, "-cap")) {
		result |= job.result != ST_VMRESPOND_EXPIRED || job.completed != 0 || job.sent != 0;
		if (strstr(mode, "-cap")) result |= st_mono_ns()-start < 4900000000LL;
		else result |= st_mono_ns()-start > 1000000000LL;
	} else if (!strcmp(mode, "loop-ready-respond-exec") || !strcmp(mode, "loop-ready-respond-receive-eof") || !strcmp(mode, "loop-ready-respond-receive-truncated")) result |= job.result != ST_VMRESPOND_REJECTED || job.requests != 0 || job.calls != 1;
	else if (!strcmp(mode, "loop-ready-respond-watch-again") || !strcmp(mode, "loop-ready-respond-write-zero") || !strcmp(mode, "loop-ready-respond-write-over") || !strcmp(mode, "loop-ready-respond-write-error")) {
		result |= job.result != ST_VMRESPOND_REJECTED || job.sent != 0 || job.completed != 0;
	}
	else if (bad) result |= !job.setup_rejected || job.completed != 0 || job.sent != ((!strcmp(mode, "loop-ready-respond-budget") || !strcmp(mode, "loop-ready-respond-duplicate")) ? 1 : 0);
	else result |= job.result != ST_VMRESPOND_SENT || job.completed != ((!strcmp(mode, "loop-ready-respond-twice") || !strcmp(mode, "loop-ready-respond-retained")) ? 2 : 1);
	if (!strcmp(mode, "loop-ready-respond-extra-completed")) result |= !job.setup_rejected || job.sent != 1;
	if (strstr(mode, "loop-ready-respond-final-") == mode) result |= !job.final_fenced;
	if (job.first) { result |= job.first->request.operation != job.operation || job.first->header.request != (!strcmp(mode, "loop-ready-respond-final-id") ? UINT64_MAX : 1); st_vmreceived_free(job.first); }
	st_vmrespond_pending_free(job.pending); st_vmrespond_free(job.idle);
	int pair[2]; loop_job reuse = {0};
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) < 0) return 1;
	if (pair[0] != 3 || st_loop_add_fd(loop, pair[0], ST_EV_READ, reuse_ready, &reuse) < 0 || write(pair[1], "x", 1) != 1) result = 1;
	st_loop_timer(loop, !strcmp(mode, "loop-ready-respond-twice") ? 5100000000LL : 1000000, stop_loop, NULL);
	if (st_loop_run(loop) < 0 || reuse.reused != 1) result = 1;
	st_loop_del_fd(loop, pair[0]); close(pair[0]); close(pair[1]);
	return result;
}

/* Synthetic profiles only. This composes the real owning TLS/hello loop
 * adapters, not production bootstrap, attestation or authorized operations. */
static int negotiate_loop(st_vmtls *tls, bool server, const char *mode)
{
	st_loop *loop = st_loop_new();
	ready_job job = {.retain = !strcmp(mode, "loop-ready-data")};
	st_vmhello_binding binding;
	memset(binding.session, 0x11, 16); memset(binding.incarnation, 0x22, 16);
	st_vmhello_contract contract = {ST_VM_REQUIRED, server ? 2<<20 : 1<<20, server ? 256 : 128};
	job.pending = st_vmready_start(loop, tls, server, &binding, &contract, hello_done, &job);
	if (!job.pending) { st_loop_free(loop); return 1; }
	bool cancel = !strcmp(mode, "loop-ready-cancel");
	if (cancel) {
		st_loop_timer(loop, 20000000, cancel_hello, &job);
		st_loop_timer(loop, 5100000000LL, stop_loop, NULL);
	}
	int ran = st_loop_run(loop), result = 1;
	if (cancel) {
		result = ran == 0 && job.calls == 0 && !job.stream && fcntl(3, F_GETFD) == -1 && errno == EBADF ? 0 : 1;
	} else if (!strcmp(mode, "loop-ready-deadline") || !strcmp(mode, "loop-ready-reject")) {
		enum st_vmready_result expected = !strcmp(mode, "loop-ready-deadline") ? ST_VMREADY_EXPIRED : ST_VMREADY_REJECTED;
		result = ran == 0 && job.calls == 1 && job.result == expected && !job.stream &&
			fcntl(3, F_GETFD) == -1 && errno == EBADF ? 0 : 1;
	} else if (ran == 0 && job.calls == 1 && job.result == ST_VMREADY_READY && job.stream &&
		   job.stream->agreement.capabilities == ST_VM_REQUIRED && job.stream->agreement.memory == 1<<20 &&
		   job.stream->agreement.pids == 128 && job.stream->next_sequence == (server ? 2u : 3u)) {
		/* A completed handle no longer owns the transferred stream. */
		st_vmready_cancel(job.pending); st_vmready_cancel(job.pending);
		st_vmready_pending_free(job.pending); job.pending = NULL;
		/* The application may immediately register the transferred descriptor. */
		loop_job reuse = {0};
		if (st_loop_add_fd(loop, 3, ST_EV_READ, reuse_ready, &reuse) == 0) {
			st_loop_del_fd(loop, 3);
			puts("ready"); fflush(stdout); result = 0;
			if (!strcmp(mode, "loop-ready-data")) result = ready_application(job.stream, server) < 0 ? 1 : 0;
			if (!strcmp(mode, "loop-ready-requests")) result = send_requests(job.stream, server) < 0 ? 1 : 0;
			if (!strncmp(mode, "loop-ready-receive-", 19)) {
				result = receive_requests(loop, job.stream, mode); job.stream = NULL;
			}
			if (!strncmp(mode, "loop-ready-control-", 19)) {
				if (!strcmp(mode, "loop-ready-control-fragment") || !strcmp(mode, "loop-ready-control-duplicate")) {
					/* Deliberate scripted fragmentation/protocol-error producers. */
					result = control_application(loop, job.stream, server, mode);
				} else {
					const char *owned = !strcmp(mode, "loop-ready-control-twice") ? "loop-ready-respond-twice" :
						!strcmp(mode, "loop-ready-control-create") ? "loop-ready-respond-create" : "loop-ready-respond-diff";
					result = respond_application(loop, job.stream, server, owned);
				}
				job.stream = NULL;
			}
			if (!strncmp(mode, "loop-ready-respond-", 19)) {
				result = respond_application(loop, job.stream, server, mode); job.stream = NULL;
			}
			if (!strncmp(mode, "loop-ready-exchange-", 20)) {
				result = client_exchange_application(loop, job.stream, server, mode); job.stream = NULL;
			}
			if (!strcmp(mode, "loop-ready-cleanup")) {
				st_loop_timer(loop, 5100000000LL, stop_loop, NULL);
				if (st_loop_run(loop) != 0 || job.calls != 1) result = 1;
			}
		}
	}
	st_vmready_pending_free(job.pending);
	st_vmready_stream_free(job.stream);
	st_loop_free(loop);
	return result;
}

typedef struct {
	st_vmready2_pending *pending;
	st_vmready2_stream *stream;
	int calls;
	bool retain;
	enum st_vmready2_result result;
} ready2_job;

static void hello2_done(st_loop *loop, enum st_vmready2_result result, st_vmready2_stream *stream, void *ud)
{
	ready2_job *job = ud; job->calls++; job->result = result; job->stream = stream;
	if (!job->retain) { st_vmready2_pending_free(job->pending); job->pending = NULL; }
	st_loop_stop(loop);
}
static void cancel_hello2(st_loop *loop, void *ud)
{
	(void)loop; ready2_job *job = ud;
	st_vmready2_cancel(job->pending); st_vmready2_cancel(job->pending);
	st_vmready2_pending_free(job->pending); job->pending = NULL;
}
#ifdef STING_VMREADY2_TEST_FAULTS
static void cancel_final_hello2(st_loop *loop, void *ud)
{
	cancel_hello2(loop, ud); st_loop_stop(loop);
}
#endif

static st_vmhello2_contract hello2_profile(bool server)
{
	return (st_vmhello2_contract){{ST_VM_REQUIRED, server ? 2<<20 : 1<<20, server ? 256 : 128},
		{server ? ST_VMWINDOWS_MAX_BYTES : 131072, server ? ST_VMWINDOW_MAX : 65536, server ? ST_VMWINDOWS_MAX_CHANNELS : 3}};
}

static int ready2_claims(st_vmready2_stream *s, bool server)
{
	st_vmhello_binding b, before_b; st_vmhello2_contract c, before_c;
	memset(&b, 0xa5, sizeof b); memcpy(&before_b, &b, sizeof b);
	memset(&c, 0xa5, sizeof c); memcpy(&before_c, &c, sizeof c);
	st_vmready2_stream copy = *s, empty = {0};
	if (st_vmready2_claim(&copy, server, &b, &c) == 0 || st_vmready2_claim(&empty, server, &b, &c) == 0 ||
	    st_vmready2_claim(s, !server, &b, &c) == 0) return -1;
	for (unsigned field = 0; field < 12; field++) {
		st_vmready2_stream saved = *s;
		switch (field) {
		case 0: s->agreement.sandbox.memory++; break;
		case 1: s->agreement.sandbox.pids++; break;
		case 2: s->agreement.sandbox.capabilities ^= ST_VM_HOST_NO_SWAP; break;
		case 3: s->agreement.windows.aggregate_bytes++; break;
		case 4: s->agreement.windows.channel_bytes++; break;
		case 5: s->agreement.windows.channels++; break;
		case 6: s->next_sequence++; break;
		case 7: s->decoder.version = 1; break;
		case 8: s->decoder.version = 0; break;
		case 9: s->decoder.sequence.last++; break;
		case 10: s->decoder.failed = true; break;
		case 11: s->tls = NULL; break;
		}
		int result = st_vmready2_claim(s, server, &b, &c); *s = saved;
		if (!result || memcmp(&b, &before_b, sizeof b) || memcmp(&c, &before_c, sizeof c)) return -1;
	}
	if (st_vmready2_claim(s, server, &b, &c) < 0 || st_vmready2_claim(s, server, &b, &c) == 0 ||
	    b.session[0] != 0x11 || b.incarnation[0] != 0x22 || c.windows.channels != 3) return -1;
	return 0;
}

static int ready2_application(st_vmready2_stream *s, bool server)
{
	uint8_t raw[ST_VMWIRE_HEADER], data = 'x', incoming[ST_VMWIRE_HEADER]; size_t used;
	st_vmwire_header h = {server ? ST_VMWIRE_REPLY : ST_VMWIRE_REQUEST, 1, 0, 1, s->next_sequence};
	if (st_vmwire2_encode(raw, &h) < 0) return -1;
	if (!server && (write_all(s->tls, raw, sizeof raw) < 0 || write_all(s->tls, &data, 1) < 0)) return -1;
	if (read_exact(s->tls, incoming, sizeof incoming) < 0 || st_vmwire2_feed(&s->decoder, incoming, sizeof incoming, &used) != 0 || used != sizeof incoming ||
	    s->decoder.header.kind != (server ? ST_VMWIRE_REQUEST : ST_VMWIRE_REPLY) || s->decoder.header.length != 1 ||
	    s->decoder.header.request != 1 || s->decoder.header.channel != 0 || read_exact(s->tls, &data, 1) < 0 || data != 'x' ||
	    st_vmwire2_feed(&s->decoder, &data, 1, &used) != 1 || used != 1) return -1;
	return server ? (write_all(s->tls, raw, sizeof raw) < 0 || write_all(s->tls, &data, 1) < 0 ? -1 : 0) : 0;
}

static int bound_channels2(st_loop *loop, st_vmready2_stream **input, bool server, const char *mode)
{
	st_vmready2_stream *stream = *input; st_vmhello_binding binding;
	memset(binding.session, 0x11, 16); memset(binding.incarnation, 0x22, 16);
	st_vmready2_stream copy = *stream, empty = {0};
	if (st_vmchannels2_new(NULL, &binding, server) || st_vmchannels2_new(&empty, &binding, server) ||
	    st_vmchannels2_new(&copy, &binding, server) || st_vmchannels2_new(stream, NULL, server) ||
	    st_vmchannels2_new(stream, &binding, !server)) return 1;
	st_vmhello_binding wrong = binding; wrong.incarnation[0] ^= 1;
	if (st_vmchannels2_new(stream, &wrong, server)) return 1;
	for (unsigned field = 0; field < 7; field++) {
		st_vmready2_stream saved = *stream;
		if (field == 0) stream->agreement.windows.aggregate_bytes++;
		if (field == 1) stream->agreement.sandbox.memory++;
		if (field == 2) stream->next_sequence++;
		if (field == 3) stream->decoder.version = 1;
		if (field == 4) stream->decoder.sequence.last++;
		if (field == 5) stream->decoder.failed = true;
		if (field == 6) stream->tls = NULL;
		st_vmchannels2 *bad = st_vmchannels2_new(stream, &binding, server);
		if (bad) { *input = NULL; st_vmchannels2_free(bad); return 1; }
		*stream = saved;
	}
	if (fcntl(3, F_GETFD) < 0) return 1;
	st_vmwire_decoder previous = stream->decoder; st_vmtls *previous_tls = stream->tls;
	uint64_t previous_sequence = stream->next_sequence;
	st_vmchannels2 *s = st_vmchannels2_new(stream, &binding, server);
	if (!s) return 1;
	*input = NULL; int result = 1;
	if (s->stream != stream || s->stream->tls != previous_tls || s->stream->next_sequence != previous_sequence ||
	    s->stream->decoder.sequence.last != previous.sequence.last || s->stream->decoder.version != 2 ||
	    !s->stream->decoder.ready || s->stream->decoder.failed || s->stream->decoder.payload != previous.payload ||
	    s->stream->decoder.header_used != previous.header_used || s->stream->decoder.payload_used != previous.payload_used ||
	    s->stream->decoder.capacity != previous.capacity) goto done;
	if (st_vmchannels2_new(stream, &binding, server)) goto done; /* no duplicate owner */
	st_vmwindows_key key = {.binding = binding}; memset(key.target, 0x33, 16);
	st_vmwindows_channel lane = {1, 65536, ST_VMWINDOWS_RECEIVE};
	key.request = 1; lane.capacity++;
	st_vmadmit_usage usage;
	if (st_vmchannels2_reserve(s, &key, &lane, 1) == 0 || st_vmchannels2_get_usage(s, &usage) < 0 || usage.capacity_bytes || usage.channels || usage.failed) goto done;
	bool counted = strstr(mode, "count") != NULL;
	unsigned count = counted ? 3 : 2; uint64_t capacity = counted ? 3 : 131072;
	lane.capacity = counted ? 1 : 65536;
	for (unsigned i = 1; i <= count; i++) {
		key.request = lane.id = i;
		if (st_vmchannels2_reserve(s, &key, &lane, 1) < 0) goto done;
		if (st_vmchannels2_step(s, &key, i, ST_VMWINDOWS_RECEIVE_END, 0) < 0 ||
		    st_vmchannels2_step(s, &key, i, ST_VMWINDOWS_PREPARE_DRAINED, 0) < 0 ||
		    st_vmchannels2_step(s, &key, i, ST_VMWINDOWS_COMMIT_DRAINED, 0) < 0 || !st_vmchannels2_channels_settled(s, &key)) goto done;
	}
	key.request = lane.id = count+1; lane.capacity = 1;
	if (st_vmchannels2_reserve(s, &key, &lane, 1) == 0 || st_vmchannels2_get_usage(s, &usage) < 0 ||
	    usage.capacity_bytes != capacity || usage.channels != count || usage.failed || fcntl(3, F_GETFD) < 0) goto done;
	/* Private TEST access checks the unchanged continuous framing, not typed
	 * request/exec dispatch. No public raw stream or mutable ledger getter exists. */
	puts("bound"); fflush(stdout);
	if (ready2_application(s->stream, server) < 0) goto done;
	if (strstr(mode, "fence")) {
		key.request = 1;
		if (st_vmchannels2_step(s, &key, 1, ST_VMWINDOWS_PREPARE_DATA, 1) == 0) goto done;
	} else st_vmchannels2_close(s);
	if (st_vmchannels2_get_usage(s, &usage) < 0 || !usage.failed || usage.capacity_bytes != capacity ||
	    st_vmchannels2_reserve(s, &key, &lane, 1) == 0 || st_vmchannels2_channels_settled(s, &key) ||
	    fcntl(3, F_GETFD) != -1 || errno != EBADF) goto done;
	int pair[2]; loop_job reuse = {0};
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) < 0) goto done;
	st_vmchannels2_close(s); st_vmchannels2_close(s); st_vmchannels2_free(s); s = NULL;
	result = pair[0] != 3 || st_loop_add_fd(loop, pair[0], ST_EV_READ, reuse_ready, &reuse) < 0 || write(pair[1], "x", 1) != 1;
	st_loop_timer(loop, 1000000, stop_loop, NULL);
	if (st_loop_run(loop) < 0 || reuse.reused != 1 || fcntl(pair[0], F_GETFD) < 0) result = 1;
	st_loop_del_fd(loop, pair[0]); close(pair[0]); close(pair[1]);
done:
	st_vmchannels2_free(s); return result;
}

typedef struct {
	st_vmreceive2 *receiver;
	st_vmreceive2_pending *pending;
	st_vmreceived2 *receipt;
	enum st_vmreceive2_result result;
	unsigned calls;
	bool chain,chain_failed;
	st_vmreceive_grant next_grant;
	st_vmreceived2 *first;
	st_vmrequest2_reference first_reference;
} receive2_job;
static void receive2_done(st_loop *loop,enum st_vmreceive2_result result,st_vmreceive2 *receiver,st_vmreceived2 *receipt,void *ud)
{
	receive2_job *j=ud;j->calls++;j->result=result;j->receiver=receiver;j->receipt=receipt;
	st_vmreceive2_pending_free(j->pending);j->pending=NULL;
	if(j->chain && j->calls==1) {
		if(result!=ST_VMRECEIVE2_REFUSED || !receiver || !receipt) {j->chain_failed=true;st_loop_stop(loop);return;}
		j->first=receipt;j->first_reference=*st_vmreceived2_reference(receipt);j->receipt=NULL;j->receiver=NULL;
		j->pending=st_vmreceive2_start(loop,receiver,&j->next_grant,0,receive2_done,j);
		memset(&j->next_grant,0xa5,sizeof j->next_grant);
		if(j->pending)return;
		j->chain_failed=true;
	}
	st_loop_stop(loop);
}
static void receive2_stop(st_loop *loop,void *ud)
{
	receive2_job *j=ud;st_vmreceive2_cancel(j->pending);st_vmreceive2_cancel(j->pending);st_loop_stop(loop);
}
static int receive_requests2(st_loop *loop,st_vmready2_stream **input,bool server,const char *mode)
{
	st_vmhello_binding b;memset(b.session,0x11,16);memset(b.incarnation,0x22,16);
	st_vmchannels2 *s=st_vmchannels2_new(*input,&b,server);if(!s)return 1;*input=NULL;
	st_vmreceive2 *r=st_vmreceive2_new(s);
	if(!server) {int failed=r!=NULL || fcntl(3,F_GETFD)<0;st_vmreceive2_free(r);if(!r)st_vmchannels2_free(s);return failed;}
	if(!r) {st_vmchannels2_free(s);return 1;}
	if(st_vmreceive2_new(s)) {st_vmreceive2_free(r);return 1;} /* one-use claim */
	st_vmadmit *ledger=s->admission; /* private TEST snapshot, not a public API */
	st_vmreceive_grant g={.policy={.binding=b,.contract=s->contract.sandbox},.expires=st_mono_ns()+10000000000LL};
	memset(g.policy.target,0x33,16);
	receive2_job j={0};j.receiver=r;int result=1;
#ifdef STING_VMRECEIVE2_TEST_FAULTS
	extern void st_test_vmreceive2_watch_fault(unsigned);
	extern void st_test_vmreceive2_io_fault(unsigned);
	extern bool st_test_vmreceive2_io_observed(void);
	if(strstr(mode,"watch1"))st_test_vmreceive2_watch_fault(1);
	if(strstr(mode,"watch2"))st_test_vmreceive2_watch_fault(2);
	const char *faults[]={"late","fzero","ferror","fover","pzero","perror","pover","hasherr","chain"};
	for(unsigned k=0;k<sizeof faults/sizeof *faults;k++)if(strstr(mode,faults[k]))st_test_vmreceive2_io_fault(k+3);
#endif
	if(strstr(mode,"setup") || strstr(mode,"watch1")) {
		if(strstr(mode,"setup"))memset(g.policy.target,0,16);
		j.pending=st_vmreceive2_start(loop,j.receiver,&g,0,receive2_done,&j);j.receiver=NULL;
		result=j.pending || j.calls || fcntl(3,F_GETFD)!=-1 || errno!=EBADF;goto done;
	}
	puts("receiving");fflush(stdout);
	j.chain=strstr(mode,"chain")!=NULL;
	if(j.chain) {
		g.expires=st_mono_ns()+1000000000LL;
		j.next_grant=g;j.next_grant.policy.allowed=ST_VMREQUEST_ALL;
	}
	st_vmreceived2 *held=NULL;st_vmrequest2_reference saved={0};
	unsigned count=strstr(mode,"allow")?3:strstr(mode,"replay")?2:1;
	for(unsigned i=0;i<count;i++) {
		g.policy.allowed=(i || strstr(mode,"lateyes"))?ST_VMREQUEST_ALL:0;
		if(!j.chain)g.expires=st_mono_ns()+10000000000LL;
		if(strstr(mode,"expiry"))g.expires=st_mono_ns()+20000000;
		int64_t started=st_mono_ns();
		j.pending=st_vmreceive2_start(loop,j.receiver,&g,0,receive2_done,&j);j.receiver=NULL;
		memset(&g.policy,0xa5,sizeof g.policy); /* input policy must be copied */
		if(!j.pending)goto held_done;
		if(strstr(mode,"stop"))st_loop_timer(loop,20000000,receive2_stop,&j);
		if(st_loop_run(loop)<0)goto held_done;
		if(j.chain) {
			st_vmadmit_usage u;
			if(j.chain_failed || j.calls!=2 || j.result!=ST_VMRECEIVE2_PERMITTED || !j.receiver || !j.receipt || !j.first ||
			   st_vmreceived2_header(j.first)->request!=7 || st_vmreceived2_header(j.receipt)->request!=9 ||
			   st_vmreceived2_request(j.first) || !st_vmreceived2_request(j.receipt) ||
			   memcmp(st_vmreceived2_reference(j.first)->digest,j.first_reference.digest,32) ||
			   st_vmadmit_get_usage(ledger,&u)<0 || u.channels || u.requests || u.failed)goto held_done;
			puts("chained");result=0;goto held_done;
		}
		if(strstr(mode,"stop")) {
			if(j.calls || j.receiver || j.receipt || fcntl(3,F_GETFD)!=-1 || errno!=EBADF)goto held_done;
			puts("stopped");result=0;goto held_done;
		}
		if(j.calls!=i+1)goto held_done;
		if(strstr(mode,"expiry") || strstr(mode,"cap") || strstr(mode,"late")) {
			if(j.result!=ST_VMRECEIVE2_EXPIRED || j.receiver || j.receipt || (strstr(mode,"cap") && st_mono_ns()-started<4900000000LL))goto held_done;
			puts("expired");result=0;goto held_done;
		}
		if(strstr(mode,"preflight") || strstr(mode,"foreign") || strstr(mode,"watch2") || strstr(mode,"cut") || strstr(mode,"corpusbad") ||
		   strstr(mode,"fzero") || strstr(mode,"ferror") || strstr(mode,"fover") || strstr(mode,"pzero") ||
		   strstr(mode,"perror") || strstr(mode,"pover") || strstr(mode,"hasherr") || (strstr(mode,"replay") && i==1)) {
			if(j.result!=ST_VMRECEIVE2_REJECTED || j.receiver || j.receipt)goto held_done;
			puts("rejected");result=0;goto held_done;
		}
		if(!j.receiver || !j.receipt || j.result!=(i?ST_VMRECEIVE2_PERMITTED:ST_VMRECEIVE2_REFUSED))goto held_done;
		const st_vmrequest2_reference *ref=st_vmreceived2_reference(j.receipt);
		const st_vmwire_header *h=st_vmreceived2_header(j.receipt);
		if(!ref || !h || ref->key.request!=h->request || (!!st_vmreceived2_request(j.receipt))!=(i!=0))goto held_done;
		printf("%s:%llu:",i?"permitted":"refused",(unsigned long long)h->request);
		for(size_t k=0;k<32;k++) {printf("%02x",ref->digest[k]);}
		putchar('\n');fflush(stdout);
		st_vmadmit_usage u;
		if(st_vmadmit_get_usage(ledger,&u)<0 || u.channels || u.requests || u.last_request || u.failed)goto held_done;
		if(held && (st_vmreceived2_reference(held)->key.request!=saved.key.request || memcmp(st_vmreceived2_reference(held)->digest,saved.digest,32)))goto held_done;
		if(!held) {held=j.receipt;saved=*ref;j.receipt=NULL;} else {st_vmreceived2_free(j.receipt);j.receipt=NULL;}
		g.policy=(st_vmrequest_policy){.binding=b,.contract=s->contract.sandbox};memset(g.policy.target,0x33,16);
	}
	result=0;
held_done:
	st_vmreceived2_free(held);
done:
	st_vmreceived2_free(j.first);st_vmreceived2_free(j.receipt);st_vmreceive2_free(j.receiver);st_vmreceive2_pending_free(j.pending);
#ifdef STING_VMRECEIVE2_TEST_FAULTS
	for(unsigned k=0;k<sizeof faults/sizeof *faults;k++)if(strstr(mode,faults[k]) && !st_test_vmreceive2_io_observed())result=1;
	st_test_vmreceive2_io_fault(0);
#endif
	if(fcntl(3,F_GETFD)!=-1 || errno!=EBADF)result=1;
	int pair[2];loop_job reuse={0};
	if(socketpair(AF_UNIX,SOCK_STREAM,0,pair)<0)return 1;
	if(pair[0]!=3 || st_loop_add_fd(loop,pair[0],ST_EV_READ,reuse_ready,&reuse)<0 || write(pair[1],"x",1)!=1)result=1;
	st_loop_timer(loop,j.chain?1200000000LL:1000000,stop_loop,NULL);
	if(st_loop_run(loop)<0 || reuse.reused!=1 || fcntl(pair[0],F_GETFD)<0)result=1;
	st_loop_del_fd(loop,pair[0]);close(pair[0]);close(pair[1]);return result;
}

typedef struct {
	st_vmadmission_server2 *server;
	st_vmadmission_server2_pending *pending;
	st_vmreceived2 *receipt;
	enum st_vmadmission2_result result;
	unsigned calls;
} admission_server2_job;
static void admission_server2_done(st_loop *loop,enum st_vmadmission2_result result,st_vmadmission_server2 *s,st_vmreceived2 *receipt,void *ud)
{
	admission_server2_job *j=ud;j->calls++;j->result=result;j->server=s;j->receipt=receipt;
	st_vmadmission_server2_pending_free(j->pending);j->pending=NULL;st_loop_stop(loop);
}
static void print_reference2(const char *prefix,const st_vmrequest2_reference *r)
{
	printf("%s:%llu:",prefix,(unsigned long long)r->key.request);
	for(size_t i=0;i<32;i++)printf("%02x",r->digest[i]);
	putchar('\n');fflush(stdout);
}
static int admission_server2(st_loop *loop,st_vmready2_stream **input,bool server,const char *mode)
{
	if(!server)return 1;
	st_vmhello_binding b;memset(b.session,0x11,16);memset(b.incarnation,0x22,16);
	st_vmchannels2 *bound=st_vmchannels2_new(*input,&b,true);if(!bound)return 1;*input=NULL;
	st_vmadmission_server2 *s=st_vmadmission_server2_new(bound);
	if(!s || st_vmadmission_server2_new(bound)) {st_vmadmission_server2_free(s);if(!s)st_vmchannels2_free(bound);return 1;}
	st_vmadmit *ledger=bound->admission; /* private TEST ownership check only */
	admission_server2_job j={.server=s};int result=1;
#ifdef STING_VMADMISSION2_TEST_FAULTS
	extern void st_test_vmadmission2_fault(unsigned);
	extern bool st_test_vmadmission2_fault_observed(void);
	if(strstr(mode,"werror"))st_test_vmadmission2_fault(2);
	if(strstr(mode,"wover"))st_test_vmadmission2_fault(4);
	if(strstr(mode,"wzero"))st_test_vmadmission2_fault(6);
	if(strstr(mode,"wpartial"))st_test_vmadmission2_fault(12);
	if(strstr(mode,"late"))st_test_vmadmission2_fault(10);
#endif
	unsigned count=strstr(mode,"duplicate")||strstr(mode,"refuse-next")?2:1;
	for(unsigned i=0;i<count;i++) {
		st_vmreceive_grant g={.policy={.binding=b,.contract=bound->contract.sandbox,.allowed=ST_VMREQUEST_ALL},.expires=st_mono_ns()+10000000000LL};
		if(strstr(mode,"policy-refuse"))g.policy.allowed=0;
		memset(g.policy.target,0x33,16);
		j.pending=st_vmadmission_server2_receive(loop,j.server,&g,0,admission_server2_done,&j);j.server=NULL;
		if(!j.pending || st_loop_run(loop)<0 || j.calls!=i*2+1 || j.result!=ST_VMADMISSION2_RECEIPT || !j.server || !j.receipt)goto done;
		if(strstr(mode,"policy-refuse") && st_vmreceived2_request(j.receipt))goto done;
		print_reference2("request",st_vmreceived2_reference(j.receipt));
		bool accept=!strstr(mode,"refuse") || (strstr(mode,"refuse-next") && i>0);
		j.pending=st_vmadmission_server2_respond(loop,j.server,accept,0,admission_server2_done,&j);j.server=NULL;
		if(strstr(mode,"expect-failure") && !j.pending) {puts("rejected");result=0;goto done;}
		if(!j.pending || st_loop_run(loop)<0 || j.calls!=i*2+2)goto done;
		if(strstr(mode,"expect-failure")) {
			if(j.server || (j.result!=ST_VMADMISSION2_REJECTED && j.result!=ST_VMADMISSION2_EXPIRED))goto done;
			puts(j.result==ST_VMADMISSION2_EXPIRED?"expired":"rejected");result=0;goto done;
		}
		enum st_vmadmission2_result expected=accept && !(i && strstr(mode,"duplicate"))?ST_VMADMISSION2_ACCEPTED:ST_VMADMISSION2_REFUSED;
		if(j.result!=expected || !j.server || !j.receipt)goto done;
		puts(expected==ST_VMADMISSION2_ACCEPTED?"accepted":"refused");fflush(stdout);
		st_vmadmit_usage u;
		if(st_vmadmit_get_usage(ledger,&u)<0)goto done;
		printf("usage:%llu:%u:%u:%llu\n",(unsigned long long)u.capacity_bytes,u.channels,u.requests,(unsigned long long)u.last_request);fflush(stdout);
		st_vmreceived2_free(j.receipt);j.receipt=NULL;
	}
	result=0;
done:
	st_vmreceived2_free(j.receipt);st_vmadmission_server2_free(j.server);st_vmadmission_server2_pending_free(j.pending);
#ifdef STING_VMADMISSION2_TEST_FAULTS
	if(strstr(mode,"expect-failure") && !st_test_vmadmission2_fault_observed())result=1;
	st_test_vmadmission2_fault(0);
#endif
	if(fcntl(3,F_GETFD)!=-1 || errno!=EBADF)result=1;
	return result;
}

typedef struct {
	st_vmadmission_client2 *client;
	st_vmadmission_client2_pending *pending;
	enum st_vmadmission2_result result;
	unsigned calls;
} admission_client2_job;
static void admission_client2_done(st_loop *loop,enum st_vmadmission2_result result,st_vmadmission_client2 *c,void *ud)
{
	admission_client2_job *j=ud;j->calls++;j->result=result;j->client=c;
	st_vmadmission_client2_pending_free(j->pending);j->pending=NULL;st_loop_stop(loop);
}
static st_vmrequest_bytes bytes2(const char *s) {return (st_vmrequest_bytes){(const uint8_t *)s,strlen(s)};}
static int admission_client2(st_loop *loop,st_vmready2_stream **input,bool server,const char *mode)
{
	if(server)return 1;
	st_vmhello_binding b;memset(b.session,0x11,16);memset(b.incarnation,0x22,16);
	st_vmchannels2 *bound=st_vmchannels2_new(*input,&b,false);if(!bound)return 1;*input=NULL;
	st_vmadmission_client2 *c=st_vmadmission_client2_new(bound);
	if(!c || st_vmadmission_client2_new(bound)) {st_vmadmission_client2_free(c);if(!c)st_vmchannels2_free(bound);return 1;}
	st_vmadmit *ledger=bound->admission;
	st_vmrequest op={.binding=b,.operation=ST_VMREQUEST_EXEC};memset(op.target,0x33,16);
	op.body.exec=(st_vmrequest_exec){.input=1,.output=2,.error=3,.argc=3,.envc=2,
		.cwd=bytes2("src"),.argv={bytes2("/bin/echo"),bytes2("hi"),bytes2("")},
		.env={{bytes2("A"),bytes2("one")},{bytes2("Z"),bytes2("")}}};
	st_vmwindows_channel lanes[]={{1,4096,ST_VMWINDOWS_SEND},{2,8192,ST_VMWINDOWS_RECEIVE},{3,16384,ST_VMWINDOWS_RECEIVE}};
	if(strstr(mode,"destroy")) {memset(&op.body,0,sizeof op.body);op.operation=ST_VMREQUEST_DESTROY;}
	admission_client2_job j={.client=c};int result=1;
#ifdef STING_VMADMISSION2_TEST_FAULTS
	extern void st_test_vmadmission2_fault(unsigned);
	extern bool st_test_vmadmission2_fault_observed(void);
	if(strstr(mode,"werror"))st_test_vmadmission2_fault(1);
	if(strstr(mode,"wover"))st_test_vmadmission2_fault(3);
	if(strstr(mode,"wzero"))st_test_vmadmission2_fault(5);
	if(strstr(mode,"rzero"))st_test_vmadmission2_fault(7);
	if(strstr(mode,"rover"))st_test_vmadmission2_fault(8);
	if(strstr(mode,"wpartial"))st_test_vmadmission2_fault(11);
	if(strstr(mode,"late"))st_test_vmadmission2_fault(9);
#endif
	unsigned count=strstr(mode,"duplicate")||strstr(mode,"refuse-next")?2:1;
	for(unsigned i=0;i<count;i++) {
		st_vmreceive_grant g={.policy={.binding=b,.contract=bound->contract.sandbox,.allowed=ST_VMREQUEST_ALL},.expires=st_mono_ns()+10000000000LL};
		memcpy(g.policy.target,op.target,16);
		j.pending=st_vmadmission_client2_start(loop,j.client,&g,&op,lanes,op.operation==ST_VMREQUEST_EXEC?3:0,0,admission_client2_done,&j);j.client=NULL;
		memset(&g,0xa5,sizeof g);memset(&op.body,0xa5,sizeof op.body);memset(lanes,0xa5,sizeof lanes);
		if(strstr(mode,"expect-failure") && !j.pending) {puts("rejected");result=0;goto done;}
		if(!j.pending || st_loop_run(loop)<0 || j.calls!=i+1)goto done;
		if(strstr(mode,"expect-failure")) {
			if(j.client || (j.result!=ST_VMADMISSION2_REJECTED && j.result!=ST_VMADMISSION2_EXPIRED))goto done;
			puts(j.result==ST_VMADMISSION2_EXPIRED?"expired":"rejected");result=0;goto done;
		}
		if(strstr(mode,"expect-badreply") || strstr(mode,"cap")) {
			if(j.client || (j.result!=ST_VMADMISSION2_REJECTED && j.result!=ST_VMADMISSION2_EXPIRED))goto done;
			puts(j.result==ST_VMADMISSION2_EXPIRED?"expired":"rejected");result=0;goto done;
		}
		if(!j.client)goto done;
		if(i==0) {
			if(j.result!=ST_VMADMISSION2_ACCEPTED && j.result!=ST_VMADMISSION2_REFUSED)goto done;
		} else if(strstr(mode,"refuse-next")) {
			if(j.result!=ST_VMADMISSION2_ACCEPTED)goto done;
		} else if(j.result!=ST_VMADMISSION2_REFUSED)goto done;
		puts(j.result==ST_VMADMISSION2_ACCEPTED?"accepted":"refused");fflush(stdout);
		st_vmadmit_usage u;
		if(st_vmadmit_get_usage(ledger,&u)<0)goto done;
		printf("usage:%llu:%u:%u:%llu\n",(unsigned long long)u.capacity_bytes,u.channels,u.requests,(unsigned long long)u.last_request);fflush(stdout);
		if(i+1<count) { /* restore immutable operation inputs for the next call */
			op.operation=ST_VMREQUEST_EXEC;op.body.exec=(st_vmrequest_exec){.input=1,.output=2,.error=3,.argc=3,.envc=2,
				.cwd=bytes2("src"),.argv={bytes2("/bin/echo"),bytes2("hi"),bytes2("")},
				.env={{bytes2("A"),bytes2("one")},{bytes2("Z"),bytes2("")}}};
			lanes[0]=(st_vmwindows_channel){1,4096,ST_VMWINDOWS_SEND};lanes[1]=(st_vmwindows_channel){2,8192,ST_VMWINDOWS_RECEIVE};lanes[2]=(st_vmwindows_channel){3,16384,ST_VMWINDOWS_RECEIVE};
		}
	}
	result=0;
done:
	st_vmadmission_client2_free(j.client);st_vmadmission_client2_pending_free(j.pending);
#ifdef STING_VMADMISSION2_TEST_FAULTS
	if(strstr(mode,"expect-failure") && !st_test_vmadmission2_fault_observed())result=1;
	st_test_vmadmission2_fault(0);
#endif
	if(fcntl(3,F_GETFD)!=-1 || errno!=EBADF)result=1;
	return result;
}

typedef struct {
	st_vmdata2 *owner;
	st_vmdata2_pending *pending;
	enum st_vmdata2_result result;
	st_vmdata2_event event;
	uint8_t copy[64];
	unsigned calls;
	bool freed;
} data2_job;
static void data2_done(st_loop *loop,enum st_vmdata2_result result,st_vmdata2 *owner,
	const st_vmdata2_event *event,void *ud)
{
	data2_job *j=ud;j->calls++;j->result=result;j->owner=owner;j->freed=owner==NULL;
	if(event) {
		j->event=*event;
		if(event->data && event->size) {
			if(event->size>sizeof j->copy) j->result=ST_VMDATA2_REJECTED;
			else {memcpy(j->copy,event->data,event->size);j->event.data=j->copy;}
		}
	}
	st_vmdata2_pending_free(j->pending);j->pending=NULL;
	st_loop_stop(loop);
}
static bool data2_expect(st_loop *loop,data2_job *j,st_vmdata2_pending *p,enum st_vmdata2_result want)
{
	j->pending=p;j->calls=0;j->result=0;j->freed=false;
	memset(&j->event,0,sizeof j->event);
	if(!p)return false;
	if(st_loop_run(loop)<0)return false;
	return j->calls==1 && j->result==want;
}
static bool data2_event(const data2_job *j,uint8_t kind,uint32_t channel,uint64_t credit,
	const void *data,size_t size)
{
	if(j->event.kind!=kind || j->event.channel!=channel)return false;
	if(kind==ST_VMWIRE_DATA)
		return j->event.size==size && (!size || (data && !memcmp(j->copy,data,size)));
	if(kind==ST_VMWIRE2_CREDIT)return j->event.credit==credit && j->event.size==0;
	return j->event.size==0;
}
static bool data2_recv(st_loop *loop,data2_job *j,st_vmdata2 *d,uint8_t kind,uint32_t channel,
	uint64_t credit,const void *data,size_t size)
{
	return data2_expect(loop,j,st_vmdata2_receive(loop,d,0,data2_done,j),ST_VMDATA2_RECEIVED) &&
		data2_event(j,kind,channel,credit,data,size);
}
static bool data2_send(st_loop *loop,data2_job *j,st_vmdata2 *d,st_vmdata2_pending *p)
{
	return data2_expect(loop,j,p,ST_VMDATA2_SENT);
}

static bool data2_reuse(st_loop *loop)
{
	if(fcntl(3,F_GETFD)!=-1 || errno!=EBADF)return false;
	int pair[2];loop_job reuse={0};
	if(socketpair(AF_UNIX,SOCK_STREAM,0,pair)<0)return false;
	bool ok=pair[0]==3 && st_loop_add_fd(loop,pair[0],ST_EV_READ,reuse_ready,&reuse)==0 && write(pair[1],"x",1)==1;
	/* Outlive the short data-operation timer after freeing its pending owner. */
	st_loop_timer(loop,400000000LL,stop_loop,NULL);
	if(st_loop_run(loop)<0 || reuse.reused!=1)ok=false;
	st_loop_del_fd(loop,pair[0]);close(pair[0]);close(pair[1]);
	return ok;
}

static void data2_cancel_pending(st_loop *loop,void *ud)
{
	data2_job *j=ud;
	st_vmdata2_cancel(j->pending);st_vmdata2_cancel(j->pending);
	j->freed=true;
	st_loop_stop(loop);
}

typedef struct {
	st_vmdata2 *owner;
	st_vmdata2_pending *pending;
	uint32_t channel;
	unsigned calls;
	bool failed;
} data2_chain;

static void data2_chain_done(st_loop *loop,enum st_vmdata2_result result,st_vmdata2 *owner,
	const st_vmdata2_event *event,void *ud)
{
	data2_chain *j=ud;
	st_vmdata2_pending *old=j->pending;j->pending=NULL;j->owner=owner;
	j->calls++;
	if(result!=ST_VMDATA2_RECEIVED || !event || event->channel!=j->channel ||
	   (j->calls==1 && (event->kind!=ST_VMWIRE_DATA || event->size!=4 || memcmp(event->data,"ping",4))) ||
	   (j->calls==2 && (event->kind!=ST_VMWIRE_END || event->size)))j->failed=true;
	if(!j->failed && j->calls==1) {
		/* Restart before retiring the completed handle. Cancelling that retained
		 * handle must not cancel/free the new operation or its shared owner. */
		j->pending=st_vmdata2_receive(loop,owner,st_mono_ns()+300000000LL,data2_chain_done,j);
		if(!j->pending)j->failed=true;
	}
	st_vmdata2_cancel(old);st_vmdata2_pending_free(old);
	if(j->failed || j->calls==2) {
		st_vmdata2_free(j->owner);j->owner=NULL;
		st_loop_stop(loop);
	}
}

/* The two roles share one ordered duplex transcript:
 * server sends stdin credit, receives stdin bytes/EOF and acknowledges drain;
 * client sends stdin bytes/EOF, grants output credit, receives output bytes/EOF
 * and acknowledges each drain. Each direction's receive order is explicit. */
static int data2_scripts(st_loop *loop,st_vmdata2 *d,bool server,const char *mode)
{
	data2_job j={0};
	int result=1;
	uint32_t send_channel=server?2:1, receive_channel=server?1:2;
	if(strstr(mode,"arguments")) {
		if(st_vmdata2_receive(NULL,d,0,data2_done,&j) || st_vmdata2_receive(loop,d,0,NULL,&j))goto done;
		st_vmdata2_pending *bad=st_vmdata2_receive(loop,d,-1,data2_done,&j);
		if(bad) {st_vmdata2_pending_free(bad);d=NULL;goto done;}
		if(st_vmdata2_receive(loop,d,st_mono_ns()-1,data2_done,&j) || j.calls ||
		   !data2_send(loop,&j,d,st_vmdata2_send_end(loop,d,send_channel,0,data2_done,&j)))goto done;
		puts("arguments");fflush(stdout);result=0;goto done;
	}
	if(strstr(mode,"wstall")) {
		/* Saturate the real nonblocking socket after admission. The Go peer
		 * deliberately does not read this injected non-TLS junk. This is a
		 * transport-pressure failure, never a valid/retryable transcript. */
		uint8_t junk[16384]={0};bool blocked=false;
		for(unsigned i=0;i<4096;i++) {
			int flags=0;
#ifdef MSG_NOSIGNAL
			flags=MSG_NOSIGNAL;
#endif
			ssize_t n=send(3,junk,sizeof junk,flags);
			if(n<0 && errno==EINTR) {i--;continue;}
			if(n<0 && (errno==EAGAIN || errno==EWOULDBLOCK)) {blocked=true;break;}
			if(n<=0)break;
		}
		if(!blocked)goto done;
		int64_t started=st_mono_ns();
		if(!data2_expect(loop,&j,st_vmdata2_send_end(loop,d,send_channel,started+300000000LL,data2_done,&j),ST_VMDATA2_EXPIRED) ||
		   !j.freed || st_mono_ns()-started<290000000LL)goto done;
		d=NULL;
		if(!data2_reuse(loop) || j.calls!=1)goto done;
		puts("expired");fflush(stdout);result=0;goto done;
	}
	if(strstr(mode,"fault-")) {
#ifdef STING_VMDATA2_TEST_FAULTS
		extern void st_test_vmdata2_fault(unsigned);
		extern bool st_test_vmdata2_fault_observed(void);
		extern unsigned st_test_vmdata2_commits(void);
		const char *name=strstr(mode,"fault-")+6;
		const char *names[]={"werror","wzero","wover","wpartial","rzero","rover","rpartial","wlate","rlate","watch-first","watch-next"};
		unsigned fault=0;
		for(unsigned i=0;i<sizeof names/sizeof *names;i++)if(!strcmp(name,names[i]))fault=i+1;
		if(!fault)goto done;
		st_test_vmdata2_fault(fault);
		bool sending=fault<=4 || fault==8;
		st_vmdata2_pending *pending=sending?st_vmdata2_send_end(loop,d,send_channel,0,data2_done,&j):
			st_vmdata2_receive(loop,d,st_mono_ns()+300000000LL,data2_done,&j);
		if(fault==10) {
			/* Start failure fences but preserves the caller-owned owner. */
			if(pending || j.calls || st_vmdata2_receive(loop,d,0,data2_done,&j))goto fault_done;
			st_vmdata2_free(d);d=NULL;
		} else {
			enum st_vmdata2_result expected=fault==8 || fault==9?ST_VMDATA2_EXPIRED:ST_VMDATA2_REJECTED;
			if(!data2_expect(loop,&j,pending,expected) || !j.freed)goto fault_done;
			d=NULL;
		}
		if(!st_test_vmdata2_fault_observed() || st_test_vmdata2_commits()!=(fault==8?1u:0u))goto fault_done;
		st_test_vmdata2_fault(0);
		if(!data2_reuse(loop) || j.calls!=(fault==10?0u:1u))goto done;
		puts(fault==8 || fault==9?"expired":"rejected");fflush(stdout);result=0;
	fault_done:
		st_test_vmdata2_fault(0);
#endif
		goto done;
	}
	if(strstr(mode,"callback-chain")) {
		if(!data2_send(loop,&j,d,st_vmdata2_grant_credit(loop,d,receive_channel,4,0,data2_done,&j)))goto done;
		data2_chain chain={.owner=d,.channel=receive_channel};
		chain.pending=st_vmdata2_receive(loop,d,st_mono_ns()+300000000LL,data2_chain_done,&chain);
		if(!chain.pending)goto done;
		d=NULL;
		int ran=st_loop_run(loop);
		if(chain.pending) {st_vmdata2_pending_free(chain.pending);chain.owner=NULL;}
		st_vmdata2_free(chain.owner);
		if(ran || chain.failed || chain.calls!=2 || !data2_reuse(loop))goto done;
		puts("callback-chain");fflush(stdout);result=0;goto done;
	}
	if(strstr(mode,"stop-now") || strstr(mode,"stop-wait")) {
		j.pending=st_vmdata2_receive(loop,d,st_mono_ns()+300000000LL,data2_done,&j);
		if(!j.pending)goto done;
		/* A concurrent start is transient misuse, not a second owner. */
		if(st_vmdata2_receive(loop,d,0,data2_done,&j))goto done;
		if(strstr(mode,"stop-now")) {
			st_vmdata2_cancel(j.pending);st_vmdata2_cancel(j.pending);j.freed=true;
		} else {
			st_loop_timer(loop,20000000LL,data2_cancel_pending,&j);
			if(st_loop_run(loop)<0)goto done;
		}
		st_vmdata2_pending_free(j.pending);j.pending=NULL;d=NULL;
		if(j.calls || !data2_reuse(loop) || j.calls)goto done;
		puts("cancelled");fflush(stdout);result=0;goto done;
	}
	if(strstr(mode,"read-expiry") || strstr(mode,"read-cap")) {
		bool cap=strstr(mode,"read-cap")!=NULL;
		int64_t started=st_mono_ns();
		if(!data2_expect(loop,&j,st_vmdata2_receive(loop,d,cap?0:started+300000000LL,data2_done,&j),ST_VMDATA2_EXPIRED) ||
		   !j.freed || (cap && st_mono_ns()-started<4900000000LL))goto done;
		d=NULL;
		if(!data2_reuse(loop) || j.calls!=1)goto done;
		puts("expired");fflush(stdout);result=0;goto done;
	}
	if(strstr(mode,"late-data") || strstr(mode,"truncated-data")) {
		if(!data2_send(loop,&j,d,st_vmdata2_grant_credit(loop,d,receive_channel,4,0,data2_done,&j)))goto done;
		if(strstr(mode,"late-data")) {
			if(!data2_recv(loop,&j,d,ST_VMWIRE_DATA,receive_channel,0,"ping",4) ||
			   !data2_recv(loop,&j,d,ST_VMWIRE_END,receive_channel,0,NULL,0) ||
			   !data2_send(loop,&j,d,st_vmdata2_send_drained(loop,d,receive_channel,0,data2_done,&j)))goto done;
		}
		if(!data2_expect(loop,&j,st_vmdata2_receive(loop,d,0,data2_done,&j),ST_VMDATA2_REJECTED) || !j.freed)goto done;
		puts("rejected");fflush(stdout);result=0;goto done;
	}
	if(strstr(mode,"cross-credit") || strstr(mode,"drained-credit")) {
		if(!data2_send(loop,&j,d,st_vmdata2_send_end(loop,d,send_channel,0,data2_done,&j)))goto done;
		if(strstr(mode,"cross-credit")) {
			if(!data2_recv(loop,&j,d,ST_VMWIRE2_CREDIT,send_channel,4,NULL,0))goto done;
			unsigned calls=j.calls;
			if(st_vmdata2_send_data(loop,d,send_channel,(const uint8_t *)"x",1,0,data2_done,&j) || j.calls!=calls)goto done;
		} else {
			if(!data2_recv(loop,&j,d,ST_VMWIRE2_DRAINED,send_channel,0,NULL,0) ||
			   !data2_expect(loop,&j,st_vmdata2_receive(loop,d,0,data2_done,&j),ST_VMDATA2_REJECTED) || !j.freed)goto done;
		}
		puts("rejected");fflush(stdout);result=0;goto done;
	}
	if(strstr(mode,"eof-race")) {
		if(server) {
			if(!data2_send(loop,&j,d,st_vmdata2_send_end(loop,d,2,0,data2_done,&j)) ||
			   !data2_send(loop,&j,d,st_vmdata2_send_end(loop,d,3,0,data2_done,&j)) ||
			   !data2_recv(loop,&j,d,ST_VMWIRE_END,1,0,NULL,0) ||
			   !data2_send(loop,&j,d,st_vmdata2_send_drained(loop,d,1,0,data2_done,&j)) ||
			   !data2_recv(loop,&j,d,ST_VMWIRE2_DRAINED,2,0,NULL,0) ||
			   !data2_recv(loop,&j,d,ST_VMWIRE2_DRAINED,3,0,NULL,0))goto done;
		} else {
			if(!data2_send(loop,&j,d,st_vmdata2_send_end(loop,d,1,0,data2_done,&j)) ||
			   !data2_recv(loop,&j,d,ST_VMWIRE_END,2,0,NULL,0) ||
			   !data2_recv(loop,&j,d,ST_VMWIRE_END,3,0,NULL,0) ||
			   !data2_send(loop,&j,d,st_vmdata2_send_drained(loop,d,2,0,data2_done,&j)) ||
			   !data2_send(loop,&j,d,st_vmdata2_send_drained(loop,d,3,0,data2_done,&j)) ||
			   !data2_recv(loop,&j,d,ST_VMWIRE2_DRAINED,1,0,NULL,0))goto done;
		}
		if(!st_vmdata2_locally_ended(d) || !st_vmdata2_channels_settled(d))goto done;
		puts("data-settled");fflush(stdout);result=0;goto done;
	}
	if(strstr(mode,"coalesced")) {
		/* Both frames occupy one TLS record. The second receive must inspect
		 * OpenSSL's buffered plaintext without waiting for another fd event. */
		if(!data2_expect(loop,&j,st_vmdata2_receive(loop,d,st_mono_ns()+1000000000LL,data2_done,&j),ST_VMDATA2_RECEIVED) ||
		   !data2_event(&j,ST_VMWIRE2_CREDIT,send_channel,4,NULL,0))goto done;
		if(!data2_expect(loop,&j,st_vmdata2_receive(loop,d,st_mono_ns()+1000000000LL,data2_done,&j),ST_VMDATA2_RECEIVED) ||
		   !data2_event(&j,ST_VMWIRE_END,receive_channel,0,NULL,0))goto done;
		puts("coalesced");fflush(stdout);result=0;goto done;
	}
	if(strstr(mode,"sequence-exhausted")) {
		/* Exhaust the single outgoing sequence space: the send must be refused
		 * before any frame is written and the owner must be fenced, with no
		 * callback because no operation started. */
		bool ok=!st_vmdata2_send_end(loop,d,1,0,data2_done,&j);
		if(!ok || j.calls || st_vmdata2_locally_ended(d)) goto done;
		puts("rejected");fflush(stdout);
		result=0;
		goto done;
	}
	if(strstr(mode,"-data-bad") || strstr(mode,"overdraw") || strstr(mode,"drained-before")) {
		/* Local refusal before any peer byte: no credit granted on the receive
		 * lane, so Data must be refused, or drained before EOF must be refused. */
		if(strstr(mode,"drained-before")) {
			bool ok=!st_vmdata2_send_drained(loop,d,server?1:2,0,data2_done,&j);
			if(!ok || j.calls) goto done;
			puts("rejected");
		} else if(strstr(mode,"overdraw")) {
			static const uint8_t one='x';
			bool ok=!st_vmdata2_send_data(loop,d,server?1:1,&one,1,0,data2_done,&j);
			if(!ok || j.calls) goto done;
			puts("rejected");
		} else {
			st_vmdata2_pending *p=st_vmdata2_receive(loop,d,0,data2_done,&j);
			if(!data2_expect(loop,&j,p,ST_VMDATA2_REJECTED)) goto done;
			puts("rejected");fflush(stdout);
		}
		result=j.freed || strstr(mode,"overdraw") || strstr(mode,"drained-before")?0:1;
		goto done;
	}
	if(server) {
		if(!data2_send(loop,&j,d,st_vmdata2_grant_credit(loop,d,1,4,0,data2_done,&j)))goto done;
		if(!data2_recv(loop,&j,d,ST_VMWIRE_DATA,1,0,"ping",4))goto done;
		if(!data2_recv(loop,&j,d,ST_VMWIRE_END,1,0,NULL,0))goto done;
		if(!data2_send(loop,&j,d,st_vmdata2_send_drained(loop,d,1,0,data2_done,&j)))goto done;
		if(!data2_recv(loop,&j,d,ST_VMWIRE2_CREDIT,2,4,NULL,0))goto done;
		if(!data2_send(loop,&j,d,st_vmdata2_send_data(loop,d,2,(const uint8_t *)"pong",4,0,data2_done,&j)))goto done;
		if(!data2_send(loop,&j,d,st_vmdata2_send_end(loop,d,2,0,data2_done,&j)))goto done;
		if(!data2_recv(loop,&j,d,ST_VMWIRE2_DRAINED,2,0,NULL,0))goto done;
		if(!data2_recv(loop,&j,d,ST_VMWIRE2_CREDIT,3,4,NULL,0))goto done;
		if(!data2_send(loop,&j,d,st_vmdata2_send_data(loop,d,3,(const uint8_t *)"oops",4,0,data2_done,&j)))goto done;
		if(!data2_send(loop,&j,d,st_vmdata2_send_end(loop,d,3,0,data2_done,&j)))goto done;
		if(!data2_recv(loop,&j,d,ST_VMWIRE2_DRAINED,3,0,NULL,0))goto done;
	} else {
		if(!data2_recv(loop,&j,d,ST_VMWIRE2_CREDIT,1,4,NULL,0))goto done;
		if(!data2_send(loop,&j,d,st_vmdata2_send_data(loop,d,1,(const uint8_t *)"ping",4,0,data2_done,&j)))goto done;
		if(!data2_send(loop,&j,d,st_vmdata2_send_end(loop,d,1,0,data2_done,&j)))goto done;
		if(!data2_send(loop,&j,d,st_vmdata2_grant_credit(loop,d,2,4,0,data2_done,&j)))goto done;
		if(!data2_recv(loop,&j,d,ST_VMWIRE2_DRAINED,1,0,NULL,0))goto done;
		if(!data2_recv(loop,&j,d,ST_VMWIRE_DATA,2,0,"pong",4))goto done;
		if(!data2_recv(loop,&j,d,ST_VMWIRE_END,2,0,NULL,0))goto done;
		if(!data2_send(loop,&j,d,st_vmdata2_send_drained(loop,d,2,0,data2_done,&j)))goto done;
		if(!data2_send(loop,&j,d,st_vmdata2_grant_credit(loop,d,3,4,0,data2_done,&j)))goto done;
		if(!data2_recv(loop,&j,d,ST_VMWIRE_DATA,3,0,"oops",4))goto done;
		if(!data2_recv(loop,&j,d,ST_VMWIRE_END,3,0,NULL,0))goto done;
		if(!data2_send(loop,&j,d,st_vmdata2_send_drained(loop,d,3,0,data2_done,&j)))goto done;
	}
	if(!st_vmdata2_locally_ended(d) || !st_vmdata2_channels_settled(d))goto done;
	puts("data-settled");fflush(stdout);
	result=0;
done:
	if(j.pending) {st_vmdata2_pending_free(j.pending);j.pending=NULL;d=NULL;}
	if(!j.freed && d)st_vmdata2_free(d);
	return result;
}
static int data_server2(st_loop *loop,st_vmready2_stream **input,bool server,const char *mode)
{
	if(!server)return 1;
	st_vmhello_binding b;memset(b.session,0x11,16);memset(b.incarnation,0x22,16);
	st_vmchannels2 *bound=st_vmchannels2_new(*input,&b,true);if(!bound)return 1;*input=NULL;
	st_vmadmission_server2 *s=st_vmadmission_server2_new(bound);
	if(!s){st_vmchannels2_free(bound);return 1;}
	admission_server2_job aj={.server=s};int result=1;
	st_vmreceive_grant g={.policy={.binding=b,.contract=bound->contract.sandbox,.allowed=ST_VMREQUEST_ALL},.expires=st_mono_ns()+10000000000LL};
	memset(g.policy.target,0x33,16);
	aj.pending=st_vmadmission_server2_receive(loop,aj.server,&g,0,admission_server2_done,&aj);aj.server=NULL;
	if(!aj.pending || st_loop_run(loop)<0 || aj.calls!=1 || aj.result!=ST_VMADMISSION2_RECEIPT || !aj.server || !aj.receipt)goto done;
	print_reference2("request",st_vmreceived2_reference(aj.receipt));
	aj.pending=st_vmadmission_server2_respond(loop,aj.server,true,0,admission_server2_done,&aj);aj.server=NULL;
	if(!aj.pending || st_loop_run(loop)<0 || aj.calls!=2 || aj.result!=ST_VMADMISSION2_ACCEPTED || !aj.server || !aj.receipt)goto done;
	puts("accepted");fflush(stdout);
	st_vmreceived2_free(aj.receipt);aj.receipt=NULL;
	st_vmchannels2 *session=st_vmadmission_server2_take_session(aj.server);
	if(session)aj.server=NULL;else goto done;
	if(strstr(mode,"sequence-exhausted")) session->stream->next_sequence=UINT64_MAX;
	st_vmwindows_key key={.binding=b,.request=1};memset(key.target,0x33,16);
	st_vmdata2 *d=st_vmdata2_new(session,&key);
	if(!d){st_vmchannels2_free(session);goto done;}
	result=data2_scripts(loop,d,true,mode);
done:
	st_vmreceived2_free(aj.receipt);st_vmadmission_server2_free(aj.server);st_vmadmission_server2_pending_free(aj.pending);
	if(result)fprintf(stderr,"%s\n",st_errmsg());
	if(fcntl(3,F_GETFD)!=-1 || errno!=EBADF)result=1;
	return result;
}
static int data_client2(st_loop *loop,st_vmready2_stream **input,bool server,const char *mode)
{
	if(server)return 1;
	st_vmhello_binding b;memset(b.session,0x11,16);memset(b.incarnation,0x22,16);
	st_vmchannels2 *bound=st_vmchannels2_new(*input,&b,false);if(!bound)return 1;*input=NULL;
	st_vmadmission_client2 *c=st_vmadmission_client2_new(bound);
	if(!c){st_vmchannels2_free(bound);return 1;}
	st_vmrequest op={.binding=b,.operation=ST_VMREQUEST_EXEC};memset(op.target,0x33,16);
	op.body.exec=(st_vmrequest_exec){.input=1,.output=2,.error=3,.argc=3,.envc=2,
		.cwd=bytes2("src"),.argv={bytes2("/bin/echo"),bytes2("hi"),bytes2("")},
		.env={{bytes2("A"),bytes2("one")},{bytes2("Z"),bytes2("")}}};
	st_vmwindows_channel lanes[]={{1,4096,ST_VMWINDOWS_SEND},{2,8192,ST_VMWINDOWS_RECEIVE},{3,16384,ST_VMWINDOWS_RECEIVE}};
	admission_client2_job aj={.client=c};int result=1;
	st_vmreceive_grant g={.policy={.binding=b,.contract=bound->contract.sandbox,.allowed=ST_VMREQUEST_ALL},.expires=st_mono_ns()+10000000000LL};
	memcpy(g.policy.target,op.target,16);
	aj.pending=st_vmadmission_client2_start(loop,aj.client,&g,&op,lanes,3,0,admission_client2_done,&aj);aj.client=NULL;
	if(!aj.pending || st_loop_run(loop)<0 || aj.calls!=1 || aj.result!=ST_VMADMISSION2_ACCEPTED || !aj.client)goto done;
	puts("accepted");fflush(stdout);
	st_vmchannels2 *session=st_vmadmission_client2_take_session(aj.client);
	if(session)aj.client=NULL;else goto done;
	if(strstr(mode,"sequence-exhausted")) session->stream->next_sequence=UINT64_MAX;
	st_vmwindows_key key={.binding=b,.request=1};memset(key.target,0x33,16);
	st_vmdata2 *d=st_vmdata2_new(session,&key);
	if(!d){st_vmchannels2_free(session);goto done;}
	result=data2_scripts(loop,d,false,mode);
done:
	st_vmadmission_client2_free(aj.client);st_vmadmission_client2_pending_free(aj.pending);
	if(result)fprintf(stderr,"%s\n",st_errmsg());
	if(fcntl(3,F_GETFD)!=-1 || errno!=EBADF)result=1;
	return result;
}

static int negotiate_loop2(st_vmtls *tls, bool server, const char *mode)
{
	st_loop *loop = st_loop_new(); ready2_job job = {.retain = strstr(mode, "retained") != NULL};
	bool closed_peer = strstr(mode, "write-shutdown") != NULL;
	struct sigaction signal_before = {0}; sigset_t mask_before, pending_before;
	if (closed_peer) {
		/* A real socket write shutdown precedes owner I/O, not a guessed sleep.
		 * Exercise fatal default disposition and a caller-owned pending signal. */
		struct sigaction action = {.sa_handler = SIG_DFL}; sigemptyset(&action.sa_mask);
		sigset_t set; sigemptyset(&set); sigaddset(&set, SIGPIPE);
		bool pending = strstr(mode, "pending") != NULL;
		if (sigaction(SIGPIPE, &action, NULL) || pthread_sigmask(pending ? SIG_BLOCK : SIG_UNBLOCK, &set, NULL) ||
		    (pending && raise(SIGPIPE))) { st_vmtls_free(tls); st_loop_free(loop); return 1; }
		sigaction(SIGPIPE, NULL, &signal_before); pthread_sigmask(SIG_SETMASK, NULL, &mask_before); sigpending(&pending_before);
		if (shutdown(3, SHUT_WR)) { st_vmtls_free(tls); st_loop_free(loop); return 1; }
	}
	bool final_phase = strstr(mode, "confirm-pressure") || strstr(mode, "confirm-read");
	bool pressure = strstr(mode, "pressure") != NULL && !final_phase;
	if (pressure) {
		/* Deliberately saturate the real outbound socket after TLS authentication.
		 * The peer never reads this junk; it is a transport-pressure fault, not a
		 * valid TLS transcript. Do not abandon/retry a pending SSL_write buffer. */
		uint8_t junk[16384] = {0}; bool blocked = false;
		for (unsigned i = 0; i < 4096; i++) {
			int flags = 0;
#ifdef MSG_NOSIGNAL
			flags = MSG_NOSIGNAL;
#endif
			ssize_t n = send(3, junk, sizeof junk, flags);
			if (n < 0 && errno == EINTR) { i--; continue; }
			if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) { blocked = true; break; }
			if (n <= 0) break;
		}
		if (!blocked) { st_vmtls_free(tls); st_loop_free(loop); return 1; }
	}
	st_vmhello_binding binding; memset(binding.session, 0x11, 16); memset(binding.incarnation, 0x22, 16);
	st_vmhello2_contract contract = hello2_profile(server);
	bool invalid = strstr(mode, "invalid") != NULL;
	bool wrong_role = strstr(mode, "wrong-role") != NULL;
	if (invalid) contract.windows.channels = 0;
	bool setup_fault = strstr(mode, "watch-setup") || strstr(mode, "random-fail");
#ifdef STING_VMREADY2_TEST_FAULTS
	bool final_pressure = strstr(mode, "confirm-pressure") != NULL;
	if (strstr(mode, "watch-setup")) st_test_vmready2_fault(1, 0, false);
	if (strstr(mode, "watch-again")) st_test_vmready2_fault(2, 0, false);
	if (strstr(mode, "random-fail")) st_test_vmready2_fault(0, 0, true);
	if (strstr(mode, "write-partial")) st_test_vmready2_fault(0, 1, false);
	if (strstr(mode, "write-zero")) st_test_vmready2_fault(0, 2, false);
	if (strstr(mode, "write-over")) st_test_vmready2_fault(0, 3, false);
	if (strstr(mode, "write-error")) st_test_vmready2_fault(0, 4, false);
	if (strstr(mode, "final-expiry")) st_test_vmready2_final_expiry();
	if (final_phase) st_test_vmready2_final_phase(final_pressure, strstr(mode, "cancel") ? cancel_final_hello2 : NULL, &job);
#else
	if (setup_fault || strstr(mode, "watch-again") || strstr(mode, "write-partial") || strstr(mode, "write-zero") ||
	    strstr(mode, "write-over") || strstr(mode, "write-error") || strstr(mode, "final-expiry") || final_phase) { st_vmtls_free(tls); st_loop_free(loop); return 1; }
#endif
	job.pending = st_vmready2_start(loop, tls, wrong_role ? !server : server, &binding, &contract, hello2_done, &job);
	/* No input storage is borrowed by the driver. */
	memset(&binding, 0xa5, sizeof binding); memset(&contract, 0xa5, sizeof contract);
	if (invalid || setup_fault || wrong_role) {
		int result = job.pending || job.calls || fcntl(3, F_GETFD) != -1 || errno != EBADF;
		st_vmready2_pending_free(job.pending); st_loop_free(loop); return result;
	}
	if (!job.pending) { st_loop_free(loop); return 1; }
	bool cancel = strstr(mode, "cancel") != NULL;
	if (cancel && !final_phase) {
		if (strstr(mode, "immediate")) cancel_hello2(loop, &job);
		else st_loop_timer(loop, 20000000, cancel_hello2, &job);
		st_loop_timer(loop, 40000000, stop_loop, NULL);
	}
	int64_t started = st_mono_ns();
	int ran = st_loop_run(loop), result = 1;
	if (cancel) result = ran || job.calls || job.stream || fcntl(3, F_GETFD) != -1 || errno != EBADF;
	else if (strstr(mode, "deadline") || strstr(mode, "final-expiry") || strstr(mode, "reject") || closed_peer || strstr(mode, "watch-again") ||
	    strstr(mode, "write-zero") || strstr(mode, "write-over") || strstr(mode, "write-error")) {
		enum st_vmready2_result expected = strstr(mode, "deadline") || strstr(mode, "final-expiry") ? ST_VMREADY2_EXPIRED : ST_VMREADY2_REJECTED;
		result = ran || job.calls != 1 || job.result != expected || job.stream || fcntl(3, F_GETFD) != -1 || errno != EBADF;
		if (strstr(mode, "deadline") && st_mono_ns()-started < 4900000000LL) result = 1;
	} else if (!ran && job.calls == 1 && job.result == ST_VMREADY2_READY && job.stream &&
	    job.stream->agreement.sandbox.capabilities == ST_VM_REQUIRED && job.stream->agreement.sandbox.memory == 1<<20 &&
	    job.stream->agreement.sandbox.pids == 128 && job.stream->agreement.windows.aggregate_bytes == 131072 &&
	    job.stream->agreement.windows.channel_bytes == 65536 && job.stream->agreement.windows.channels == 3) {
		st_vmready2_cancel(job.pending); st_vmready2_pending_free(job.pending); job.pending = NULL;
		loop_job reuse = {0};
		if (st_loop_add_fd(loop, 3, ST_EV_READ, reuse_ready, &reuse) == 0) {
			st_loop_del_fd(loop, 3);
			if (strstr(mode, "server-data")) result = data_server2(loop, &job.stream, server, mode);
			else if (strstr(mode, "client-data")) result = data_client2(loop, &job.stream, server, mode);
			else if (strstr(mode, "agree-server")) result = admission_server2(loop, &job.stream, server, mode);
			else if (strstr(mode, "agree-client")) result = admission_client2(loop, &job.stream, server, mode);
			else if (strstr(mode, "rx2-")) result = receive_requests2(loop, &job.stream, server, mode);
			else if (strstr(mode, "bound-")) result = bound_channels2(loop, &job.stream, server, mode);
			else {
				result = ready2_claims(job.stream, server) < 0;
				if (!result) { puts("ready"); fflush(stdout); result = ready2_application(job.stream, server) < 0; }
			}
		}
	}
	st_vmready2_pending_free(job.pending); st_vmready2_stream_free(job.stream);
#ifdef STING_VMREADY2_TEST_FAULTS
	/* Observe real OpenSSL returns, not injected AGAIN/error results. A client
	 * may remain on its initially blocked kernel write watch without calling SSL. */
	if (pressure && server && !cancel && !st_test_vmready2_write_observed(false)) result = 1;
	if (closed_peer && !st_test_vmready2_write_observed(true)) result = 1;
	if (final_phase && (!st_test_vmready2_final_observed() || (final_pressure && !st_test_vmready2_write_observed(false)))) result = 1;
#endif
	if (closed_peer) {
		struct sigaction after; sigset_t mask, pending;
		sigaction(SIGPIPE, NULL, &after); pthread_sigmask(SIG_SETMASK, NULL, &mask); sigpending(&pending);
		if (after.sa_handler != signal_before.sa_handler || sigismember(&mask, SIGPIPE) != sigismember(&mask_before, SIGPIPE) ||
		    sigismember(&pending, SIGPIPE) != sigismember(&pending_before, SIGPIPE)) result = 1;
		if (result) fprintf(stderr, "ready2 write-shutdown: ran=%d calls=%d result=%d stream=%p handler=%d mask=%d/%d pending=%d/%d\n",
			ran, job.calls, job.result, (void *)job.stream, after.sa_handler == signal_before.sa_handler,
			sigismember(&mask, SIGPIPE), sigismember(&mask_before, SIGPIPE), sigismember(&pending, SIGPIPE), sigismember(&pending_before, SIGPIPE));
	}
	/* Recycle the fd, then outlive the old hello timer to expose stale callbacks. */
	if (strstr(mode, "cleanup") || cancel) {
		int pair[2]; loop_job reuse = {0};
		if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) < 0) result = 1;
		else {
			if (pair[0] != 3 || st_loop_add_fd(loop, pair[0], ST_EV_READ, reuse_ready, &reuse) < 0 || write(pair[1], "x", 1) != 1) result = 1;
			st_loop_timer(loop, 5100000000LL, stop_loop, NULL);
			if (st_loop_run(loop) < 0 || reuse.reused != 1 || job.calls > 1) result = 1;
			st_loop_del_fd(loop, pair[0]); close(pair[0]); close(pair[1]);
		}
	}
	st_loop_free(loop); return result;
}

int main(int argc, char **argv)
{
	if (argc != 7) return 2;
	bool server = !strcmp(argv[1], "server");
	const char *mode = argv[6];
	bool version2 = !strncmp(mode, "v2-", 3) || !strncmp(mode, "loop-v2-", 8);
	char normalized[64];
	if (!strncmp(mode, "v2-", 3)) mode += 3;
	else if (!strncmp(mode, "loop-v2-", 8)) {
		int n = snprintf(normalized, sizeof normalized, "loop-%s", mode+8);
		if (n < 0 || (size_t)n >= sizeof normalized) return 2;
		mode = normalized;
	}
	st_vmtls_identity id = {.peer_name = argv[5]};
	id.certificate = read_pem(argv[2], &id.certificate_n);
	id.private_key = read_pem(argv[3], &id.private_key_n);
	id.peer_certificate = read_pem(argv[4], &id.peer_certificate_n);
	if (!strcmp(mode, "concurrent-init")) {
		pthread_t threads[8];
		init_job jobs[8] = {0};
		size_t started = 0;
		int failed = 0;
		for (; started < 8; started++) {
			jobs[started].id = &id;
			jobs[started].version2 = version2;
			if (pthread_create(&threads[started], NULL, initialize, &jobs[started])) { failed = 1; break; }
		}
		for (size_t i = 0; i < started; i++) {
			if (pthread_join(threads[i], NULL) || jobs[i].failed) failed = 1;
		}
		free((void *)id.certificate); free((void *)id.private_key); free((void *)id.peer_certificate);
		close(3);
		return failed;
	}
	int loop_result = 1;
	bool loop_mode = !strncmp(mode, "loop-", 5);
	st_vmtls *t = loop_mode ? loop_handshake(server, &id, mode, &loop_result, version2) :
		version2 ? st_vmtls2_new(3, server, &id) : st_vmtls_new(3, server, &id);
	free((void *)id.certificate); free((void *)id.private_key); free((void *)id.peer_certificate);
	if (loop_mode && (!t || loop_result)) { st_vmtls_free(t); return loop_result; }
	if (!t) {
		fprintf(stderr, "%s\n", st_errmsg());
		return 1;
	}
	int result = 1;
	if (!loop_mode && (st_vmtls_protocol(t) != 0 || st_vmtls_role(t) != -1)) goto done;
	if (!strcmp(mode, "preauth-ready2")) {
		st_loop *loop = st_loop_new(); ready2_job job = {0}; st_vmhello_binding binding = {{1}, {2}};
		st_vmhello2_contract contract = hello2_profile(server);
		job.pending = st_vmready2_start(loop, t, server, &binding, &contract, hello2_done, &job); t = NULL;
		result = !job.pending && job.calls == 0 && fcntl(3, F_GETFD) == -1 && errno == EBADF ? 0 : 1;
		st_vmready2_pending_free(job.pending); st_loop_free(loop); goto done;
	}
	if (!strcmp(mode, "preauth-ready")) {
		st_loop *loop = st_loop_new(); ready_job job = {0};
		st_vmhello_binding binding = {{1}, {2}};
		st_vmhello_contract contract = {ST_VM_REQUIRED, 1<<20, 128};
		job.pending = st_vmready_start(loop, t, server, &binding, &contract, hello_done, &job); t = NULL;
		result = !job.pending && job.calls == 0 && fcntl(3, F_GETFD) == -1 && errno == EBADF ? 0 : 1;
		st_vmready_pending_free(job.pending); st_loop_free(loop); goto done;
	}
	if (!strcmp(mode, "preauth-write") || !strcmp(mode, "preauth-read")) {
		char c = 'x';
		ssize_t r = !strcmp(mode, "preauth-write") ? st_vmtls_write(t, &c, 1) : st_vmtls_read(t, &c, 1);
		result = r == -1 && fcntl(3, F_GETFD) == -1 && errno == EBADF ? 0 : 1;
		goto done;
	}
	struct sigaction previous;
	sigaction(SIGPIPE, NULL, &previous);
	sigset_t previous_mask;
	pthread_sigmask(SIG_SETMASK, NULL, &previous_mask);
	int r;
	do {
		r = st_vmtls_handshake(t);
		if (r == ST_VMTLS_AGAIN && wait_for(t, st_vmtls_deadline(t)) < 0) break;
	} while (r == ST_VMTLS_AGAIN);
	if (!strcmp(mode, "closed-peer") && r == 0) {
		/* The Go peer closes immediately after mutual authentication. Force
		 * real OpenSSL socket writes, not just constructor failure. */
		unsigned char buffer[16384] = {0};
		for (int i = 0; i < 256 && r == 0; i++) r = write_all(t, buffer, sizeof buffer);
	}
	if (!strcmp(mode, "closed-peer") || !strcmp(mode, "deadline")) {
		struct sigaction after;
		sigset_t after_mask;
		sigaction(SIGPIPE, NULL, &after);
		pthread_sigmask(SIG_SETMASK, NULL, &after_mask);
		bool right_error = strcmp(mode, "deadline") || strstr(st_errmsg(), "deadline");
		result = r < 0 && r != ST_VMTLS_AGAIN && right_error && previous.sa_handler == after.sa_handler &&
			sigismember(&previous_mask, SIGPIPE) == sigismember(&after_mask, SIGPIPE) &&
			fcntl(3, F_GETFD) == -1 && errno == EBADF ? 0 : 1;
		goto done;
	}
	if (r != 0) goto done;
	if (st_vmtls_protocol(t) != (version2 ? 2u : 1u) || st_vmtls_role(t) != (int)server || st_vmtls_role(NULL) != -1) goto done;
	puts("authenticated"); fflush(stdout);
	if (!strcmp(mode, "reject-ready-role")) {
		st_loop *loop = st_loop_new(); ready_job job = {0};
		st_vmhello_binding binding = {{1}, {2}}; st_vmhello_contract contract = {ST_VM_REQUIRED, 1<<20, 128};
		job.pending = st_vmready_start(loop, t, !server, &binding, &contract, hello_done, &job); t = NULL;
		result = !job.pending && !job.calls && fcntl(3, F_GETFD) == -1 && errno == EBADF ? 0 : 1;
		st_vmready_pending_free(job.pending); st_loop_free(loop); goto done;
	}
	if (!strcmp(mode, "reject-ready2")) {
		st_loop *loop = st_loop_new(); ready2_job job = {0}; st_vmhello_binding binding = {{1}, {2}};
		st_vmhello2_contract contract = hello2_profile(server);
		job.pending = st_vmready2_start(loop, t, server, &binding, &contract, hello2_done, &job); t = NULL;
		result = !job.pending && job.calls == 0 && fcntl(3, F_GETFD) == -1 && errno == EBADF ? 0 : 1;
		st_vmready2_pending_free(job.pending); st_loop_free(loop); goto done;
	}
	if (!strcmp(mode, "reject-ready")) {
		st_loop *loop = st_loop_new(); ready_job job = {0};
		st_vmhello_binding binding = {{1}, {2}};
		st_vmhello_contract contract = {ST_VM_REQUIRED, 1<<20, 128};
		job.pending = st_vmready_start(loop, t, server, &binding, &contract, hello_done, &job); t = NULL;
		result = !job.pending && job.calls == 0 && fcntl(3, F_GETFD) == -1 && errno == EBADF ? 0 : 1;
		st_vmready_pending_free(job.pending); st_loop_free(loop); goto done;
	}
	if (!strncmp(mode, "loop-ready2", 11)) {
		result = negotiate_loop2(t, server, mode); t = NULL; goto done;
	}
	if (!strncmp(mode, "loop-ready", 10)) {
		result = negotiate_loop(t, server, mode); t = NULL; goto done;
	}
	if (!strcmp(mode, "hello")) { result = negotiate(t, server) == 0 ? 0 : 1; goto done; }
	const unsigned char payload[] = {'a', 0, 0xc3, 0xbc};
	unsigned char frame[ST_VMWIRE_HEADER + sizeof payload];
	st_vmwire_header header = {ST_VMWIRE_DATA, sizeof payload, 1, 1, 1};
	if ((version2 ? st_vmwire2_encode(frame, &header) : st_vmwire_encode(frame, &header)) < 0) goto done;
	memcpy(frame + ST_VMWIRE_HEADER, payload, sizeof payload);
	if (!server && write_all(t, frame, sizeof frame) < 0) goto done;
	st_vmwire_decoder decoder = {0};
	int64_t deadline = st_mono_ns() + 3000000000LL;
	for (;;) {
		unsigned char buf[256];
		ssize_t n = st_vmtls_read(t, buf, sizeof buf);
		if (n == ST_VMTLS_AGAIN) {
			if (wait_for(t, deadline) <= 0) break;
			continue;
		}
		if (n <= 0) break;
		size_t used;
		r = version2 ? st_vmwire2_feed(&decoder, buf, (size_t)n, &used) : st_vmwire_feed(&decoder, buf, (size_t)n, &used);
		if (used != (size_t)n || r < 0) break;
		if (r == 1) {
			bool match = decoder.header.kind == ST_VMWIRE_DATA && decoder.header.request == 1 &&
				decoder.header.channel == 1 && decoder.header.length == sizeof payload &&
				!memcmp(decoder.payload, payload, sizeof payload);
			if (match && (!server || write_all(t, frame, sizeof frame) == 0)) result = 0;
			break;
		}
	}
	st_vmwire_free(&decoder);
done:
	if (result) fprintf(stderr, "%s\n", st_errmsg());
	st_vmtls_free(t);
	return result;
}
