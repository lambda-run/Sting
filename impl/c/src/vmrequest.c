#include "sting/vmrequest.h"
#include "vmrequest_private.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

static int bad(void) { st_seterr("vmwire: invalid or unsupported broker request"); return -1; }
static bool nz(const uint8_t *p, size_t n)
{
	for (size_t i = 0; i < n; i++) if (p[i]) return true;
	return false;
}
static uint64_t get(const uint8_t *p, size_t n)
{
	uint64_t v = 0;
	for (size_t i = 0; i < n; i++) v = (v << 8) | p[i];
	return v;
}
static void put(uint8_t *p, uint64_t v, size_t n)
{
	for (size_t i = n; i; i--) { p[i-1] = (uint8_t)v; v >>= 8; }
}
static bool text(st_vmrequest_bytes b, size_t max)
{
	return b.size <= max && (!b.size || (b.data && !memchr(b.data, 0, b.size)));
}
static bool cwd(st_vmrequest_bytes b)
{
	if (!text(b, 4096)) return false;
	if (!b.size) return true;
	size_t start = 0, depth = 0;
	for (size_t i = 0; i <= b.size; i++) if (i == b.size || b.data[i] == '/') {
		size_t n = i - start;
		if (!n || n > 255 || ++depth > 64 || (n == 1 && b.data[start] == '.') ||
		    (n == 2 && b.data[start] == '.' && b.data[start+1] == '.')) return false;
		start = i + 1;
	}
	return true;
}
/* Env ref names (commit/load) are plain dir names: letters, digits, '.',
 * '_' and '-', never leading '.' — the broker maps them under envs/. */
