# Owning v2 request-only receive phase

Status: Go `RequestReceiver2` and C `st_vmreceive2` own real v2 request reads and
every-request replay consumption. They are optional components with synthetic
TLS integration tests, **not a production broker endpoint or dispatcher**. The
serialized admission exchange (`vm-admission-replies2.md`) composes this receiver
with exact replies; the receiver itself sends no automatic reply, reserves no
ledger capacity and enables no channel credit, data or exec. Keep the byte/drain
and resource gates below separate from receipt and one reply.

## Exclusive construction

Consume one fresh server `ChannelSession2` / `st_vmchannels2` minted from private
one-use readiness provenance. Require original v2 decoder at the hello-confirm
receive sequence (2), no terminal failure and an entirely empty/unfailed ledger.
A client owner or an owner with any prior lifetime reservation cannot enter this
request-only phase. This avoids silently adopting running channels whose data
the phase cannot dispatch. Constructor rejection leaves the caller's owner open
and unchanged; success transfers exclusive ownership of the same TLS connection,
decoder and ledger without resetting any sequence.

Go moves the private state into a new internal session and clears the supplied
session handle. Default/shallow receiver copies cannot read or close the original.
C claims the opaque bound owner once, preventing repeat construction/reservation
through a transferred live handle; callers must relinquish **every** alias. No C
API makes a dangling pointer or use after transfer/free safe. Methods are serialized
on the owning caller/loop. There is no public raw stream, decoder or ledger getter.

## Header consumption and policy refusal

Each receive stages exactly one 32-byte header. Before payload allocation/read:

1. Validate explicit v2 framing, request-only kind/shape and 80..131984-byte bound.
2. Require request ID strictly greater than the last consumed wire request ID.
3. Consume that ID, independently of the ledger's last **accepted** request.
4. Feed the original continuous decoder, which also enforces its sequence.

IDs may have gaps; they cannot repeat, decrease, wrap or reset for another target.
After UINT64_MAX no further request ID can pass. Consumption occurs before payload
syntax/policy: malformed payload/sequence is terminal, never retried on that stream.
No allocation is made for an out-of-phase/oversized/replayed request payload.

Then receive exactly the declared payload, validate `vm-requests2.md` including
exact frame/envelope request association and proposal rules, and require binding
equal to the private authenticated session/incarnation. Invalid syntax/binding is
terminal. Compute the exact whole-operation reference from the canonical bytes.
No extra application plaintext is read ahead; a coalesced following frame remains
on the same decoder/TLS stream for the next owning receive.

Before I/O, require a trusted current `RequestGrant` / `st_vmreceive_grant`:
nonzero target, mandatory expiry, exact private negotiated binding/contract and
known operation mask. **Allowed=0 is a valid deny-all snapshot.** Negotiated window
budget is taken privately from the bound owner, never received fields. After
syntax/session checks, validate the operation against that trusted policy and
budget. A valid same-binding operation denied by policy returns a **refused local
receipt** with its exact reference, consumes the ID and leaves transport live.
Wrong target/content/permissions/capacity do not create resources or channels.

A permitted receipt is a time-bounded policy result, **not** accepted admission,
continuing lease authority or permission to launch. A refused receipt sends no
wire refusal. The next receive can consume a newer request, but cannot retry a
refused wire ID even though the local ledger remains empty. There is no internal
request queue, prefetch, outstanding operation registry or accepted-counter update.

## Bytes, deadlines and lifecycle

Go receipts privately retain canonical owned bytes, copied header/reference and
policy result. `Request()` refuses on a policy-refused receipt; otherwise it
decodes an independent mutable snapshot. Changing returned argv/env/create fields
cannot alter the retained canonical request or reference. Snapshots and saved
receipts survive subsequent receives and transport Close. This is not a provenance
grant; future acceptance must use privately retained bytes and current authority.

C receipts are opaque independent allocations. Header/reference and (only when
permitted) operation getters return immutable borrowed views until receipt free.
Operation strings point into that receipt's own bounded payload, not the framing
decoder or temporary reconstruction. No decoder storage escapes. Callers must
bound their retained receipts; bounded per-request storage is not a total RSS or
VM memory enforcement claim.

The earliest of grant expiry, caller deadline and a fresh **five-second per-call
cap** bounds reads and handoff. Go applies its read deadline as an emulated
deadline on the session-reader stream queue — a socket deadline on `tls.Conn`
firing mid-record would latch a permanent conn error — and joins its
cancellation callback before final time checks/publication. Old contexts cannot
close a successfully handed-off owner. C starts with a zero-delay kick to drain
already-buffered TLS plaintext, then owns real read/write-want watches and deadline
timers. It detaches watches **before** calling TLS (which may close/reuse fd) and
detaches all watches/timers before completion. Parsing/copying/reference hashing
and final handoff recheck time; expiry publishes no receipt/receiver.

C completion can free its pending handle or returned objects. Setup failure takes
receiver ownership, closes/frees it and returns NULL without callback. Cancel is
silent/idempotent while the pending handle remains live; pending must be freed
before loop teardown. Go Close is serialized/idempotent on the real receiver,
not a concurrent interrupt API; cancel its context instead. All terminal errors,
cancellation/expiry and Close abort accounting and tear down transport: Close
stops the write loop and attempts TLS close_notify under a ~2-second grace
timer before falling back to raw.Close, so a wedged peer cannot stall
teardown. They acknowledge no remote cancellation/VM cleanup.

