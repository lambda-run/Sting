# Proposed channel transport extension

Status: implementation design, **not supported or enabled**. Current wire
operation/control owners remain v1; v1 has no credit or drain-acknowledgement
kinds. Explicit local v2 header/credit codecs and decoders are now implemented
and pinned in `spec/vm-wire2.md`. Separate optional TLS helpers now pin ALPN
`sting-vmwire/2` (`docs/vm-tls-design.md`); Go/C v2 readiness I/O is implemented,
and audited in `docs/vm-ready2-audit.md`. Stream-bound budget ownership is now
implemented in `spec/vm-channel-admission.md`; the serialized admission exchange
and byte/credit/EOF/drain owner are now implemented in
`spec/vm-admission-replies2.md` and `spec/vm-data2.md`. The data owner transports
one admitted plan; it still does not authorize dispatch, current leases, cleanup
or capacity/ID release.
The local v2 hello schema and negotiator now agree exact sandbox/channel budgets
(`spec/vm-hello2.md`), separately from any readiness I/O owner or admission.
The local models in `spec/vm-channel-window.md` and `spec/vm-channel-plans.md`
implement accounting only. This document does not authorize changing v1's
accepted kinds or enabling exec in the current control owners.

## Explicit protocol separation

Use a separately pinned protocol version and dedicated ALPN for the extension.
Do not automatically detect, upgrade or downgrade after seeing peer bytes.
An explicitly constructed v1 decoder must continue rejecting v2 headers/kinds;
an explicitly constructed v2 decoder must reject v1 bytes. Establish exact
version agreement before post-ready operations, with fresh binding/nonces on
any new connection. Existing v1 control exchanges remain usable and unchanged.
Version-specific shared vectors, codecs, decoders, hello capability validation
and real pinned-TLS interoperability are required before introducing a v2 owner.

The proposed v2 framing retains the bounded 32-byte header and existing data,
EOF and request-cancel layouts, adding two version-specific kinds:

- **credit**: nonzero request/channel, exactly eight payload bytes containing
  positive big-endian byte credit, bounded by the channel's locally agreed
  window. Reject shape, direction, association and overflow before allocation.
- **drained**: nonzero request/channel, zero payload bytes. Exactly one receiver
  acknowledgement after peer EOF, all accepted data consumed and every staged
  outgoing credit frame settled. It is channel-byte settlement, not process exit,
  operation completion or resource cleanup.

V2 framing now pins credit=8 and drained=9 in `spec/vm-wire2.md` with shared
vectors and separate APIs. Exact v2 ALPN `sting-vmwire/2` is implemented; v2
capability/channel-budget agreement is specified and locally implemented in
`spec/vm-hello2.md`; owning readiness and stream integration remain pending.
Do not insert these kinds into
the v1 enum as a compatibility shortcut. Continuous direction-local sequence numbers
still cover every kind and channel; no channel-local sequence resets are allowed.

## Open and admission

For initial exec only, the typed request's unique stdin/stdout/stderr channel IDs
are its complete proposed channel set; PTY uses stdin and combined output. There
is no unsolicited peer channel-open or dynamically created file channel.
Derive complementary local directions from the locally authorized exec mode,
not peer data. Trusted limits must produce matching per-channel windows and a
per-request reservation, under a separate session-wide admission owner.

No channels become active merely because the request decoded. The server must
authorize the current request, reserve its actual resources and channel plan,
and fully commit accepted before issuing any channel credit/data. The client
must receive and validate accepted before issuing initial output credit or stdin
data. The server grants stdin credit; the client grants stdout/stderr credit.
Every channel starts with zero credit. A direct completed rejection opens no
channels and must represent rejection before side effects, established by the
actual dispatcher rather than inferred from its reply codec.

The owner must serialize full-write commits before processing dependent peer
messages. It must handle TLS-buffered coalesced accepted/credit/data frames
without resetting the decoder or allocating/read-ahead queues.

## Data, EOF and drain ownership

