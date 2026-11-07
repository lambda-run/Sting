#ifndef ST_VMCHANNELS2_PRIVATE_H
#define ST_VMCHANNELS2_PRIVATE_H
#include "sting/vmchannels2.h"
/* Library-private layout for the future serialized transport implementation.
 * Never install/expose this as an application I/O or mutable-ledger API. */
struct st_vmchannels2 {
	st_vmready2_stream *stream;
	st_vmadmit *admission;
	st_vmhello_binding binding;
	st_vmhello2_contract contract;
	bool server;
	bool closed, claimed;
};
#endif
