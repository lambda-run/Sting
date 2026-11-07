#include "sting/vmchannels2.h"
#include "sting/base.h"
#include "vmready2_private.h"
#include "vmchannels2_private.h"
#include <stdlib.h>
#include <string.h>

static int error(void) { st_seterr("vmwire: invalid v2 channel session ownership"); return -1; }
st_vmchannels2 *st_vmchannels2_new(st_vmready2_stream *s, const st_vmhello_binding *expected, bool server)
{
	st_vmhello_binding binding; st_vmhello2_contract contract;
	if (!expected || st_vmready2_inspect(s, server, &binding, &contract) < 0 || memcmp(expected, &binding, sizeof binding)) { error(); return NULL; }
	st_vmadmit *a = st_vmadmit_new(&binding, &contract.windows);
	if (!a) return NULL;
	st_vmchannels2 *owner = st_xcalloc(1, sizeof *owner);
	if (st_vmready2_claim(s, server, &binding, &contract) < 0) { st_vmadmit_free(a); free(owner); return NULL; }
	owner->stream = s; owner->admission = a; owner->binding = binding; owner->contract = contract; owner->server = server; return owner;
}
void st_vmchannels2_close(st_vmchannels2 *s)
{
	if (!s || s->closed) return;
	s->closed = true; st_vmadmit_abort(s->admission);
	st_vmready2_stream_free(s->stream); s->stream = NULL;
}
void st_vmchannels2_free(st_vmchannels2 *s)
{
	if (!s) return;
	st_vmchannels2_close(s); st_vmadmit_free(s->admission); free(s);
}
int st_vmchannels2_reserve(st_vmchannels2 *s, const st_vmwindows_key *k, const st_vmwindows_channel *channels, size_t n)
{
	if (!s || s->closed || s->claimed) return error();
	return st_vmadmit_reserve(s->admission, k, channels, n);
}
int st_vmchannels2_step(st_vmchannels2 *s, const st_vmwindows_key *k, uint32_t channel, uint8_t action, uint32_t n)
{
	if (!s || s->closed || s->claimed) return error();
	if (st_vmadmit_step(s->admission, k, channel, action, n) < 0) { st_vmchannels2_close(s); return -1; }
	return 0;
}
int st_vmchannels2_get_usage(const st_vmchannels2 *s, st_vmadmit_usage *out)
{
	if (!s) return error();
	return st_vmadmit_get_usage(s->admission, out);
}
bool st_vmchannels2_locally_ended(const st_vmchannels2 *s, const st_vmwindows_key *k) { return s && !s->closed && st_vmadmit_locally_ended(s->admission, k); }
bool st_vmchannels2_channels_settled(const st_vmchannels2 *s, const st_vmwindows_key *k) { return s && !s->closed && st_vmadmit_channels_settled(s->admission, k); }
