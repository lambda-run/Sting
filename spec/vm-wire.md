# VM broker framing v1 (normative, implementation in progress)

This is a separate byte-stream protocol, not a replacement for session JSONL
or the Linux guest's descriptor-passing sandbox protocol. It provides framing
only: **no authentication, authorization, capability attestation or flow-control
guarantees are implied**. A production broker must implement those before use.

Separate explicitly selected local v2 codecs/decoders are in `vm-wire2.md`.
They do not expand this v1 table or enable v2 readiness/dispatch; the v1
APIs and connection owners continue rejecting v2 headers and kinds.
Separate optional TLS helpers pin v2 ALPN without enabling v2 hello or operations
(`docs/vm-tls-design.md`).

Every frame is a 32-byte header followed by exactly `length` payload bytes.
Unsigned integers are big-endian; no padding or native structs go on the wire.

| Offset | Bytes | Field |
| --- | --- | --- |
| 0 | 4 | ASCII `STVM` |
| 4 | 1 | version, exactly 1 |
| 5 | 1 | kind, below |
| 6 | 2 | reserved, exactly zero |
| 8 | 4 | payload length |
| 12 | 4 | channel identifier |
| 16 | 8 | request identifier |
| 24 | 8 | sequence number |

| Kind | Value | Request | Channel | Payload length |
| --- | --- | --- | --- | --- |
| hello | 1 | 0 | 0 | 1..65536 |
| request | 2 | nonzero | 0 | 1..1048576 |
| reply | 3 | nonzero | 0 | 1..1048576 |
| data | 4 | nonzero | nonzero | 1..65536 |
| end | 5 | nonzero | nonzero | 0 |
| cancel | 6 | nonzero | 0 | 0 |
| error | 7 | nonzero | 0 | 1..1048576 |

Each direction has one strictly increasing sequence, starting at 1, across
all channels/requests. Reject zero, repeated, skipped or wrapped sequences.
After UINT64_MAX, close/re-handshake with a new incarnation; never wrap to 1.
Header validation precedes payload allocation. A decoder retains at most one
payload (1 MiB) plus its header and fixed state; consumers must separately
bound queues, concurrent streams and aggregate bytes. Unknown kinds/versions,
reserved bits, invalid field combinations, truncation and sequence violations
are terminal: no scanning for another magic string or stream resynchronization.
EOF at a frame boundary is clean transport EOF, **not operation completion**.

Initial typed request payload schemas and pure local binding/target/content-grant
checks are implemented in `vm-requests.md`; initial fixed accepted/completed
reply payloads and pure outstanding-request association/budget checks are in
`vm-replies.md`, together with optional serialized Go/C client and server owners
for create/destroy/diff phase/replay handling. Actual authorized dispatch, channel
lifecycle, credit/backpressure and cancellation acknowledgements remain
unimplemented. Exec is refused by these owners. A valid frame alone must
never authorize a spawn, file access or Apply. `cancel` is a request, not proof
that processes have stopped; `end` closes a byte channel, not an operation.

Shared header vectors: `spec/vectors/vm-wire.tsv` (hex header, accept/reject).
Both implementations must reproduce accepted headers byte-for-byte, reject
invalid headers without payload allocation, and exercise fragmented/coalesced
input, truncation and terminal sequence failure independently of these vectors.

## Session readiness v1

Use this exchange only **after** each endpoint's own pinned mutual TLS handshake
succeeds (`docs/vm-tls-design.md`). The client receiving a server acknowledgement
proves the server reached application-level authentication/negotiation; TLS 1.3
client handshake completion alone does not. Protocol readiness is not operation
authorization or attestation of VM settings. No production endpoint is enabled
merely by implementing these helpers.

Hello payloads are exactly 128 bytes, unsigned numbers big-endian:

| Offset | Bytes | Field |
| --- | --- | --- |
| 0 | 1 | schema, exactly 1 |
| 1 | 1 | phase: offer 1, acknowledgement 2, confirmation 3 |
| 2 | 6 | reserved zero |
| 8 | 16 | expected session identifier (not all zero) |
| 24 | 16 | expected guest incarnation (not all zero) |
| 40 | 32 | client nonce (not all zero) |
| 72 | 32 | server nonce: zero in offer, nonzero otherwise |
| 104 | 8 | required/granted capability bits |
| 112 | 8 | per-sandbox memory bytes, 1..INT64_MAX |
| 120 | 4 | per-sandbox pids limit, 1..4096 |
| 124 | 4 | reserved zero |

Capability bits: 0 no host mounts; 1 no guest NIC; 2 private root; 3 private
HOME/tmp; 4 user/mount/PID namespaces; 5 cgroup memory limit; 6 cgroup pids limit;
7 guest swap disabled; 8 tmpfs workspace; 9 whole-tree termination; 10 explicit
host Apply boundary; 11 host no-swap enforcement. Bits 0..10 are mandatory for
this secure backend mode; unknown bits are rejected. Bit 11 is recognized but
**not an available macOS guarantee**: a client requiring it must be rejected
unless an independently enforceable mechanism is implemented and proven. Guest
swap denial cannot substitute for host no-swap. This is not `--no-sandbox` mode.

The server profile and expected binding come from trusted bootstrap and actual
enforcement probes, never from received claims. Default/zero or missing-baseline
profiles are invalid. This module does **not** implement those probes, resource
allocation or VM attestation. Synthetic test profiles are not deployment proof.

Exchange, on the same sequenced frame stream:

1. Client sends offer as its sequence 1, naming its exact requirements. Server
   must match both expected identifiers and check every requested bit and limit
   against its locally verified profile. Unsupported requests fail closed,
   without a success acknowledgement or implicit downgrade.
2. Server sends acknowledgement as its sequence 1. It echoes the exact binding,
   client nonce and requirements, adding a fresh nonzero server nonce. It grants
   the **exact** memory, pids and capability values, never silently smaller,
   larger, unlimited or extra grants. The server is still not ready.
3. Client checks that exact echo, then sends confirmation as its sequence 2,
   changing only phase to 3. Client readiness is committed only after **all**
   confirmation bytes are written. Server readiness requires receiving and
   validating the whole confirmation with both nonces and the exact agreement.

Generate both nonces with the OS random source per connection. They are public
transcript bindings, not replacement credentials or a custom crypto protocol.
Session/incarnation identifiers must be expected trusted values, not adopted
from an unsolicited offer. Subsequent client frames start at sequence 3 and
server frames at 2; do not reset the framing decoder after hello.

Only one hello write may be pending. The owner commits `Sent` only after full
write success. Incomplete writes, EOF, cancellation, duplicate/wrong-phase
messages, requests before readiness, reserved data, stale bindings and changed
grants are terminal. Abort fences later write-completion callbacks so they
cannot revive readiness; the owner also closes the transport. Never resume a
partial exchange or replay mutations on another connection. Timeouts and ready-
but-disconnected sessions are not proof that any operation completed.

`vectors/vm-hello.tsv` provides 26 shared canonical/malformed payload vectors.
Its fourth column either has `-`, a decimal `offset=hex` byte replacement, or
`size=decimal` (truncate/zero-pad). A source `@name` copies a preceding vector.
Both Go and C consume these vectors and exercise readiness/write commits,
capability/limit rejection, replay, ordering, cancellation and mutation fencing.
