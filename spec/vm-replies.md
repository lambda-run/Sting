# VM broker typed replies v1

Go/C fixed payload codecs and pure outstanding-request association checks are
implemented. **No sender, dispatcher, reply lifecycle owner or endpoint is
enabled by this codec.** Valid replies are peer claims, not evidence of enforced
isolation, resource cleanup, successful judging or authorized host Apply.

Use after readiness on the same continuous framing stream (`vm-wire.md`). A
typed reply header has kind reply, channel zero, nonzero request ID and sequence,
and length exactly 128. `CheckReplyHeader` / `st_vmreply_header` reject wrong
kind/length/field combinations before payload allocation/read. The stream owner
must still enforce continuous sequence and terminal errors.

All integers are unsigned big-endian; no native structs go on the wire. The
payload is exactly 128 bytes; no extensions, text diagnostics or trailing bytes
are accepted. Errors are generic and never interpolate peer payload data.

| Offset | Bytes | Field |
| --- | --- | --- |
| 0 | 1 | schema, exactly 1 |
| 1 | 1 | operation: create 1, exec 2, destroy 3, diff 4, commit 5, load 6, list 7, manage 8 |
| 2 | 1 | phase: accepted 1, completed 2 |
| 3 | 1 | outcome, below |
| 4 | 4 | reserved zero |
| 8 | 16 | nonzero session |
| 24 | 16 | nonzero guest incarnation |
| 40 | 16 | nonzero target |
| 56 | 8 | reserved zero |
| 64 | 1 | exec termination: none 0, exited 1, signaled 2 |
| 65 | 1 | exec exit code |
| 66 | 2 | exec Linux signal number |
| 68 | 4 | reserved zero |
| 72 | 32 | result manifest selector |
| 104 | 8 | result entry count (`Files` / `files`) |
| 112 | 8 | result content bytes |
| 120 | 8 | reserved zero |

Unknown operations/phases/outcomes, missing identifiers, nonzero reserved data,
truncation and extra bytes fail. Zero-initialized/default replies are invalid.

## Accepted versus completed

Accepted has outcome zero and **all result fields zero**. It means only that
the future dispatcher admitted the request into its owned lifecycle. It is not
success, process exit, cancellation acknowledgement or released resources.

Completed has exactly one outcome:

| Outcome | Value | Intended lifecycle meaning |
| --- | --- | --- |
| success | 1 | operation postconditions established |
| rejected | 2 | denied before operation side effects |
| failed | 3 | operation failed; owned operation work has settled |
| cancelled | 4 | cancellation completed, not merely requested |

Only completed success can carry operation-specific results. All result fields
must be zero on rejection/failure/cancellation. None can be inferred from an EOF,
a timeout, a sent cancel frame, an accepted message, or an authentication result.
If the dispatcher cannot establish cleanup, it must not invent a terminal
success/cancelled reply; recovery and lease/process-tree fencing remain required.

The reply owner must allow at most one accepted followed by one completed
reply, or a direct completed reply (for example rejection), per live outstanding
request. Duplicate/late replies, accepted after completion and unknown requests
must fail terminally. This codec does **not** maintain that state or a queue.

## Successful results

Create and destroy require all result fields zero. Their actual postconditions
are respectively a locally owned ready sandbox and completed target/process-tree
cleanup; the encoder cannot establish these postconditions on its own.

Exec requires a termination result and zero diff fields:

- Exited: exit code 0..255, signal zero.
- Signaled: exit code zero, Linux signal 1..64.

Completed exec success means that the actual guest process has exited and been
reaped, **not that its exit code is zero or the judge passed**. Preserve a signal
termination separately from shell-style `128+signal`. Linux signal numbers are
data, never instructions to signal a host process or reinterpret Darwin numbers.
The eventual stream owner must drain/close owned channels and resolve their
credits before treating an exec operation as fully settled. This payload is not
an EOF or channel-credit acknowledgement.

Diff, list and manage share the same result shape: zero exec fields, a nonzero
opaque 32-byte manifest selector, entry count 0..1000000 and content bytes
0..INT64_MAX. Zero entries require zero content bytes; entries with empty
content are allowed. Entries include all change records (not only regular
files). A zero-entry manifest still has a nonzero selector. For diff the
selector binds the `/var/sting/diff-<target>.json` entry list; for list and
manage it binds the `/var/sting/env-<target>.json` result document — env
entries for list, the action's stat/diff/gc/rollback fields for manage. In
each case the client reads the document back through a provisioning exec on
the same target.
The locally granted file/byte budgets may be smaller, including zero. These
fields describe a bounded proposed result, not a grant to read arbitrary cache
objects or allocate the advertised bytes.

