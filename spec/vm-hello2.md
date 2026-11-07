# VM session hello v2 (local codec/negotiator)

Status: local Go/C codec and serialized negotiator implemented and tested. This
separately versioned schema follows
explicit TLS ALPN `sting-vmwire/2` and framing v2 (`vm-wire2.md`). Go `Establish2`
and C `st_vmready2_start` implement owning readiness I/O, audited under their
serialized ownership contracts in `docs/vm-ready2-audit.md`. **No endpoint, channel transport, dispatch or
exec is enabled.**
Authentication/negotiated metadata are not trusted bootstrap, enforcement probes,
lease authority, resource allocation or cleanup proof. Existing v1 owners and
schema remain unchanged; no auto-detection, conversion or fallback is permitted
on the wire.

## Payload

The payload is exactly **160 bytes**. All unsigned integers are big-endian;
unknown schema/phase, missing identifiers/nonces, nonzero reserved bytes,
truncation and extra bytes fail. Header kind is hello, channel/request zero,
length exactly 160, encoded/decoded using framing v2 only.

| Offset | Bytes | Field |
| --- | --- | --- |
| 0 | 1 | schema, exactly 2 |
| 1 | 1 | phase: offer 1, acknowledgement 2, confirmation 3 |
| 2 | 6 | reserved zero |
| 8 | 16 | nonzero expected session |
| 24 | 16 | nonzero expected guest incarnation |
| 40 | 32 | nonzero client nonce |
| 72 | 32 | server nonce: zero in offer, nonzero in later phases |
| 104 | 8 | exact required/granted security capability bits |
| 112 | 8 | per-sandbox memory bytes, 1..INT64_MAX |
| 120 | 4 | per-sandbox pids limit, 1..4096 |
| 124 | 4 | reserved zero |
| 128 | 8 | aggregate channel capacity budget, 1..16777216 |
| 136 | 4 | per-channel capacity maximum, 1..1048576 |
| 140 | 2 | channel count maximum, 1..64 |
| 142 | 18 | reserved zero |

Security capability meanings/required baseline/known bits remain those in
`vm-wire.md`. Unknown/missing-baseline capabilities fail; host no-swap remains
an unavailable guarantee unless independently enforced/proven. No protocol
credit capability is disguised as a VM security attestation bit.

Channel budgets bound simultaneously live channels on one connection, across
requests. Per-request plans must reserve from one shared admission owner, not
duplicate the full budget for each request. That admission owner is not supplied
by this local negotiator. Budgets are explicit accounting limits, not initial
byte credit,
buffer allocation requests, total process RSS guarantees or guest cgroup limits.
Every channel still starts with zero credit. Bounds must be internally
consistent: per-channel maximum <= aggregate, aggregate >= channel count (each
possible live channel reserves at least one byte), and aggregate <= per-channel
maximum * channel count. Check all operands' absolute bounds before multiplying.
These define maxima under aggregate admission, not permission for all channels
to use their per-channel maximum simultaneously. Session-wide admission and
actual payload ownership remain separate gates.

## Exact agreement and write commits

Use the same three-phase semantics as v1, on one continuous v2 framing stream:

1. Client offer, client sequence 1: exact expected binding, fresh nonzero client
   nonce, zero server nonce and exact required sandbox/channel contract.
2. Server acknowledgement, server sequence 1: require exact expected binding
   and compare against a trusted locally verified available profile. Requested
   capabilities must be a subset; memory, pids, per-channel, aggregate and count
   limits must each fit their corresponding maximum. Reject unsupported values
   without downgrade. Echo the **exact** requested contract/binding/client nonce,
   adding a fresh nonzero server nonce. Server is not ready.
3. Client confirmation, client sequence 2: verify exact contract, binding and
   client nonce, then echo both nonces and the complete agreement, changing only
   phase. Client readiness commits only after the entire confirmation writes;
   server readiness requires the entire exact confirmation to be received.

