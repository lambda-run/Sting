# VM channel receive-window accounting (local primitive)

Status: Go/C local accounting only, **not a channel protocol or transport owner**.
No credit frame kind is added to v1, no channel is opened, and exec remains
refused. A versioned wire extension, exact request/channel/direction binding,
aggregate session limits, fair scheduling, owned byte buffers,
and channel cancellation/settlement owners remain required before integration.

One window represents one already-authorized unidirectional channel. Its local
capacity is explicit, 1..1048576 bytes, with no default/unlimited form. It stores
four bounded counters: capacity, committed unused peer credit, accepted buffered
bytes, and one staged outgoing credit grant. Their invariant is:

`credit + buffered + pending <= capacity`

No buffer allocation depends on peer-advertised counts. All access is serialized
by the future owning transport; do not copy live window state or reuse freed C
pointers. Creating a window does not establish identity, current authority,
resource isolation or a lease. The constructor grants **zero** initial credit.

- **Prepare(n)** requires n > 0, enough uncharged capacity, no staged grant, and
  no peer EOF. It stages a single grant and charges capacity immediately. Staged
  credit does not authorize incoming data.
- **Commit** requires a staged grant and is called only after its entire frame
  writes successfully. It moves staged bytes into committed peer credit. Never
  commit or retry an ambiguous/partial write: abort the owner instead.
- **Unstage** rolls a staged grant or drained stage back when its frame is
  never queued — the transport's bounded outbox is full (`ErrQueueFull`). The
  staged charge is released and the staged drain flag cleared; the lane stays
  live and may prepare again once the caller drains inbound work. Never-queued
  is backpressure, not the ambiguous-write case, which still aborts the owner.
- **Accept(n)** requires 1..65536 bytes, enough committed credit and no peer EOF.
  Move the whole frame's charge from credit into buffered bytes **before** its
  allocation/read/delivery. Keep that reservation through partial reads; abort
  on truncation/I/O error. Do not accept the same frame twice.
- **Release(n)** requires 1..buffered bytes, after actual consumer delivery.
  Enqueueing/parsing/receipt is not delivery. Release frees local capacity but
  sends no implicit credit; another explicit prepare/full-write commit is needed.
- **End** records peer byte EOF once and discards unused committed credit. Keep
  already-buffered bytes charged until delivered. A staged outgoing grant may
  legitimately cross incoming EOF; its later commit clears the staged charge
  without publishing more usable credit. No new grants/data are allowed.
- **Settled** is true only after EOF, all accepted bytes delivered and all staged
  grants committed, with no failure. It does not mean a process exited, the
  operation completed, resources were reclaimed or remote cancellation settled.
- **Abort** fences all future operations and settlement, idempotently. It does
  not send a cancellation acknowledgement or establish resource cleanup.

Zero lengths, over-credit data, oversized frames, duplicate EOF, commit without
prepare, overlapping prepares and over-release fail terminally. Constructor
failure returns no object; zero/default Go state and NULL C state fail closed.
Errors do not partially update accounting, except setting the terminal failure
flag. Even after EOF/abort, no object may be recycled for another channel.

`vectors/vm-window.tsv` defines independent operation traces for both languages.
Each trace has name, decimal limit, comma-separated actions and expected binary
results. The first result is constructor success. Actions: `pN` prepare, `c`
commit, `aN` accept, `rN` release, `e` EOF, `x` abort, `s` settled query. A result
bit is success/true (1) or rejection/false (0); abort always returns 1, including
on a missing object, and never restores an object. These test traces are not
wire encodings.

## Local send-window accounting

`SendWindow` / `st_vmsendwindow` represents the other side of one externally
bound channel, with the same explicit capacity and zero initial credit. It
retains unused peer credit and at most one staged data frame, maintaining
`credit + pending <= capacity` without storing or allocating any data.

- **Grant(n)** accepts a validated positive peer credit grant only if unused
  plus reserved bytes plus n stay within capacity. All counters are bounded
  before addition. Staging data does not make room for premature extra credit.
- **Prepare(n)** reserves 1..65536 bytes from available credit for one data
  frame. No overlapping data/EOF write is allowed. The caller owns immutable
  bytes until the entire frame commits, or aborts on partial/ambiguous failure.
- **PrepareEnd** stages EOF only when no data write is pending. EOF consumes
  no byte credit and is permitted with zero credit, but is not yet written.
- **Commit** requires staged data or EOF and is called only after a full frame
  write. A data commit releases reserved capacity, not a new credit grant. An
  EOF commit records local end-written evidence. Never refund/retry a reservation
  after an ambiguous write; abort the owner instead.
- **Unstage** rolls a staged data/EOF send back when its frame is never queued
  (`ErrQueueFull`): the charged credit is restored and the staged ending flag
  cleared, leaving the lane live for a later prepare. It is the third staged-op
  outcome alongside commit and abort — backpressure for a frame the transport
  never accepted, never a refund for an ambiguous write.
- **EndWritten** reports only local full-write EOF evidence, not receiver drain,
  remote processing acknowledgement, process exit or operation/resource cleanup.
- **Abort** and all operation errors terminally fence future use and end-written
  evidence. Default/NULL state and invalid limits fail closed.

A receiver grant may cross staged or fully written sender EOF. Continue to
validate/account that credit within the same bounded limit, retaining previous
unused credit; it cannot authorize any new data after EOF is staged. Do not
reset counters at EOF or recycle the channel ID before the eventual lifecycle
owner settles both directions and outstanding messages. This avoids rejecting
legitimate crossing grants without accepting unbounded or overflowing grants.

The future serialized transport must commit completed writes before processing
responses that rely on those writes. These local models do not solve concurrent
I/O callback ordering, fairness, aggregate session reservations, peer identity,
remote cancellation or payload ownership on their own.

`vectors/vm-send-window.tsv` uses the same trace format: `gN` grant, `pN` prepare
data, `e` prepare EOF, `c` full-write commit, `s` end-written query, `x` abort.
These are local model traces, not a v1 credit wire encoding.

## Drain-acknowledgement state tracking

The local models also track acknowledgement phases intended for the separate
v2 drained kind (`vm-wire2.md`). They do not read/write frames, own bytes, prove
actual delivery or authenticate any peer. The future transport must supply exact
association and real delivery/full-write evidence to these transitions.

Receive **PrepareDrained** requires byte settlement: peer EOF received, no
buffered bytes and no staged credit grant. It stages exactly one acknowledgement,
without publishing acknowledgement-written evidence. **CommitDrained** requires
that stage and may be called only after the full drained frame writes. Early,
duplicate or unstaged operations fail terminally. **DrainedWritten** records
local full-write evidence only, not peer receipt. `Settled` retains its earlier
byte-only meaning; it does not imply the acknowledgement wrote.

Send **AcceptDrained** requires local EOF to have fully committed and no prior
acknowledgement. **PeerDrained** records that validated peer claim, not independent
proof that the peer actually consumed the bytes. Credit may cross EOF as before,
but any credit after accepted drained fails, even when it would fit the window:
the ordered peer stream would contradict its own acknowledgement. Early or
duplicate acknowledgement fails terminally. Abort fences all acknowledgement
queries/stages along with byte accounting.

Receive trace actions k/j/v mean prepare acknowledgement, commit its full write,
and query local acknowledgement-written evidence. Send k/v mean accept a peer
drained claim and query that claim. The shared receiver/sender sets now contain
50/47 traces, including buffered/pending-grant EOF races, full-write-only evidence,
early/duplicate acknowledgements, credit after acknowledgement and abort. None
of these states means process exit, completed cancellation or resource cleanup.
