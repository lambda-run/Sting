#include "sting/vmrequest2.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Bounded differential test protocol, not a production endpoint. */
int main(void)
{
	const st_vmwire_header invalid[] = {
		{0}, {.kind=ST_VMWIRE_REQUEST,.length=79,.request=1,.sequence=1},
		{.kind=ST_VMWIRE_REQUEST,.length=ST_VMREQUEST2_MAX+1,.request=1,.sequence=1},
		{.kind=ST_VMWIRE_REPLY,.length=80,.request=1,.sequence=1},
		{.kind=ST_VMWIRE_REQUEST,.length=80,.sequence=1},
		{.kind=ST_VMWIRE_REQUEST,.length=80,.request=1}
	};
	for (size_t i=0;i<sizeof invalid/sizeof *invalid;i++) assert(st_vmrequest2_header(&invalid[i]) < 0);
	st_vmwire_header boundary={.kind=ST_VMWIRE_REQUEST,.length=80,.request=1,.sequence=1};
	assert(st_vmrequest2_header(&boundary)==0); boundary.length=ST_VMREQUEST2_MAX; assert(st_vmrequest2_header(&boundary)==0);
	uint8_t size[4], *b = malloc(ST_VMREQUEST2_MAX+1); assert(b);
	while (fread(size,1,4,stdin) == 4) {
		size_t n = ((size_t)size[0]<<24)|((size_t)size[1]<<16)|((size_t)size[2]<<8)|size[3];
		assert(n <= ST_VMREQUEST2_MAX+1 && fread(b,1,n,stdin) == n);
		st_vmrequest2 r, poison; memset(&r,0xa5,sizeof r); memcpy(&poison,&r,sizeof r);
		if (st_vmrequest2_decode(&r,b,n) < 0) {
			assert(!memcmp(&r,&poison,sizeof r)); assert(putchar(0) != EOF); continue;
		}
		st_buf encoded = {0}; assert(st_vmrequest2_encode(&encoded,&r) == 0 && encoded.n == n && !memcmp(encoded.p,b,n));
		st_vmrequest old; assert(st_vmrequest_decode(&old,b,n) < 0);
		st_vmrequest_policy policy = {.binding = r.operation.binding, .allowed = ST_VMREQUEST_ALL,
			.contract = {ST_VM_REQUIRED, 1u<<28, 64}};
		memcpy(policy.target,r.operation.target,16);
		if (r.operation.operation == ST_VMREQUEST_CREATE) {
			policy.contract = r.operation.body.create.contract;
			memcpy(policy.project,r.operation.body.create.project,32); memcpy(policy.environment,r.operation.body.create.environment,32);
		} else if (r.operation.operation == ST_VMREQUEST_DIFF) memcpy(policy.baseline,r.operation.body.baseline,32);
		st_vmhello2_windows budget = {ST_VMWINDOWS_MAX_BYTES, ST_VMWINDOW_MAX, ST_VMWINDOWS_MAX_CHANNELS};
		assert(st_vmrequest2_check(&r,&policy,r.request,&budget) == 0);
		assert(st_vmrequest2_check(&r,&policy,r.request^1,&budget) < 0);
		for (unsigned field=0;field<5;field++) {
			st_vmrequest_policy wrong = policy;
			if (field==0) wrong.binding.session[0]^=1;
			if (field==1) wrong.binding.incarnation[0]^=1;
			if (field==2) wrong.target[0]^=1;
			if (field==3) wrong.allowed=0;
			if (field==4) wrong.allowed=(uint8_t)(1u << (r.operation.operation % 8));
			assert(st_vmrequest2_check(&r,&wrong,r.request,&budget) < 0);
		}
		st_vmwire_header h = {.kind=ST_VMWIRE_REQUEST,.length=(uint32_t)n,.request=r.request,.sequence=4};
		st_vmrequest2 framed; assert(st_vmrequest2_frame(&framed,&h,b,n) == 0);
		h.request ^= 1; memcpy(&framed,&poison,sizeof framed);
		assert(st_vmrequest2_frame(&framed,&h,b,n) < 0 && !memcmp(&framed,&poison,sizeof framed));
		uint64_t id = r.request; r.request=0;
		st_buf failed={0}; st_buf_puts(&failed,"sentinel");
		assert(st_vmrequest2_encode(&failed,&r) < 0 && failed.n == 8 && !memcmp(failed.p,"sentinel",8));
		st_buf_free(&failed); r.request=id;
		if (r.operation.operation == ST_VMREQUEST_EXEC) {
			st_vmrequest_exec *e = &r.operation.body.exec;
			assert(e->cwd.data >= b+ST_VMREQUEST2_PREFIX && e->cwd.data+e->cwd.size <= b+n);
			for (size_t i=0;i<e->argc;i++) assert(e->argv[i].data >= b+ST_VMREQUEST2_PREFIX && e->argv[i].data+e->argv[i].size <= b+n);
			for (size_t i=0;i<e->envc;i++) assert(e->env[i].name.data >= b+ST_VMREQUEST2_PREFIX && e->env[i].value.data+e->env[i].value.size <= b+n);
			budget = (st_vmhello2_windows){1,1,1}; assert(st_vmrequest2_check(&r,&policy,r.request,&budget) < 0);
			for (unsigned field=0;field<7;field++) {
				st_vmrequest2 wrong=r;
				if (field==0) wrong.plan.key.request^=1;
				if (field==1) wrong.plan.key.binding.session[0]^=1;
				if (field==2) wrong.plan.key.target[0]^=1;
				if (field==3) wrong.plan.count=0;
				if (field==4) wrong.plan.lanes[0].direction=3-wrong.plan.lanes[0].direction;
				if (field==5) wrong.plan.lanes[0].capacity=0;
				if (field==6) wrong.operation.operation=ST_VMREQUEST_DESTROY;
				st_buf sentinel={0}; st_buf_puts(&sentinel,"keep");
				assert(st_vmrequest2_encode(&sentinel,&wrong)<0 && sentinel.n==4 && !memcmp(sentinel.p,"keep",4)); st_buf_free(&sentinel);
			}
		}
		assert(putchar(1) != EOF && fwrite(encoded.p,1,encoded.n,stdout) == encoded.n); st_buf_free(&encoded);
	}
	assert(!ferror(stdin)); free(b); return 0;
}