Only one outgoing frame may be staged. Commit Sent only after a full write,
never partial/ambiguous failure. Next while a write is pending, premature Sent,
unexpected/wrong-phase receive, replay, changed agreement or abort is terminal.
Late write callbacks cannot revive an aborted negotiation. Subsequent client
frames start at 3 and server frames at 2; never reset the inbound decoder.

Pure constructors take trusted binding/profile and caller-supplied nonces, with
no borrowed input retained. C constructors snapshot inputs before clearing their
destination, including binding/nonce bytes staged inside the destination model;
this does not permit resetting/reusing a live negotiation. An owning driver must generate OS-random
nonces per connection, establish explicit v2 TLS, enforce independent hello
deadline/cancellation and full-write commits, retain private one-use provenance,
and transfer the same continuous decoder only after confirmation. It must reject
v1 transports/streams before any hello/application I/O. None of those I/O or
ownership guarantees can be inferred merely from a pure negotiator state.

V1 hello decode rejects schema 2/size 160; v2 rejects schema 1/size 128 and padded
schema-1 messages. Shared vectors and independent mutation, bounds, sequencing,
ownership, phase misuse and cross-language tests are required before recording
the local schema/negotiator complete; real TLS/readiness owners remain separate.

`vectors/vm-hello2.tsv` supplies 49 shared cases in the v1 hello vector notation,
with semicolon-separated edits permitted. Go/C tests cover every truncation and
single-bit mutation, poisoned C error/wait outputs, exact available-profile and
acknowledgement/confirmation limits, input/result ownership, write/abort fencing,
default/missing configuration and real bidirectional C↔Go v2-framed pipe
transcripts. Pipe tests exercise production negotiators/decoders, not TLS or a
production readiness driver. Model agreement remains metadata, not authority.

## Go readiness I/O

`Establish2` consumes the raw connection even on configuration failure, generates
a fresh OS-random nonce, authenticates pinned v2 TLS and runs the transcript under
an independent five-second hello cap (also bounded by caller cancellation and
deadline). Header policy rejects non-hello or wrong-length frames before payload
allocation/read. Writes must complete without error before Sent; partial writes,
including a final-byte write returning an error, do not commit readiness.

Success removes hello deadlines and disarms/joins cancellation callbacks before
transferring the same TLS connection and continuous v2 decoder. Later caller
cancellation cannot close a transferred stream. `ReadyStream2` has copied public
metadata plus private binding/role/connection/decoder provenance. A future
serialized operation owner may take that private token only once, with unchanged
metadata and pristine decoder counters; fabricated/reset/advanced/copied aliases
cannot mint another transfer. Callers must relinquish aliases on transfer. This
is not a concurrent ownership API or a current lease/enforcement authority.

Native/Linux Go-race tests cover real TLS in both roles, fresh nonces, cross-v1
refusal, one-byte TLS fragmentation and hello/application coalescing, continuous
sequences and private one-use provenance. Real TLS failure tests additionally
cover 57 shared malformed offer/ack/confirmation cases, every incoming phase's
cancellation/caller deadline/actual five-second cap, EOF at header/payload/final
byte boundaries, deadline setup/clear faults and joined cancellation at handoff.
They drive `Establish2`, not just a pure negotiator or scripted stream.

Private UNIX-socket fixtures intercept the actual TLS record write at the offer,
acknowledgement or final confirmation boundary, saturate the underlying send queue
to EAGAIN with deliberate junk, then delegate ciphertext to the real net.Conn.
The peer stops reading. All three write phases refuse readiness on cancellation,
caller deadline and the actual hello cap; cancellation tests first require that
the owner has not completed while pressured. This is real transport backpressure
with intentionally corrupted bytes, not a successful/well-formed TLS transcript.
Reporting saturation without filling the socket is mutation-rejected by the
final-confirmation test. Fixtures join the owner even on failed assertions.
C final-confirmation lifecycle evidence and the combined local driver audit are
recorded below and in `docs/vm-ready2-audit.md`; operation integration is separate.