This request-only phase cannot receive data, credit, EOF, drained, cancel or reply
frames, nor send acceptance/refusal. Those are terminal out-of-phase headers here.
Do not run it concurrently with a channel owner or use it as a multiplexed broker.

## Verification and remaining qualification

Actual TLS tests cover continuous coalesced/one-byte-fragmented reads, deny-all
refusal then newer permitted request, replay of refused IDs with header-only input,
zero ledger usage, exact references, receipt/snapshot ownership, invalid version/
kind/length/sequence/session, max-ID replay boundary, malformed payload, expiry,
cancellation, Go deadline install/clear failures, old-context detachment, C setup/
rewatch errors, callback-time pending free, null setup/no callback, close and fd
reuse. Both owning implementations enforce an actual independently timed five-
second cap; a cap is not inferred from injected clocks or peer success messages.
Four independent Go/C replay/binding/policy/terminal-close mutations fail.

Native/Linux focused sanitizer-peer/race gates pass twenty rounds (the standalone
Go cap test was excluded by that repeat selector; full gates include it). Full
native sanitizer transport gates pass baseline/readiness/receive2 in
146.286/78.935/12.126 s; Linux passes in 137.776/74.127/11.507 s. Existing 180/90-
second watchdogs remain unchanged; receive2 is a separate mandatory 30-second gate.
Strict Darwin ARM64/x86-64/Linux C, Clang analysis, Go vet/style and portability
checks pass. Broad native transport-package race with the admission-reply sanitizer
peer passes (77.550 s), and complete guest C test passes, including real sandbox/
cgroups. Native C TSan/Go-race receive2 and receiver gates pass (13.026 s).
Historical unavailable Alpine re-fetch is still skipped. This is not a
new aggregate root check or remote CI pass.

Extended qualification now covers final handoff of both permitted/refused
receipts: Go holds successful deadline removal after parse/hash/policy, waits for
the actual expiry/cancel callback and proves no receipt/owner survives; C injects
clock expiry strictly after reference hashing and verifies final fencing. The
injected C clock is not evidence of the elapsed five-second cap. Header/payload
EOF/error/oversized-count and hash-failure injections complement actual TLS close
with empty input, truncated header and truncated body. The hardened C owner checks
the reported read count against the exact staging size before using it. Faults
model a broken read contract; no actual OpenSSL over-return is claimed.

A private fixture pipe (not protocol bytes) synchronizes the peer with a real
blocked C TLS read. Its first completion frees the pending handle and immediately
starts another receive from inside that callback. The next grant input is then
overwritten, the first receipt remains intact and the ledger stays empty. After
closing, fd 3 is recycled and the loop runs beyond both old one-second grant
deadlines, detecting stale callbacks/timers rather than merely testing immediate
fd reuse.

Twenty final native/Linux sanitizer-peer/race rounds pass these audit cases
(49.053/40.824 s). Independent Go/C final-fence negative controls fail; removing
the C read-count guard produces a confirmed ASan stack-buffer-overflow, and
removing old-timer cancellation produces a confirmed ASan heap-use-after-free.
Full native sanitizer transport baseline/readiness/receive2 gates pass in
145.458/78.315/14.694 s, with Linux in 137.889/74.128/13.507 s. Watchdogs remain
180/90/30 seconds. Broad native transport-package race passes (78.221 s), and
complete guest C test passes with real sandbox/cgroups. Strict C/static analysis,
Go vet/style and portability checks pass. The historical Alpine re-fetch skip
remains; no new aggregate root check/remote CI pass is claimed.
The complete extended receive2 gate also passes native C TSan plus Go race
(17.057 s), including the fault and callback-chain fixtures.

The request-only corpus/state audit is now complete in `docs/vm-receive2-audit.md`.
It runs 3,118 shared owning transcripts per implementation/platform, including
all 2,797 request2 records, framing vectors, every canonical-request EOF offset
and explicit replay/sequence/association cases. All native/Linux ordinary,
sanitizer/race and TSan shards pass; the timed-out unsplit attempts are explicitly
recorded as failed aggregate runs, not passes. Two additional independent owning
codec mutations fail. This completes the **request-only** driver gate only.

The serialized admission exchange now composes this receiver with one exact
accept/refuse reply (`vm-admission-replies2.md`). Both C roles prove a
policy-refused wire ID stays consumed and a strictly newer request is accepted on
the same live transport, independently of the accepted-ledger watermark. This does
not change the receiver's request-only boundaries: no request byte, credit, EOF,
drain or data frame is accepted, and acceptance enables no dispatch or resource
authority.

The bounded frame-to-window byte delivery and drain owner now exists separately
(`vm-data2.md`): Go `ChannelData2` / C `st_vmdata2` claim exactly one already
admitted plan and serialize Data/Credit/End/Drained frames after admission. That
owner still sends no operation dispatch, holds no current resource/content lease,
proves no cleanup and releases no capacity or channel ID. Next functional gates
are current resource/lease authority and simultaneous cancellation/reset
semantics, then transport-settlement plus independent cleanup postconditions
before any capacity/ID release. The client-side outstanding-admission lifecycle
exists only for the serialized exchange; it is not a completion or cleanup owner.
No operation dispatch, release/reuse or exec is enabled.
