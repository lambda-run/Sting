# Typed v2 operation envelopes (local codec)

Status: Go `BrokerRequest2` and C `st_vmrequest2` implement explicit v2 operation
envelopes and pure local policy. **No production endpoint, wire acceptance,
replay owner or operation dispatch is enabled.** Use only in an explicitly pinned
v2 TLS/framing/hello session. V1 APIs and payloads retain their original semantics.

## Envelope

Unsigned integers are big-endian. Exact length is `80 + body_length + plan_length`.
The plan, when present, follows the complete operation body.

| Offset | Bytes | Field |
| --- | --- | --- |
| 0 | 1 | schema exactly 2 |
| 1 | 1 | operation: create 1, exec 2, destroy 3, diff 4, commit 5, load 6, list 7, manage 8 |
| 2 | 2 | reserved zero |
| 4 | 4 | operation body length |
| 8 | 16 | nonzero session |
| 24 | 16 | nonzero incarnation |
| 40 | 16 | nonzero target |
| 56 | 8 | nonzero associated request ID |
| 64 | 4 | proposal length, zero except exec |
| 68 | 12 | reserved zero |
| 80 | variable | operation body, then typed proposal |

Only the typed **body grammars** in `vm-requests.md` are shared: create 96 bytes,
destroy empty, diff 32 bytes, and exec 28..131072 bytes with its existing strict
string, geometry, environment and channel-ID syntax. There is no nested v1 prefix,
version detection, fallback, schema rewrite of received bytes or implicit upgrade.
Both public decoders reject the other's payload version. Internal body helpers
run only after their caller validates the explicit envelope version and bounds.
Encoders may reuse the v1 typed body serializer, discarding its prefix internally;
that does not make a received v1 payload valid in this codec.

Unknown operation/schema, reserved bits, zero association, inconsistent lengths,
trailing bytes, truncated body/proposal or malformed shared body fail. Before any
body indexing, validate lengths using wide arithmetic, body <=131072, proposal
<=832 and exact combined size. Header preflight conservatively permits payloads
80..131984 bytes; operation/proposal semantics impose smaller exact limits.
Pipe exec's maximum valid payload is 131252 bytes (80+131072+100).

## Exact exec proposal

Exec **requires** a complete `vm-channel-plan2.md` proposal. Its session,
incarnation, target and request ID must exactly match the envelope. Pipe exec
requires exactly three lanes: stdin client-send, stdout client-receive and stderr
client-receive. PTY exec requires exactly two: stdin client-send and stdout
client-receive; stderr remains zero/merged. All IDs match their body references.
Strictly increasing proposal IDs are independent of stdin/stdout/stderr ordering;
roles need not be numerically sorted. Capacities are explicit and never inferred
from v1's numeric channel references. Missing, extra, unrelated, duplicated,
wrong-direction or underspecified lanes fail. Other operations require zero
proposal length; they cannot smuggle a channel reservation into an unrelated op.

The future agreement owner must bind the **entire canonical operation envelope**,
including request, body and exact proposal bytes, to any acceptance/refusal. An
echoed request ID, successful local serialization/write, identical proposal alone
or generic success reply does not prove acceptance of that operation. Acceptance/
refusal codecs and exact-operation references now exist separately in
`vm-admission-replies2.md`; full-write fencing and the owning exchange remain
absent. The v1 reply codec must not be repurposed as a v2 admission grant.

## Policy, framing and ownership

`Check` / `st_vmrequest2_check` require a current trusted v1-shaped operation policy,
an exact expected request ID and a valid negotiated channel budget. Existing exact
content/contract/operation checks remain in force; exec's plan additionally fits
the negotiated per-channel/count/aggregate bounds. This policy does not reserve
the remaining shared ledger budget, track replay, prove current leases, authorize
resources or establish remote acceptance. Non-exec calls still require a valid
negotiated budget; zero/default denies.

`CheckRequestHeader2` / `st_vmrequest2_header` are pre-payload policies for an
explicitly selected v2 request phase: request kind, nonzero request/sequence,
channel zero and bounded length. Header values alone carry no version provenance;
preserve the explicitly v2 continuous decoder. `DecodeRequestFrame2` /
`st_vmrequest2_frame` additionally require exact payload length and envelope
request ID equal to the frame ID. No counter is consumed by these pure functions.
The request-only owner in `vm-receive2.md` now consumes every new wire request ID,
including policy-refused operations, independently of the ledger's last accepted
request ID. Integrating that owner with wire admission agreement remains pending.

Go decoded operation strings own their bytes, and the private fixed proposal owns
its metadata. Returned operations remain caller-owned mutable values; revalidate
before use and do not mutate after admission. C decoding allocates nothing: its
operation views borrow the original immutable body, never stack scratch or a
temporary v1 reconstruction. Metadata/proposal are copied. Copy bounded bytes
into operation-owned storage before asynchronous use; framing-buffer views expire
on the next feed/free. Input/output may not alias. C decode/frame failures leave
the entire output unchanged; encode errors append nothing. Go failures return a
zero request/nil encoded bytes. Errors do not include body strings.

## Verification and remaining work

The request2 C peer checks canonical round trips, v1 rejection, exact header IDs,
borrowed-view ranges, policy failures and output poisoning. Shared deterministic
vectors include all valid existing typed-body vectors, each operation, PTY, role
ordering independent of IDs, maximum IDs, exact maximum exec body/overflow,
malformed envelope/proposal association, missing/extra/wrong-direction lanes,
truncations, bit mutations and random bytes. Existing v1 vectors and owning
transport regressions remain required because the internal body grammar is shared.

Verified: 2,797 shared records; native/Linux ordinary and C ASan/UBSan-peer Go-race
request gates (including original v1 vectors); twenty final repeat rounds on each
platform; native fuzz 589,338 executions in ten seconds; five independent Go/C
reserved/association/count/direction/header-ID negative controls. Strict Darwin
ARM64/x86-64/Linux C, Clang analysis and Go vet/style pass. Full sanitizer TLS
transport gates pass native (144.958/78.111 s baseline/readiness) and Linux
(137.812/74.047 s), with unchanged watchdogs. Broad native transport-package race
with the request2 sanitizer peer passes (72.110 s); complete guest C test passes,
including real sandbox/cgroups. Historical unavailable Alpine re-fetch is still
skipped; no new aggregate root check or remote CI pass is claimed.

Remaining: private connection-bound immutable
admission exchange with full-write/peer-confirmation fencing, bounded
byte/delivery/drain owners, current resource/lease authority and actual dispatch,
and cleanup-backed release/reuse. Valid envelopes do not enable exec.