## C readiness I/O

`st_vmready2_start` consumes an already authenticated TLS object on every path,
rejecting unauthenticated/v1 objects and mismatched TLS/hello roles before hello
I/O. The TLS constructor role is immutable and authenticated-only via
`st_vmtls_role`; both C readiness versions now enforce it. Compose v2 only with the
explicit v2 TLS owner; do not reset or upgrade a v1 stream. It copies trusted
binding/profile, generates a fresh OS-random nonce and drives fixed-size bounded
hello reads/writes on one serialized loop under an independent five-second cap.
Wrong-version/kind/size headers fail before decoder payload allocation. The final
completion rechecks expiry, including when the last I/O crosses the deadline.

Success transfers TLS and the continuous v2 decoder only after full confirmation,
with watch/timer detached before callback; callback may free the pending handle
and register application I/O. Failure closes/frees TLS and returns no stream.
Cancel is silent and idempotent on a live handle, detaches callbacks and closes;
the caller must free pending before loop teardown. A completed handle cannot
cancel a transferred stream. Private one-use provenance binds original stream
address, TLS, role, exact agreement and pristine decoder version/counters. Claims
reject copied live structs, metadata mutation and repeat transfer without changing
output metadata. Never dereference transferred/freed aliases.

Actual Go↔C v2 TLS/readiness tests cover both roles, fresh C nonces, fragmented
hello, confirmation/application coalescing, continuous application frames,
callback-side free and retained-handle cleanup, immediate/deferred cancellation,
server hello cap, partial confirmation EOF and wrong-size header refusal. Tests
recycle fd 3 and wait beyond the original timer for stale callbacks. Narrow
production-owner shims cover randomness failure, setup/re-registration failure,
one-byte successful writes and zero/impossible/error writes; those injected
failures are not evidence of real TLS write backpressure.

Extended C-owner TLS tests reject 57 malformed offer/acknowledgement/confirmation
cases (binding/nonces/phase/resources/windows/schema/reserved/header metadata),
including valid-but-changed agreements and header-only oversized input. Initial
offer client nonce and acknowledgement server nonce are fresh peer choices, not
pre-agreed values; tests reject zero or phase-inconsistent values there, rather
than treating an arbitrary new nonzero nonce as an attack. Both C roles enforce
the real five-second hello cap without peer progress.

Socket-pressure fixtures deliberately fill the authenticated raw outbound socket
with junk to EAGAIN, then start the production owner while the peer does not read.
Both roles expire/cancel without readiness; an observing shim additionally
requires a real OpenSSL WANT_WRITE return for server expiry. The initially blocked
client may remain on its write watch without calling SSL. This proves transport
pressure handling, not a successful/well-formed TLS transcript; cancellation does
not independently prove a write was attempted before cancellation. SIGPIPE tests
use real socket write shutdown and OpenSSL write errors in both roles, with fatal
default disposition and caller-owned blocked/pending SIGPIPE; handler/mask/pending
ownership must survive. Injected final-I/O clock advancement after the real model
commit tests the independent completion-expiry fence; it is not real elapsed-time
cap evidence. Removing saturation, SIGPIPE protection or that fence is separately
mutation-rejected. Go-owner real TLS malformed/phase/backpressure checks are now
implemented above. C final-confirmation pressure saturates only at the actual
confirmation write, requires real OpenSSL WANT_WRITE and a registered write
watch, then arms cancellation. Its server counterpart requires a full ACK and a
registered read watch before cancellation while waiting for confirmation. Both
exercise original real expiry, cancellation, no readiness and fd/timer reuse.
The combined driver evidence audit is `docs/vm-ready2-audit.md`. Session admission,
channel/resource owners and production bootstrap/enforcement remain separate;
do not infer them from readiness or enable exec.
