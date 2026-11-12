#ifndef ST_VMCHANNELS2_PRIVATE_H
#define ST_VMCHANNELS2_PRIVATE_H
#include "sting/vmchannels2.h"
#include "sting/vmreply.h"
/* Library-private layout for the future serialized transport implementation.
 * Never install/expose this as an application I/O or mutable-ledger API. */
struct st_vmchannels2 {
	st_vmready2_stream *stream;
	st_vmadmit *admission;
	st_vmhello_binding binding;
	st_vmhello2_contract contract;
	bool server;
	bool closed, claimed;
	/* Channel-0 control frame a data-phase reader consumed but does not own:
	 * a terminal Reply can land while a lane drain holds the stream. The
	 * reply exchange drains this stash before reading the transport. */
	bool stashed;
	st_vmwire_header stash_header;
	uint8_t stash_payload[ST_VMREPLY_SIZE];
};
#endif
