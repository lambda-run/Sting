#include "sting/vmplan2.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

/* Bounded binary differential peer: u16 length + bytes; result byte + canonical
 * bytes on success. Test protocol only, never a production endpoint. */
int main(void)
{
	uint8_t size[2], b[ST_VMPLAN2_MAX+1], encoded[ST_VMPLAN2_MAX];
	while (fread(size, 1, 2, stdin) == 2) {
		size_t n = ((size_t)size[0] << 8) | size[1];
		assert(n <= sizeof b && fread(b, 1, n, stdin) == n);
		st_vmplan2 p, poison; memset(&p, 0xa5, sizeof p); poison = p;
		if (st_vmplan2_decode(&p, b, n) < 0) {
			assert(!memcmp(&p, &poison, sizeof p)); assert(putchar(0) != EOF); continue;
		}
		assert(st_vmplan2_encode(encoded, n, &p) == 0 && !memcmp(encoded, b, n));
		for (unsigned field = 0; field < 10; field++) {
			st_vmplan2 invalid = p;
			if (field == 0) invalid.count = 0;
			if (field == 1) invalid.count = 65;
			if (field == 2) invalid.key.request = 0;
			if (field == 3) memset(invalid.key.binding.session, 0, 16);
			if (field == 4) memset(invalid.key.binding.incarnation, 0, 16);
			if (field == 5) memset(invalid.key.target, 0, 16);
			if (field == 6) invalid.lanes[0].id = 0;
			if (field == 7) invalid.lanes[0].capacity = 0;
			if (field == 8) invalid.lanes[0].capacity = ST_VMWINDOW_MAX+1;
			if (field == 9) invalid.lanes[0].direction = 3;
			memset(encoded, 0xa5, sizeof encoded);
			assert(st_vmplan2_encode(encoded, n, &invalid) < 0);
			for (size_t i = 0; i < sizeof encoded; i++) assert(encoded[i] == 0xa5);
		}
		memset(encoded, 0xa5, sizeof encoded);
		assert(st_vmplan2_encode(encoded, n-1, &p) < 0);
		for (size_t i = 0; i < sizeof encoded; i++) assert(encoded[i] == 0xa5);
		st_vmhello2_windows budget = {ST_VMWINDOWS_MAX_BYTES, ST_VMWINDOW_MAX, ST_VMWINDOWS_MAX_CHANNELS};
		st_vmwindows_channel client[64], server[64], saved[64];
		assert(st_vmplan2_local(client, &p, &p.key, &budget, false) == 0);
		assert(st_vmplan2_local(server, &p, &p.key, &budget, true) == 0);
		for (size_t i = 0; i < p.count; i++) {
			assert(client[i].id == server[i].id && client[i].capacity == server[i].capacity);
			assert(client[i].direction != server[i].direction && client[i].direction == p.lanes[i].direction);
		}
		memset(client, 0xa5, sizeof client); memcpy(saved, client, sizeof saved);
		for (unsigned field = 0; field < 4; field++) {
			st_vmwindows_key wrong = p.key;
			if (field == 0) wrong.binding.session[0] ^= 1;
			if (field == 1) wrong.binding.incarnation[0] ^= 1;
			if (field == 2) wrong.target[0] ^= 1;
			if (field == 3) wrong.request ^= 1;
			assert(st_vmplan2_local(client, &p, &wrong, &budget, false) < 0 && !memcmp(client, saved, sizeof saved));
		}
		budget = (st_vmhello2_windows){1, 1, 1};
		if (p.count > 1 || p.lanes[0].capacity > 1) assert(st_vmplan2_local(client, &p, &p.key, &budget, false) < 0 && !memcmp(client, saved, sizeof saved));
		if (p.count == 2) {
			st_vmplan2 pair = p; pair.lanes[0].capacity = pair.lanes[1].capacity = 8;
			const st_vmhello2_windows limits[] = {{8, 8, 2}, {16, 7, 3}, {16, 16, 1}};
			for (size_t i = 0; i < sizeof limits/sizeof *limits; i++)
				assert(st_vmplan2_local(client, &pair, &pair.key, &limits[i], false) < 0 && !memcmp(client, saved, sizeof saved));
		}
		/* Both codec alias directions and in-place local direction conversion. */
		union { st_vmplan2 plan; uint8_t bytes[sizeof(st_vmplan2)+ST_VMPLAN2_MAX]; } alias;
		memcpy(alias.bytes, b, n); assert(st_vmplan2_decode(&alias.plan, alias.bytes, n) == 0);
		assert(st_vmplan2_encode(alias.bytes, n, &alias.plan) == 0 && !memcmp(alias.bytes, b, n));
		st_vmplan2 copy = p;
		budget = (st_vmhello2_windows){ST_VMWINDOWS_MAX_BYTES, ST_VMWINDOW_MAX, ST_VMWINDOWS_MAX_CHANNELS};
		assert(st_vmplan2_local(copy.lanes, &copy, &copy.key, &budget, true) == 0);
		for (size_t i = 0; i < p.count; i++) assert(copy.lanes[i].direction == server[i].direction);
		assert(st_vmplan2_encode(encoded, n, &p) == 0);
		assert(putchar(1) != EOF && fwrite(encoded, 1, n, stdout) == n);
	}
	assert(!ferror(stdin)); return 0;
}
