# VM completion replies (`vmwire: ReplyServer2`, `ReplyClient2`, C `st_vmreply2`)

`ReplyServer2` (server) and `ReplyClient2` (client) own one bounded v2
completion-reply exchange per admitted operation, after the channel-data or
non-exec dispatch phase. Both wrap the 128-byte `BrokerReply`/`st_vmreply`
codec (kind `Reply`, `ReplySize` payload); the v2 admission reply stays a
separate phase.

## Association

The reply binds the admitted agreement's exact immutable association —
binding, target, request ID and operation — never peer-derived fields. The
client verifies kind + request at the header and the whole association +
`ReplyCompleted` phase before delivery; a forged, replayed or mismatched
frame fences owner and transport before any reply is delivered.

## Settlement precondition

Exec: the reply owner consumes the channel-data owner and requires
whole-plan `ChannelsSettled`/`st_vmdata2_channels_settled` evidence — a
completion reply cannot leave/arrive while any required lane is unended or
undrained. Non-exec: the owner consumes the session after dispatch
postconditions; the agreement must name a non-exec operation.

## Deadlines and fencing

Every send/receive is bounded by the admission grant expiry, caller
deadline/context and a five-second cap. The send commits the outgoing
sequence only after the whole header+payload write; the receive delivers
only after the whole frame validates. Any partial, truncated, mismatched,
malformed or timed-out I/O fences the owner and the raw transport — no
retry, no partial commitment.

## Serialization

`TakeSession`/`st_vmreply2_take_session` relinquishes a fresh session for
the next serialized request only after a committed non-exec send or a
completed non-exec receive; a consumed data owner relinquishes nothing.

## Limits

A committed reply is a **claim**, not evidence of remote processing, guest
cleanup or host Apply. Dispatch postconditions and lease/resource cleanup
are established by the caller before `Send` and independently verified;
execution dispatch remains separately required.
