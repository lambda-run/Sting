/* Narrow fault shims around the actual production exchange owner. Successful
 * TLS writes/watches use the real implementations; no request/result stubs. */
#include "sting/vmtls.h"
#include "sting/loop.h"
#include "sting/base.h"

static unsigned watch_calls, watch_fail, write_fault;
void st_test_vmexchange_fault(unsigned watch, unsigned write)
{
	watch_calls = 0; watch_fail = watch; write_fault = write;
}
static int exchange_add_fd(st_loop *loop, int fd, uint32_t events, st_fd_cb cb, void *ud)
{
	if (++watch_calls == watch_fail) { st_seterr("injected exchange watch failure"); return -1; }
	return st_loop_add_fd(loop, fd, events, cb, ud);
}
static ssize_t exchange_write(st_vmtls *tls, const void *p, size_t n)
{
	if (write_fault == 1 && n > 1) n = 1;
	if (write_fault == 2) return 0;
	if (write_fault == 3) return (ssize_t)n+1;
	if (write_fault == 4) return -1;
	return st_vmtls_write(tls, p, n);
}
#define st_loop_add_fd exchange_add_fd
#define st_vmtls_write exchange_write
#include "../src/vmexchange.c"

void st_test_vmexchange_exhaust(st_vmexchange *c, unsigned field)
{
	if (field == 1) c->last = UINT64_MAX;
	if (field == 2) c->sequence = 0;
	if (field == 3) c->stream->decoder.sequence.last = UINT64_MAX;
}
void st_test_vmexchange_final(st_vmexchange *c, unsigned field)
{
	if (field == 1) c->last = UINT64_MAX-1;
	if (field == 2) c->sequence = UINT64_MAX;
	if (field == 3) c->stream->decoder.sequence.last = UINT64_MAX-1;
}
