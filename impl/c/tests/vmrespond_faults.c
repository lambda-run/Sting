/* Narrow shims around real server send ownership. Receive delegation, TLS and
 * all successful watch/write calls remain production implementations. */
#include "sting/vmtls.h"
#include "sting/loop.h"
#include "sting/base.h"

static unsigned watch_calls, fail_watch, write_fault;
void st_test_vmrespond_fault(unsigned watch, unsigned write)
{
	watch_calls = 0; fail_watch = watch; write_fault = write;
}
static int respond_add_fd(st_loop *loop, int fd, uint32_t events, st_fd_cb cb, void *ud)
{
	if (++watch_calls == fail_watch) { st_seterr("injected reply watch failure"); return -1; }
	return st_loop_add_fd(loop, fd, events, cb, ud);
}
static ssize_t respond_write(st_vmtls *tls, const void *p, size_t n)
{
	if (write_fault == 1 && n > 1) n = 1;
	if (write_fault == 2) return 0;
	if (write_fault == 3) return (ssize_t)n+1;
	if (write_fault == 4) return -1;
	return st_vmtls_write(tls, p, n);
}
#define st_loop_add_fd respond_add_fd
#define st_vmtls_write respond_write
#include "../src/vmrespond.c"

void st_test_vmrespond_counter(st_vmrespond *s, unsigned field)
{
	if (field == 1) s->sequence = 0;
	if (field == 2) s->last = UINT64_MAX;
	if (field == 3) s->stream->decoder.sequence.last = UINT64_MAX;
	if (field == 4) s->sequence = UINT64_MAX;
	if (field == 5) s->stream->decoder.sequence.last = UINT64_MAX-1;
}
