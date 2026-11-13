# Explicit VM framing v2 (deployed macOS guest protocol)

Status: deployed. Go/C header/credit codecs, bounded decoders and v2
TLS-authentication are live on the Darwin backend: `vmbroker` serves it in the
guest over vsock, the frontends dial it through `vzlaunch`. Go `Establish2` and
C `st_vmready2_start` own v2 readiness I/O, audited under serialized ownership
contracts in `docs/vm-ready2-audit.md`. Channel transport, the dispatcher and
exec/upload/diff/manage operations run on this protocol in production.
The separate v2 hello and readiness owners are specified in `vm-hello2.md`.
Do not send v2 headers over a v1 authenticated/ready stream. V2 readiness uses
explicitly pinned ALPN `sting-vmwire/2` and completes the separate v2 hello.
There is no
auto-detection, upgrade, fallback or implicit downgrade.

## Header

The 32-byte layout is identical to `vm-wire.md`, except byte 4 is exactly **2**.
Unsigned integers are big-endian; magic remains STVM, reserved bytes 6..7 zero.
All existing kind values 1..7 and their field/length rules remain unchanged.
Two new kinds exist **only** in v2:

| Kind | Value | Request | Channel | Payload length |
| --- | --- | --- | --- | --- |
| credit | 8 | nonzero | nonzero | exactly 8 |
| drained | 9 | nonzero | nonzero | exactly 0 |
| signal | 10 | nonzero | exactly 0 | exactly 1 |

Every kind requires a nonzero sequence. Unknown kinds/versions, bad magic,
reserved data, invalid field combinations and length violations fail. The v1
encoder rejects kinds 8..10; the v1 decoder rejects every version-2 header. The v2
decoder rejects every version-1 header, including otherwise valid old kinds.

A signal frame's single payload byte is a guest (Linux) signal number the
broker delivers to the exec's process group. It rides the exec's own channel-0
control lane because dispatch serializes operations — an in-flight exec is only
reachable on its own session. It consumes exactly one sequence like lane
traffic; it is not terminal for the data phase.
Explicit version selection is local trusted configuration, not inferred from
received bytes.

One continuous strictly increasing direction-local sequence starts at 1 across
all requests/channels. Never skip/repeat/wrap/reset within a connection; after
UINT64_MAX, terminally fence the connection. Header and sequence validation
precede payload allocation. Decoder failure/EOF is terminal, without scanning,
retry, resynchronization, payload read-ahead or unbounded queues.

## Credit payload and local association

Credit payload is exactly one unsigned big-endian uint64, **1..1048576 bytes**.
Zero/default, out-of-range, truncated or extra bytes fail. Header syntax alone
does not validate that payload. The absolute maximum is not an allocation request
or a default local window; local granted capacities may be smaller.

`DecodeCreditFrame2` / `st_vmwire2_credit_frame` additionally require exact
nonzero expected request/channel IDs and an explicit local limit within the
absolute cap. Returned credit must not exceed that limit. Expectations must
come from a locally owned live channel plan, never from peer fields. This is a
pure check, not accumulated credit accounting, session/target/lease authority,
full-write evidence or permission to launch work. The eventual transport must
also perform `ChannelWindows` association/direction/state checks and bind them
to the authenticated session/incarnation.

Drained has no payload. Its intended meaning is one receiver's channel-byte
drain acknowledgement after validated peer EOF, all accepted bytes consumed and
pending credit writes settled. A decoded drained header does **not** establish
those postconditions or implement their state tracking. Early/duplicate/wrong-
direction/unsolicited acknowledgements must be rejected by a future channel
transport owner. Local window/plan models now track those acknowledgement phases
(`vm-channel-window.md`, `vm-channel-plans.md`), without actual I/O, payload
ownership or independently established delivery. It is never process exit,
operation completion, cancellation
acknowledgement or physical resource-cleanup proof.

## APIs and ownership

Go `EncodeHeader2` / `DecodeHeader2` are separate from v1 APIs. `NewDecoder2`
constructs the explicitly version-2 bounded framing reader; its sequence and
terminal-failure engine is shared with v1, not its accepted version. Returned
payloads are independent allocations. The caller serializes the reader and
owns cancellation/deadlines/transport close and any higher-level byte queues.

C uses separate `st_vmwire2_encode` / `decode` / `feed` entry points. Zero-init
`st_vmwire_decoder`; its first feed latches the explicitly selected API version,
even with zero input. Switching between v1 and v2 feed APIs fails terminally
before consuming input or allocating payload storage. Callers must not modify
the version latch, reset/copy live state or reuse a freed decoder. The existing
EOF/free and borrowed payload lifetime contract is unchanged. Public C codec
outputs/encoding buffers remain untouched on errors.

The shared vectors `vectors/vm-wire2.tsv` and `vectors/vm-credit2.tsv` provide
31 header and 14 credit cases; `-` represents empty payload. They do not replace
independent fragmentation, coalescing, truncation, sequence, version isolation,
poisoned-output, ownership, association, mutation and differential tests.

## Remaining integration gates

`docs/vm-channel-design.md` describes the proposed admission/credit/EOF/drain/
whole-request cancellation lifecycle. V2 TLS ALPN is pinned and independently
verified (`docs/vm-tls-design.md`); v2 hello metadata agreement is implemented
locally (`vm-hello2.md`). Owning v2 readiness I/O, authoritative session admission,
transport-bound drain state owners, bounded byte buffers,
fair scheduling, actual transport I/O and trusted target/content/resource
lifecycles remain pending. Do not enable exec or claim sandbox functionality
from codec/decoder/local accounting tests.