static bool refname(st_vmrequest_bytes b)
{
	if (!b.size || b.size > 255 || !b.data || b.data[0] == '.') return false;
	for (size_t i = 0; i < b.size; i++) {
		uint8_t c = b.data[i];
		if (!(c >= 'A' && c <= 'Z') && !(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9') &&
		    c != '.' && c != '_' && c != '-') return false;
	}
	return true;
}

static bool name(st_vmrequest_bytes b)
{
	if (!b.size || b.size > 255 || !b.data) return false;
	for (size_t i = 0; i < b.size; i++) {
		uint8_t c = b.data[i];
		if (c != '_' && !(c >= 'A' && c <= 'Z') && !(c >= 'a' && c <= 'z') && !(i && c >= '0' && c <= '9')) return false;
	}
	return true;
}
static int compare(st_vmrequest_bytes a, st_vmrequest_bytes b)
{
	int rc = memcmp(a.data, b.data, a.size < b.size ? a.size : b.size);
	return rc ? rc : a.size < b.size ? -1 : a.size > b.size;
}
static int size(const st_vmrequest *r, size_t *out)
{
	if (!r || !st_vmhello_binding_valid(&r->binding) || !nz(r->target, 16)) return bad();
	switch (r->operation) {
	case ST_VMREQUEST_CREATE:
		if (!nz(r->body.create.project, 32) || !nz(r->body.create.environment, 32) || !st_vmhello_contract_valid(&r->body.create.contract)) return bad();
		*out = 96; return 0;
	case ST_VMREQUEST_DESTROY: case ST_VMREQUEST_LIST: *out = 0; return 0;
	case ST_VMREQUEST_DIFF:
		if (!nz(r->body.baseline, 32)) return bad();
		*out = 32; return 0;
	case ST_VMREQUEST_COMMIT: case ST_VMREQUEST_LOAD:
		if (!refname(r->body.name)) return bad();
		*out = 2 + r->body.name.size; return 0;
	case ST_VMREQUEST_MANAGE: {
		const st_vmrequest_manage *m = &r->body.manage;
		switch (m->action) {
		case ST_VMMANAGE_STAT: case ST_VMMANAGE_ROLLBACK:
			if (!refname(m->name) || m->name2.size) return bad();
			*out = 3 + m->name.size; return 0;
		case ST_VMMANAGE_DIFF:
			if (!refname(m->name) || !refname(m->name2)) return bad();
			*out = 5 + m->name.size + m->name2.size; return 0;
		case ST_VMMANAGE_GC:
			if (m->name.size || m->name2.size) return bad();
			*out = 1; return 0;
		}
		return bad();
	}
	case ST_VMREQUEST_EXEC: {
		const st_vmrequest_exec *e = &r->body.exec;
		if (!e->argc || e->argc > ST_VMREQUEST_ITEMS || e->envc > ST_VMREQUEST_ITEMS || !e->argv[0].size ||
		    !cwd(e->cwd) || !e->input || !e->output || e->input == e->output || e->pty > 1) return bad();
		if ((e->pty && (e->error || !e->rows || !e->cols || e->rows > 4096 || e->cols > 4096)) ||
		    (!e->pty && (!e->error || e->error == e->input || e->error == e->output || e->rows || e->cols))) return bad();
		size_t n = 28 + e->cwd.size;
		for (size_t i = 0; i < e->argc; i++) {
			if (!text(e->argv[i], ST_VMREQUEST_STRING)) return bad();
			n += 4 + e->argv[i].size;
		}
		for (size_t i = 0; i < e->envc; i++) {
			if (!name(e->env[i].name) || !text(e->env[i].value, ST_VMREQUEST_STRING) ||
			    (i && compare(e->env[i-1].name, e->env[i].name) >= 0)) return bad();
			n += 4 + e->env[i].name.size + e->env[i].value.size;
		}
		if (n > ST_VMREQUEST_EXEC_MAX) return bad();
		*out = n; return 0;
	}
	default: return bad();
	}
}

int st_vmrequest_check(const st_vmrequest *r, const st_vmrequest_policy *p)
{
	size_t n;
	int sz = size(r, &n);
	if (sz < 0 || !p || !st_vmhello_binding_valid(&p->binding) || !nz(p->target, 16) ||
	    !st_vmhello_contract_valid(&p->contract) || (p->allowed & ~ST_VMREQUEST_ALL) ||
	    !(p->allowed & (1u << (r->operation-1))) || memcmp(&r->binding, &p->binding, sizeof p->binding) || memcmp(r->target, p->target, 16)) return bad();
	if (r->operation == ST_VMREQUEST_CREATE) {
		const st_vmhello_contract *c = &r->body.create.contract;
		int pe = memcmp(r->body.create.project, p->project, 32);
		int ee = memcmp(r->body.create.environment, p->environment, 32);
		if (c->capabilities != p->contract.capabilities || c->memory != p->contract.memory || c->pids != p->contract.pids ||
		    pe || ee) return bad();
	}
	if (r->operation == ST_VMREQUEST_DIFF && memcmp(r->body.baseline, p->baseline, 32)) return bad();
	if ((r->operation == ST_VMREQUEST_COMMIT || r->operation == ST_VMREQUEST_LOAD) && !refname(r->body.name)) return bad();
	return 0;
}

int st_vmrequest_encode(st_buf *out, const st_vmrequest *r)
{
	size_t n;
	if (!out || size(r, &n) < 0) return bad();
	uint8_t *p = st_xcalloc(ST_VMREQUEST_PREFIX + n, 1), *b = p + ST_VMREQUEST_PREFIX;
	p[0] = 1; p[1] = r->operation; put(p+4, n, 4);
	memcpy(p+8, r->binding.session, 16); memcpy(p+24, r->binding.incarnation, 16); memcpy(p+40, r->target, 16);
	if (r->operation == ST_VMREQUEST_CREATE) {
		const st_vmrequest_create *c = &r->body.create;
		memcpy(b, c->project, 32); memcpy(b+32, c->environment, 32);
		put(b+64, c->contract.capabilities, 8); put(b+72, c->contract.memory, 8); put(b+80, c->contract.pids, 4);
		put(b+84, c->flags, 4);
	} else if (r->operation == ST_VMREQUEST_DIFF) memcpy(b, r->body.baseline, 32);
	else if (r->operation == ST_VMREQUEST_COMMIT || r->operation == ST_VMREQUEST_LOAD) {
		put(b, r->body.name.size, 2);
		memcpy(b+2, r->body.name.data, r->body.name.size);
	}
	else if (r->operation == ST_VMREQUEST_MANAGE) {
		const st_vmrequest_manage *m = &r->body.manage;
		b[0] = m->action; size_t off = 1;
		const st_vmrequest_bytes *names[2] = {&m->name, &m->name2};
		for (size_t i = 0; i < 2; i++) {
			if (!names[i]->size) continue;
			put(b+off, names[i]->size, 2); off += 2;
			memcpy(b+off, names[i]->data, names[i]->size); off += names[i]->size;
		}
	}
	else if (r->operation == ST_VMREQUEST_EXEC) {
		const st_vmrequest_exec *e = &r->body.exec;
		put(b, e->input, 4); put(b+4, e->output, 4); put(b+8, e->error, 4); b[12] = e->pty;
		put(b+16, e->rows, 2); put(b+18, e->cols, 2); put(b+20, e->argc, 2); put(b+22, e->envc, 2); put(b+24, e->cwd.size, 2);
		size_t off = 28;
		if (e->cwd.size) memcpy(b+off, e->cwd.data, e->cwd.size);
		off += e->cwd.size;
		for (size_t i = 0; i < e->argc; i++) {
			put(b+off, e->argv[i].size, 4); off += 4;
			if (e->argv[i].size) memcpy(b+off, e->argv[i].data, e->argv[i].size);
			off += e->argv[i].size;
		}
		for (size_t i = 0; i < e->envc; i++) {
			put(b+off, e->env[i].name.size, 2); put(b+off+2, e->env[i].value.size, 2); off += 4;
			memcpy(b+off, e->env[i].name.data, e->env[i].name.size); off += e->env[i].name.size;
			if (e->env[i].value.size) memcpy(b+off, e->env[i].value.data, e->env[i].value.size);
			off += e->env[i].value.size;
		}
	}
	st_buf_put(out, p, ST_VMREQUEST_PREFIX + n);
	free(p);
	return 0;
}

int st_vmrequest_decode(st_vmrequest *out, const uint8_t *p, size_t n)
{
	if (!out || !p || n < ST_VMREQUEST_PREFIX || n > ST_VMREQUEST_PREFIX + ST_VMREQUEST_EXEC_MAX || p[0] != 1 ||
	    nz(p+2, 2) || nz(p+56, 8) || get(p+4, 4) != n-ST_VMREQUEST_PREFIX) return bad();
	st_vmhello_binding binding;
	memcpy(binding.session, p+8, 16); memcpy(binding.incarnation, p+24, 16);
	return st_vmrequest_decode_body(out, &binding, p+40, p[1], p+ST_VMREQUEST_PREFIX, n-ST_VMREQUEST_PREFIX);
}

int st_vmrequest_decode_body(st_vmrequest *out, const st_vmhello_binding *binding, const uint8_t target[16],
	uint8_t operation, const uint8_t *b, size_t n)
{
	if (!out || !binding || !target || !b || n > ST_VMREQUEST_EXEC_MAX) return bad();
	st_vmrequest r = {.binding = *binding, .operation = operation};
	memcpy(r.target, target, 16);
	if (r.operation == ST_VMREQUEST_CREATE) {
		if (n != 96 || nz(b+88, 8) || get(b+84, 4) & ~(ST_VMCREATE_SHARE_NETNS | ST_VMCREATE_UNCONFINED)) return bad();
		st_vmrequest_create *c = &r.body.create;
		memcpy(c->project, b, 32); memcpy(c->environment, b+32, 32);
		c->contract = (st_vmhello_contract){get(b+64, 8), get(b+72, 8), (uint32_t)get(b+80, 4)};
		c->flags = (uint32_t)get(b+84, 4);
	} else if (r.operation == ST_VMREQUEST_DESTROY || r.operation == ST_VMREQUEST_LIST) {
		if (n) return bad();
	} else if (r.operation == ST_VMREQUEST_MANAGE) {
		if (n < 1) return bad();
		st_vmrequest_manage *m = &r.body.manage;
		m->action = b[0];
		switch (m->action) {
		case ST_VMMANAGE_STAT: case ST_VMMANAGE_ROLLBACK:
			if (n < 3 || (size_t)get(b+1, 2) != n - 3) return bad();
			m->name = (st_vmrequest_bytes){b+3, n-3};
			break;
		case ST_VMMANAGE_DIFF: {
			if (n < 5) return bad();
			size_t k1 = (size_t)get(b+1, 2);
			if (n-3 < k1+2) return bad();
			size_t k2 = (size_t)get(b+3+k1, 2);
			if (k1+5+k2 != n) return bad();
			m->name = (st_vmrequest_bytes){b+3, k1};
			m->name2 = (st_vmrequest_bytes){b+5+k1, k2};
			break;
		}
		case ST_VMMANAGE_GC:
			if (n != 1) return bad();
			break;
		default: return bad();
		}
	} else if (r.operation == ST_VMREQUEST_DIFF) {
		if (n != 32) return bad();
		memcpy(r.body.baseline, b, 32);
	} else if (r.operation == ST_VMREQUEST_COMMIT || r.operation == ST_VMREQUEST_LOAD) {
		size_t kn;
		if (n < 2 || (kn = (size_t)get(b, 2)) != n - 2) return bad();
		r.body.name = (st_vmrequest_bytes){b+2, kn};
		if (!refname(r.body.name)) return bad();
	} else if (r.operation == ST_VMREQUEST_EXEC) {
		if (n < 28 || b[12] > 1 || nz(b+13, 3) || nz(b+26, 2)) return bad();
		st_vmrequest_exec *e = &r.body.exec;
		e->input = (uint32_t)get(b, 4); e->output = (uint32_t)get(b+4, 4); e->error = (uint32_t)get(b+8, 4);
		e->pty = b[12]; e->rows = (uint16_t)get(b+16, 2); e->cols = (uint16_t)get(b+18, 2);
		e->argc = (size_t)get(b+20, 2); e->envc = (size_t)get(b+22, 2); size_t cn = (size_t)get(b+24, 2);
		if (!e->argc || e->argc > ST_VMREQUEST_ITEMS || e->envc > ST_VMREQUEST_ITEMS || cn > 4096 || n-28 < cn + 4*e->argc + 4*e->envc) return bad();
		e->cwd = (st_vmrequest_bytes){b+28, cn}; size_t off = 28 + cn;
		for (size_t i = 0; i < e->argc; i++) {
			if (n-off < 4) return bad();
			size_t an = (size_t)get(b+off, 4); off += 4;
			if (an > ST_VMREQUEST_STRING || an > n-off) return bad();
			e->argv[i] = (st_vmrequest_bytes){b+off, an}; off += an;
		}
		for (size_t i = 0; i < e->envc; i++) {
			if (n-off < 4) return bad();
			size_t kn = (size_t)get(b+off, 2), vn = (size_t)get(b+off+2, 2); off += 4;
			if (kn > 255 || vn > ST_VMREQUEST_STRING || kn+vn > n-off) return bad();
			e->env[i] = (st_vmrequest_env){{b+off, kn}, {b+off+kn, vn}}; off += kn + vn;
		}
		if (off != n) return bad();
	} else return bad();
	size_t expected;
	if (size(&r, &expected) < 0 || expected != n) return bad();
	*out = r;
	return 0;
}

int st_vmrequest_frame(st_vmrequest *out, const st_vmwire_header *h, const uint8_t *p, size_t n)
{
	if (st_vmrequest_header(h) < 0 || h->length != n) return bad();
	return st_vmrequest_decode(out, p, n);
}

int st_vmrequest_header(const st_vmwire_header *h)
{
	uint8_t raw[ST_VMWIRE_HEADER];
	if (!h || h->kind != ST_VMWIRE_REQUEST || h->length < ST_VMREQUEST_PREFIX ||
	    h->length > ST_VMREQUEST_PREFIX+ST_VMREQUEST_EXEC_MAX || st_vmwire_encode(raw, h) < 0) return bad();
	return 0;
}