Both sides reserve whole data frames against committed credit before payload
allocation/read. A sender reserves credit while one immutable frame is being
written; a receiver keeps bytes charged through actual consumer delivery.
Receive capacity must not be released on parse/enqueue. New credit requires a
separate bounded full write. Enforce channel and session reservations together;
neither small frames nor many idle channels can evade the aggregate cap.

EOF is a zero-byte channel frame, not operation completion. A sender may stage
it with zero byte credit, but not ahead of a pending data write. A receiver
continues draining already accepted data after EOF. Credit may legitimately
cross an EOF write; retain/account it within the channel bound, without
authorizing any more data. Keep identities/counters alive for crossing messages.

Only after buffered data and pending credit writes settle may a receiver send
drained. Its full-write commit is local acknowledgement-sent evidence. The
sender may accept drained only after its own full EOF write; repeated/early or
wrong-direction acknowledgements fail terminally. Credit after a received
drained acknowledgement also fails: it would contradict peer settlement.
No per-channel reset is supported initially; interruption uses the whole-request
cancel lifecycle below, or terminal transport failure. Never treat an arbitrary
EOF, reset, timeout or failed local write as drained acknowledgement.

For successful exec completion the dispatcher must independently establish
process exit/reaping and relevant sandbox postconditions, and both endpoints'
required channel EOF/drain ownership must settle. A completed reply cannot
stand in for missing channel acknowledgement. Preserve nonzero exit versus
Linux-signal termination, and do not equate exec completion with a passed judge.

## Cancellation and transport failure

Cancel remains a whole-request request, not acknowledgement. Stop producing
new data, but settle an already-started complete frame before sending EOF, or
close terminally on a partial/ambiguous write. Never refund/retry bytes whose
remote processing is unknown. Bound control progress and cleanup independently
from a stalled user terminal; credit does not justify unbounded output queues.

After cancellation is admitted, an owned bounded discard sink may consume
remaining credited bytes as part of channel settlement. This is an explicit
consumer, not permission to release reservations for undelivered queued bytes.
The trusted cancellation owner must coordinate closing producers, draining or
discarding bounded output, EOF/drained exchanges, and actual whole-tree cleanup.
It may emit completed-cancelled only after these postconditions are established.
If cleanup cannot be established, fence/recover through leases rather than
inventing an acknowledgement. A successful operation racing cancel is still a
successful completion claim, not proof cancellation was acted upon.

Disconnect, expiry, malformed traffic or exhausted counters abort locally and
invalidate the transport incarnation. Guest-side lease/process-tree cleanup and
explicit reconciliation of unknown mutation outcomes remain required. Closing
local plans proves neither remote acknowledgement nor physical cleanup.

## Required implementation evidence

Before enabling exec: pin the v2 schema and shared malformed vectors; implement
matching Go/C version-specific codecs/decoders, sender/receiver drain states,
session-wide admission, immutable bounded byte owners and fair scheduling;
exercise real fragmented/coalesced TLS, crossing EOF/credit/cancel, output stalls,
partial writes, counter exhaustion, cancellation and teardown under race and
sanitizers on native macOS and Linux. Integrate current target/content leases and
actual resource-owning dispatch separately, with real sandbox/process-tree
postcondition tests. The production no-NIC VM/bootstrap/enforcement and host
Apply gates are unchanged and still absent.

Local Go/C window and plan models now implement drain-acknowledgement stages and
whole-plan settlement checks, separately from byte-EOF evidence. These remain
model transitions: transport-bound association, actual delivery/full-write
ownership, remote I/O and resource postconditions still require integration.

The serialized byte phase now exists in Go `ChannelData2` and C `st_vmdata2`
(`spec/vm-data2.md`). Each owner claims exactly one already admitted plan and
serializes Data/Credit/End/Drained with bounded credit, one-frame delivery,
send commits on bounded-outbox enqueue fenced by a fifteen-minute write
deadline, a five-second cap, non-fencing `ErrQueueFull` backpressure and
terminal fencing. It still performs no
dispatch, holds no current resource/content lease, exposes no release/reuse API
and proves nothing about remote completion or cleanup. Exec remains disabled.
