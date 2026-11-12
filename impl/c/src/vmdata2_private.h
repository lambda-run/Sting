#ifndef ST_VMDATA2_PRIVATE_H
#define ST_VMDATA2_PRIVATE_H
#include "sting/vmdata2.h"
#include "sting/vmready2.h"
/* Borrowed internal views for owning buffer layers; no authority granted. */
st_vmwindows *st_vmdata2_windows(const st_vmdata2 *);
const st_vmwindows_key *st_vmdata2_key(const st_vmdata2 *);
#endif
st_vmready2_stream *st_vmdata2_stream(const st_vmdata2 *);
st_vmchannels2 *st_vmdata2_session(const st_vmdata2 *);
uint64_t *st_vmdata2_sequence(st_vmdata2 *);
