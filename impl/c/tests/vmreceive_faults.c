/* Fault injection around the real receive owner's watch registration only.
 * Every successful syscall and all TLS/framing/policy work remain production. */
#include "sting/loop.h"
#include "sting/base.h"

static unsigned watch_calls, fail_at;
void st_test_vmreceive_watch_fault(unsigned call) { watch_calls = 0; fail_at = call; }
static int receive_add_fd(st_loop *loop, int fd, uint32_t events, st_fd_cb cb, void *ud)
{
	if (++watch_calls == fail_at) { st_seterr("injected receive watch failure"); return -1; }
	return st_loop_add_fd(loop, fd, events, cb, ud);
}
#define st_loop_add_fd receive_add_fd
#include "../src/vmreceive.c"
