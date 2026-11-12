# V2 channel data phase (byte / credit / EOF / drain owner)

Status: Go `ChannelData2` and C `st_vmdata2` implement the serialized data phase
for **one already-admitted request plan** over an already-bound v2 session. They
consume the session at construction, claim exactly one reserved plan for byte
ownership and serialize one frame at a time. They expose **no dispatch, process
launch, resource lease, cleanup proof, capacity/ID release or operation
completion authority**. Exec remains refused.

Go `ChannelBuffered2` (`buffered2.go`) and C `st_vmbuffered2`
(`vmbuffered2.c`, `sting/vmbuffered2.h`) layer owned bounded input/output
buffers on top of the serialized owner: per-lane queues capped at the
immutable admitted capacity (credit never justifies unbounded output),
round-robin send pumps gated on committed peer credit (`Enqueue` fills a
lane's owned backlog, `Pump` sends one bounded frame per call), owned receive staging
that stays bounded because honest peers only ever hold granted credit, and
control operations (credit/EOF/drained) that interleave between bounded
pumps rather than queueing behind bulk writes.

This phase follows admission (`vm-admission-replies2.md`) and is the transport
counterpart of the local window/plan models (`vm-channel-window.md`,
`vm-channel-plans.md`). It adds no v1 frame kind and no v2 framing change: Data
and End are the existing shared kinds; Credit and Drained are the existing v2
kinds. The owner consumes the continuous v2 decoder exactly where admission left
it, so data frames continue the same per-direction sequence space.

## Ownership

`NewChannelData2(session, key)` / `st_vmdata2_new(session, key)`:

- requires a live bound session that has not been terminally closed or already
  claimed by another owning phase;
- requires the exact trusted binding `key.Binding` and an already reserved plan
  matching `key.Binding`, `key.Target`, nonzero `key.Request`;
- **claims** that plan exactly once. A second claim, wrong target, wrong request,
  zero target, changed binding or a session already used by another owner fails;
- on failure leaves the caller's session open and intact;
- on success transfers the only usable session alias (Go clears the caller value;
  C relinquishes the session pointer) and retains the private decoder, TLS
  connection, ledger and plan windows.

A Go copy/default value or a C alias retained after transfer is not a second
owner. Construction does not reserve capacity, authorize an operation, establish a
resource lease or prove that the peer admitted the plan; it only accepts a plan
that admission already reserved.

## Frame policy

Every receive is exactly one bounded frame, validated before delivery against
the exact plan:

| Incoming kind | Allowed local lane | Length | Additional check |
| --- | --- | --- | --- |
| Data | Receive | 1..65536 | charges receive credit before delivery |
| End | Receive | 0 | peer byte EOF |
| Credit | Send | 8 | decode 1..1048576, then grant send credit |
| Drained | Send | 0 | only after local send EOF |

Any other kind, unknown channel, wrong request ID, wrong direction, non-contiguous
sequence, oversized payload, zero-length Data, bad credit encoding or credit over
the per-channel limit terminally fences the owner. An exhausted outgoing sequence
space is refused before any frame is written and fences the owner. Accepted
frames are never retransmitted, reordered or resynchronized, and a caller must
still process one frame before starting the next operation; the bounded
outbox and session-reader read-ahead described below are transport plumbing,
not an application queue.

Outgoing frames mirror the plan's **local** directions:

| Operation | Local lane | Frame |
| --- | --- | --- |
| `SendData` | Send | Data, 1..65536 bytes, within current send credit |
| `SendEnd` | Send | End, zero bytes |
| `GrantCredit` | Receive | Credit, 1..1048576 |
| `SendDrained` | Receive | Drained, zero bytes |

Local receive lanes never accept Data until credit has been granted and fully
written. Byte EOF uses no credit, so a peer may end a lane without sending bytes.
Local send lanes never accept credit beyond their immutable capacity.
`SendDrained` is refused before EOF was received, while buffered bytes remain, or
before any staged grant settled; peer `Drained` is refused before local EOF was
fully written.

Each operation stages its window transition first, performs the complete frame
write/read, and commits the transition only after success. Go commits a send
when its frame is accepted into the bounded outbox; C commits after its
synchronous full write. A Go send that cannot even be queued returns retryable
`ErrQueueFull` and the lane is unstaged — charged credit refunded, staged
EOF/drain flags cleared — as backpressure, not a fence. Once a frame is
accepted for writing, a partial, ambiguous or failed write never retries and
never refunds; the owner is fenced. Received Data
is charged against credit **before** allocation/delivery. Go releases that charge
only after the delivery callback returns successfully; C releases it before
invoking the synchronous callback so the callback can safely free/restart the
owner. A Go callback error fences the owner rather than pretending the bytes were
consumed. The C callback has no error return; it must synchronously consume/copy
the borrowed bytes, or close/free its owner. Received data is borrowed only for
the callback, and must not be accessed after freeing/restarting the C owner.

## Deadlines and cancellation

Each operation is bounded by the earlier of the caller context/deadline and a
fresh five-second `DataTimeout` cap. The C deadline is absolute monotonic time;
zero selects the cap alone and negative values are invalid.
The cap is tightened, never extended. Go installs no socket deadlines in the
data phase — a deadline firing mid-record on `tls.Conn` latches a permanent
conn error, and plaintext already drained into TLS buffers is invisible to
fd polling. Instead a dedicated session-reader goroutine streams records into
a bounded 128-chunk in-memory queue and reads carry an emulated deadline over
that queue. Writes enqueue to a bounded 512-entry FIFO outbox drained by a
dedicated `writeLoop` goroutine; each queued frame is fenced by `writeFence`
(fifteen minutes), enforced by a raw-close timer, so a peer that never drains
is fenced while ordinary congestion is not. Go joins its cancellation
callback before completion; C detaches watches/timers
before completion and checks final monotonic time before publishing a result.

Cancellation or expiry after an operation starts terminally fences/closes the
owner. Pre-cancelled Go contexts and already-expired/invalid C deadlines start no
operation and preserve the caller-owned owner. No automatic cancellation frame,
drain acknowledgement or cleanup claim is sent. A C completion callback may free
its completed pending handle immediately and may free/restart the owner; all old
watches/timers are detached before that callback. A completed pending handle
holds no owner and cannot cancel a later operation. An asynchronous C rejection
or expiry frees the owner and calls back with NULL; a validation/start failure
returns NULL without a callback, and preserves the caller's owner (fenced for
protocol/I/O errors, unchanged for transient misuse).