Manifest encoding, digest/type/path checks, session/target/baseline/content leases,
bounded transfer, collision handling and explicit conflict-safe host Apply are
separate work. The outstanding request ID associates the reply with its original
baseline/content grant; no selector is resolved merely because it decoded.
There is no guest host-Apply opcode or implicit host write.

## Local association and ownership

`DecodeReplyFrame` / `st_vmreply_frame` require an explicit local outstanding
request expectation: exact nonzero request ID, binding, target, operation and
bounded diff budgets. Default or mismatched expectations fail; limits outside
the protocol's absolute caps fail instead of becoming unlimited. Expectations
must never be constructed from the received reply. A reply cannot increase the
trusted session contract, select another target or authorize new work.

Both decoded structures own all fixed fields, with no borrowed payload views or
decoder lifetime dependency. C decoding/association output and encoding buffers
remain unchanged on error. Encoders validate before writing; Go returns no bytes
for invalid input. This layer allocates no arrays proportional to advertised
diff counts or bytes. Shared canonical/malformed vectors are in
`vectors/vm-reply.tsv`.

## Optional Go serialized control exchange

`NewControlExchange` consumes an unmodified client stream minted by `Establish`
once, using its private shared transfer token and trusted binding/contract.
Manufactured, copied/reused or already-advanced streams fail; rejection does not
close/alter the stream. Relinquish all aliases and serialize `Call`/`Close`.

`Call` owns one entire request/reply cycle, without an outstanding-request queue
or background reader. It validates a current explicit `ExchangeGrant` (request
policy, absolute expiry and result budgets), assigns its own monotonically
increasing request ID, fully writes a typed request, and consumes at most one
accepted then one completed reply, or a direct completed reply. Both directions
keep the original hello sequencing; IDs and outgoing sequences commit only
after a full write. Exhaustion of request, outgoing or incoming sequence space
fences the next call before writing. No ambiguous/partial write is retried.

Create, destroy and diff are supported at this **transport** layer, not actually
dispatched. Exec is explicitly refused before writing: no channel credit/EOF/
drain owner exists yet. The largest supported request frame is 192 bytes and
each reply frame is 160 bytes; no internal unbounded queue is introduced.

The earliest of caller deadline, grant expiry and a five-second whole-call cap
bounds writes and all reply reads together. Cancellation closes raw transport
without blocking TLS close_notify. Success clears both I/O deadlines and joins/
disarms cancellation before publishing an independently owned completed reply,
with a final time check. Errors close terminally and return no result. `Close`
is serialized and idempotent; interrupt an active call through its context.

An accepted reply never escapes as completion. Wrong request/binding/target/
operation/budget, repeated accepted, malformed/oversized/wrong-kind frames,
sequence errors and premature EOF fail terminally. The owner reads no bytes
ahead of a completed frame; a late duplicate fails when subsequently read,
rather than being adopted for the next outstanding ID. It cannot promise that
a peer will never send another message after completion.

A nil Go error means a validated completed **claim**, which can have rejected,
failed or cancelled outcome. Callers must inspect the outcome. Neither nil error
nor a context cancellation proves guest cleanup or host Apply; a local cancelled
call sends no remote cancellation acknowledgement, and the future lease owner
must fence/reap guest work on disconnect. Current authority must be revalidated
before acting on a result. Idle expiry, dynamic revocation, actual dispatch and
resource cleanup remain absent. Go-client interoperability uses the real C
server receive/reply owner below with synthetic results, not a production dispatcher.

## Optional C serialized control exchange

`st_vmexchange_new` consumes an unmodified real client ready stream on success
only, using the same private provenance/one-use claim as the C request receiver,
with client role and hello sequence checks. Live shallow copies, manufactured
state and reused claims fail. C callers must relinquish aliases and never use a
transferred/freed pointer; this cannot make dangling C pointers safe.

`st_vmexchange_start` takes exchange ownership, including configuration failure
(NULL, no callback). It validates an explicit trusted grant/request and encodes
all input during setup; no borrowed request/grant views survive the call.
Expiry and optional caller deadline are absolute **local monotonic** timestamps,
not peer timestamps. One pending call owns a fixed 192-byte transmit buffer,
header plus 128-byte reply staging, real loop watch and timer. No unbounded queue,
extra read-ahead or ambiguous-write retry is introduced. Exec fails before any
write until channel/credit/EOF/drain ownership exists.

Internal request IDs and outgoing sequences commit only after the full request
write. The continuous hello decoder checks incoming sequences; fixed semantic
reply sizes and expected IDs are checked before decoder allocation. At most one
accepted then one completed reply, or direct completion, is permitted. The
earliest of grant expiry, caller deadline and a five-second whole-call cap bounds
writes and all reads together. A zero-delay initial timer drives progress even
with TLS-buffered bytes. Counter exhaustion fences the next call before writing.

