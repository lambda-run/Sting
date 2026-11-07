# Typed v2 channel proposal (local codec)

Status: Go `ChannelPlan2` and C `st_vmplan2` encode/decode this bounded proposal.
The typed v2 operation envelope now binds exec to this proposal (`vm-requests2.md`),
but there is **no enabled request endpoint, admission exchange or dispatcher**. No production
I/O calls these codecs. No v1 payload is accepted through fallback or interpreted
as a grant. Use only with explicitly authenticated framing/TLS/hello v2.

## Canonical bytes

All integers unsigned big-endian. Exact length is `64 + count*12`, at most 832.

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 1 | schema exactly 2 |
| 1 | 5 | reserved zero |
| 6 | 2 | channel count 1..64 |
| 8 | 16 | nonzero session |
| 24 | 16 | nonzero incarnation |
| 40 | 16 | nonzero target |
| 56 | 8 | nonzero associated request ID |
| 64+12i | 4 | nonzero channel ID, strictly increasing |
| 68+12i | 4 | exact capacity 1..1048576 |
| 72+12i | 1 | TLS-client direction: 1 receive, 2 send |
| 73+12i | 3 | reserved zero |

Sum of capacities must not exceed 16777216. Order is canonical, not sorted or
repaired by the decoder; duplicate/descending IDs fail. No absent/default capacity,
initial credit, inferred direction, extension bytes or implicit channels exist.
Unknown schema/direction, nonzero reserved bytes, truncation and trailing bytes
fail. Count/length are checked before indexing. No payload-sized allocation occurs;
only bounded metadata is copied. Request UINT64_MAX and channel UINT32_MAX are
valid syntax, not permission to wrap or reset subsequent counters.

## Local policy and ownership

`LocalChannels` / `st_vmplan2_local` require exact trusted session, incarnation,
target and request, and a syntactically valid negotiated channel budget. Check
count, every capacity and summed capacities against it before returning entries.
Client entries retain directions; server entries reverse receive/send while
preserving IDs and capacities. Consequently identical canonical bytes name
complementary endpoints regardless of the sender. Neither side may independently
negotiate a smaller capacity or reinterpret direction.

Go values keep private fixed metadata; construction/decode copy inputs and local
policy returns an independent snapshot. C values own fixed metadata; callers must
not mutate an admitted plan. C errors leave every output byte unchanged, including
encode size errors and policy failures; aliases are supported through temporary
snapshots. Go errors return zero plan/nil bytes, never partially validated data.

This pure policy does not consume wire replay IDs, reserve remaining shared budget,
prove peer acceptance, agree an operation, check current leases or allocate VM
resources. An eventual transport owner must consume **every** wire request ID,
including refused requests, separately from the ledger's accepted watermark. It
must bind an operation to these exact bytes and finish complementary immutable
admission agreement before admitting any data/credit/EOF/drained traffic. No
connection-bound admission API is added until that exchange has an owning I/O
lifecycle; calling the existing local `Reserve` is not such an exchange.

## Verification and next gates

Focused ordinary and sanitizer targets run one deterministic malformed/boundary/
bit-mutation/truncation/random corpus through both implementations and compare
acceptance plus exact canonical bytes. Independent layout/invalid-input checks,
all 1..64-lane direction/ownership matrices, exact association and budget checks,
C poisoned-output and alias tests, and Go fuzz seeds complement differential
agreement. Passing codec tests do not prove peer processing or cleanup.

Verified: 14,195 shared records; native/Linux ordinary and ASan/UBSan-peer Go-race
targets, twenty repeat rounds per platform, native 525,462-execution fuzz run,
four independent Go/C reserved/ID-order/capacity/direction mutations, strict
Darwin ARM64/x86-64/Linux C, Clang analysis and Go vet/style. The native transport
package passes under race with the C proposal sanitizer peer (72.410 s). Other C
interop peers are not implicitly included by that selector. No new whole root
check or full TLS-peer interop pass is claimed for this codec change.

Exact whole-operation references and accept/refuse codecs now exist separately in
`vm-admission-replies2.md`. Remaining: wire replay owner and private stream admission
agreement with full-write/peer-confirmation fencing; bounded byte,
delivery and drain owners; current resource/lease authorization and dispatch;
resource-backed release/reuse postconditions. Exec remains disabled.