Each C receive starts with a zero-delay loop timer so frames already buffered by
OpenSSL progress without another kernel-readability event. This never invokes a
completion inline, reads ahead, resets the decoder, or extends the deadline.

## Polling, backpressure and lane flags

`Poll` / `st_vmdata2_poll` is `Receive`'s ctx-bounded variant: a caller
deadline strictly inside the cap bounds the wait (Go polls the session-reader
queue, never the socket, then applies the full cap once a frame begins) and
returns `ErrIdle` / `ST_VMDATA2_IDLE` without fencing, letting a full-duplex
driver interleave sends with short non-fatal read checks. `Receive` itself
stays strict: any expiry or cancellation fences the owner.

`ErrQueueFull` is congestion, not a protocol fault. A Go send whose frame
cannot be queued to the outbox returns it with the staged transition rolled
back, as above. `ChannelBuffered2.Enqueue` reports it when a send lane's
owned backlog reaches its immutable capacity — the caller keeps the chunk
and retries — and `ChannelBuffered2.Pump` surfaces it after restoring the
popped bytes to the lane head. The C data owner keeps synchronous writes and
has no queue-full outcome.

`RecvFlags` reports one receive lane's committed ended/settled/drained flags
from the ledger: the peer's byte EOF, the byte settlement a Drained
acknowledgement requires, and the committed local Drained write. They are
authoritative because any serialized receive may already have consumed the
lane's End frame — events a driver's own callback observed cannot substitute.

`SendOutcome` (`ChannelData2.SendOutcome` and `ChannelSession2.SendOutcome`)
writes one `ReplyCompleted`-phase reply frame bound to the plan's request
association **without** requiring whole-plan settlement: it is the terminal
outcome owed to the peer when exec dispatch fails before channel settlement,
instead of an abrupt transport loss. The write is bounded by the caller
context, steps no window, commits no outgoing sequence, and the caller still
fences the owner afterwards — a returned error means only that the outcome
could not be written. The settled-only reply invariant
(`vm-replies2.md`) therefore holds only on the success path.