All operations/callbacks are serialized on the loop thread. Watches/timer detach
before completion, which may free pending, immediately start another call or
free returned objects. COMPLETED transfers exchange and an independent heap
`st_vmreply` (free with `st_vmexchange_reply_free`); inspect its remote outcome.
Local protocol/I/O failure or expiry closes/frees the exchange and transfers
neither object. Cancel silently detaches and closes/frees, idempotently while
pending remains live. Cancelling/freeing a completed pending handle cannot close
the transferred exchange. Free/cancel pending before loop teardown.

As with Go, completion is a validated peer claim, not an independently established
sandbox/judge/cleanup postcondition. Local timeout/cancellation sends no remote
cancellation acknowledgement. Idle/dynamic lease ownership, resource recovery
and real dispatch remain separate work.

## Optional Go serialized server reply owner

`NewControlServer` consumes a real server ready stream through the request
receiver's private one-use ownership claim. Its `Next` receives one create,
destroy or diff request using an explicit current `ExchangeGrant`, then retains
private copies of request association, result budgets and the original grant
expiry. Caller mutation of the returned request cannot change the reply target,
operation, request ID or budgets. Exec is refused before handoff until channel
credit/EOF/drain ownership exists. There is no endpoint or execution dispatcher.

`Send` accepts only a typed reply for that outstanding request, fills its framing
ID/sequence internally and validates exact association/budgets before writing.
Accepted may fully commit once; completed may commit directly or after accepted.
Another `Next` is forbidden until a completed write commits. Missing/duplicate/
mismatched replies, premature next-receive, invalid budgets and exhausted counters
fail terminally. An accepted message cannot consume the last outgoing sequence
because there would be no sequence available for completion. The final sequence
can carry a direct completed reply, after which new receives are fenced.

Each send owns one fixed 160-byte frame, performs full-write commits with no
retry/queue, and is bounded by the earliest of caller deadline, the **original**
request grant expiry and five seconds. Callers cannot refresh/extend that grant
while emitting replies. Cancellation closes raw blocked I/O, not TLS
close_notify; success clears the write deadline, joins/disarms cancellation and
rechecks time before handoff. Any error closes locally and prevents reuse.
All methods require one serialized caller; interrupt pending I/O with context.

Nil error from `Send` means a complete local frame write, not remote processing
acknowledgement, operation completion or established cleanup. Nil error for an
accepted send is specifically not a completed operation. The trusted lifecycle
owner must establish real postconditions before emitting a completed claim.
Per-I/O caps do not create a dispatcher execution timer or automatic idle/dynamic
lease cleanup between calls. No guest process is killed merely by returning a
local context error. Channel scheduling, actual dispatch, resource recovery and
explicit host Apply remain separate gates.

## Optional C serialized server reply owner

`st_vmrespond_new` consumes a real server ready stream on success only through
`st_vmreceive` and its private one-use provenance. Manufactured, live copied,
reused and wrong-role streams fail without consuming the original. Relinquish
all aliases; this contract does not make transferred/freed C pointers safe.

`st_vmrespond_receive` and `st_vmrespond_send` take server ownership, including
setup failure (NULL, no callback). Receive delegates bounded reception to the
real request owner and copies the trusted grant/result budgets. On handoff it
retains private association and the original local monotonic expiry; mutation
or freeing of the independent `st_vmreceived` cannot change reply authority.
Exec is refused before handoff. Only one request may be outstanding, and another
receive fails until its completed reply fully commits.

Send copies, validates and encodes the caller's reply during setup into a fixed
160-byte frame. Internal request ID and continuous outgoing sequence cannot be
chosen by the caller. At most one accepted followed by completed, or direct
completed, is permitted; accepted cannot use the last outgoing sequence.
Incoming/request/outgoing exhaustion fences further receives. Each send is
bounded by original grant expiry, optional caller deadline and five seconds;
editing the caller's grant cannot extend it. Real loop watches/timers drive
partial TLS writes without queues, read-ahead or ambiguous-write retries.

All methods run serialized on the owning loop thread. Watches/timers detach
before callback, allowing immediate receive/send/free. REQUEST transfers the
server plus an independently owned request (`st_vmreceived_free`); SENT transfers
only the server. Completed pending handles no longer own transferred objects.
Failures close/free and transfer neither. Cancel is silent and idempotent while
the pending handle remains live; free/cancel pending before loop teardown.

SENT means only a local full-frame write, not remote processing acknowledgement
or established operation/cleanup postconditions. These owners do not execute
sandbox operations, establish current target/content leases, reclaim idle
resources, or provide channel credit/EOF/cancellation acknowledgements. No
production endpoint, dispatcher or host Apply is enabled.
