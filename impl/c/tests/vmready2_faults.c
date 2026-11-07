/* Narrow shims around the production v2 readiness owner. Successful operations
 * use real TLS, OS randomness and loop registrations; no model/result stubs. */
#include "sting/vmtls.h"
#include "sting/loop.h"
#include "sting/base.h"
#include "platform.h"
#include "sting/vmhello2.h"
#include <errno.h>
#include <sys/socket.h>

static unsigned watch_calls, watch_fail, write_fault;
static unsigned real_write_again, real_write_error;
unsigned st_test_vmready2_write_observed(bool error) { return error ? real_write_error : real_write_again; }
static bool random_fail;
static bool expire_final, final_ready;
static bool final_write_pressure, final_read_wait, final_filled, ack_written, final_notified;
static st_timer_cb final_blocked;
static void *final_ud;
void st_test_vmready2_final_phase(bool write_pressure, st_timer_cb blocked, void *ud)
{
	final_write_pressure = write_pressure; final_read_wait = !write_pressure;
	final_blocked = blocked; final_ud = ud;
}
bool st_test_vmready2_final_observed(void) { return final_notified; }
void st_test_vmready2_final_expiry(void) { expire_final = true; final_ready = false; }
static bool ready2_model_ready(const st_vmhello2 *h)
{
	bool ready = st_vmhello2_ready(h);
	if (expire_final && ready) final_ready = true;
	return ready;
}
static int64_t ready2_mono(void)
{
	/* Advance only after the real last I/O and model commit, immediately before
	 * the production completion fence. This is injected expiry, not a real cap. */
	return st_mono_ns() + (final_ready ? 6000000000LL : 0);
}
void st_test_vmready2_fault(unsigned watch, unsigned write, bool random)
{
	watch_calls = 0; watch_fail = watch; write_fault = write; random_fail = random;
}
static int ready2_add_fd(st_loop *loop, int fd, uint32_t events, st_fd_cb cb, void *ud)
{
	if (++watch_calls == watch_fail) { st_seterr("injected v2 readiness watch failure"); return -1; }
	int result = st_loop_add_fd(loop, fd, events, cb, ud);
	if (!result && !final_notified &&
	    ((final_write_pressure && final_filled && real_write_again && events == ST_EV_WRITE) ||
	     (final_read_wait && ack_written && events == ST_EV_READ))) {
		final_notified = true;
		/* Only cancel AFTER the real owner has registered its phase-specific
		 * blocked I/O. The peer does not drain/write further during this wait. */
		if (final_blocked) st_loop_timer(loop, 20000000, final_blocked, final_ud);
	}
	return result;
}
static ssize_t ready2_write(st_vmtls *tls, const void *p, size_t n)
{
	if (write_fault == 1 && n > 1) n = 1;
	if (write_fault == 2) return 0;
	if (write_fault == 3) return (ssize_t)n+1;
	if (write_fault == 4) return -1;
	const uint8_t *bytes = p;
	bool whole_hello = n == ST_VMWIRE_HEADER + ST_VMHELLO2_SIZE && bytes[ST_VMWIRE_HEADER] == 2;
	if (final_write_pressure && !final_filled && whole_hello && bytes[ST_VMWIRE_HEADER+1] == 3) {
		/* At the actual confirmation write boundary, saturate the authenticated
		 * raw socket with deliberate junk. Do not fake SSL results or abandon a
		 * pending SSL_write: every retry below delegates the same owner buffer. */
		uint8_t junk[16384] = {0}; bool blocked = false;
		int fd = st_vmtls_authenticated_fd(tls);
		for (unsigned i = 0; i < 4096; i++) {
			int flags = 0;
#ifdef MSG_NOSIGNAL
			flags = MSG_NOSIGNAL;
#endif
			ssize_t used = send(fd, junk, sizeof junk, flags);
			if (used < 0 && errno == EINTR) continue;
			if (used < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) { blocked = true; break; }
			if (used <= 0) break;
		}
		if (!blocked) return -1;
		final_filled = true;
	}
	ssize_t result = st_vmtls_write(tls, p, n);
	if (final_read_wait && whole_hello && bytes[ST_VMWIRE_HEADER+1] == 2 && result == (ssize_t)n) ack_written = true;
	if (result == ST_VMTLS_AGAIN && st_vmtls_want(tls) == ST_EV_WRITE) real_write_again++;
	else if (result < 0 && result != ST_VMTLS_AGAIN) real_write_error++;
	return result;
}
static int ready2_random(void *p, size_t n)
{
	if (random_fail) return -1;
	return st_random_bytes(p, n);
}
#define st_loop_add_fd ready2_add_fd
#define st_vmtls_write ready2_write
#define st_random_bytes ready2_random
#define st_vmhello2_ready ready2_model_ready
#define st_mono_ns ready2_mono
#include "../src/vmready2.c"