`SendSignal` (`ChannelData2.SendSignal`, C `st_vmdata2_signal` /
`st_vmexec_signal`) writes one channel-0 Signal frame — one payload byte, a
guest signal number — to the bound session's owner. Unlike `SendOutcome` it
**commits** the sequence it consumes: the frame rides mid-flight next to lane
traffic, so it must occupy a sequence number or the peer's continuous-sequence
check would reject the next frame. No window is stepped and no lane flag
changes; a Signal has no channel state of its own. Inbound, a channel-0 frame
is a control event, not a lane violation: a whole Reply is stashed for the
reply exchange as before, and a one-byte Signal is delivered to the receive
callback as a non-terminal event (`ChannelEvent2.Signal` /
`st_vmdata2_event.signal`) — any other channel-0 shape is a protocol fault.
The broker's exec loop turns the event into a guest process-group signal;
frontends use it to forward a host ^C/^\ to the remote exec, the only reach
into an in-flight operation while dispatch serializes.

## Settlement semantics

`LocallyEnded` / `st_vmdata2_locally_ended` reports only local receive-drain
writes and local send-EOF full writes. `ChannelsSettled` /
`st_vmdata2_channels_settled` additionally reports peer `Drained` claims recorded
on local Send lanes. Neither value proves:

- that the peer processed, dispatched or completed the operation;
- that a process exited;
- that OS resources were reclaimed;
- that a current resource/content lease is still held;
- that capacity, channel IDs or reservations may be released or reused.

`Close` fences every lane and the raw transport idempotently; it acknowledges no
remote cancellation and releases no ledger capacity or channel ID. There is no
release/reuse API. Reservations remain for the admission-owner lifetime.

## Remaining gates

Not enabled by this owner:

- process dispatch or exec authorization;
- current operation/resource/content lease ownership and revocation;
- independent resource cleanup postconditions;
- capacity/channel-ID release or reuse;
- simultaneous reset/cancellation acknowledgement semantics;
- production isolation/transport/bootstrap.

Exec remains refused until those postconditions exist. Drained claims and local
EOF are accounting evidence only, never cleanup proof.

## Verification

Go data tests cover constructor ownership/copy rejection, a bidirectional
three-lane exchange (stdin bytes/EOF, stdout/stderr grants/bytes/EOF and both
drain directions), full local/peer settlement, credit/direction/oversize
enforcement, malformed-frame fencing, delivery failure, receive expiry,
pre-cancelled context and a nil callback. It also covers outgoing sequence
exhaustion fencing before a write. C unit tests cover plan claims
(`st_vmadmit_claim`) and immutable lane snapshots (`st_vmwindows_lane`), including
wrong binding/target/request, double claim, NULL arguments and aborted plans.

Real Go↔C TLS interop passes both roles: C `server-data`/`client-data` fixtures run
the same ordered duplex transcript against the Go owner, and Go runs the C data
owner in both roles. Negative cases prove the C server rejects no-credit,
unknown-channel, wrong-direction credit, wrong request and wrong sequence; the C
client rejects no-credit and wrong-direction credit; local overdraw /
drained-before-EOF operations are refused without sending, and both C roles
refuse an exhausted outgoing sequence before writing any frame. The interop passes
ordinary, Go `-race`, C ASan/UBSan peer and C TSan peer runs natively. Full native
transport gates pass ordinary (baseline/readiness/receive2/admission/data
137.821/73.849/13.744/11.899/1.344 s plus four corpus shards), sanitizer
(145.312/78.289/14.690/12.798/1.741 s plus shards) and TSan
(1.549/114.726/68.692/24.958/17.684/15.661/3.103 s plus sixteen shards). The
complete Go transport package passes (81.811 s). Complete guest C `make test`
passes with all C suites and real sandbox/cgroups; guest data interop passes with
ordinary (1.077 s) and ASan/UBSan (1.179 s) peers. Linux C TSan cannot run in that
guest (`FATAL: ThreadSanitizer: unexpected memory mapping`), an environment
limitation rather than a pass. These are transport components, not full
application or production isolation gates (see `docs/macos.md`).
