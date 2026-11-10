# V2 exact-operation admission replies

Status: Go `RequestReference2`/`AdmissionReply2` and C
`st_vmrequest2_reference`/`st_vmadmitreply2` implement operation references and
accept/refuse codecs with exact local expectation checks. Go `AdmissionServer2`/
`AdmissionClient2` and C `st_vmadmission_server2`/`st_vmadmission_client2` now own
one serialized request/reply admission exchange over an already bound v2 session.
Each accepted admission also publishes the immutable complementary agreement
of `vm-agreement2.md`, and both endpoints retain committed admission records —
the client's outstanding-admission/reply replay registry.
**No production endpoint, byte/credit/drain I/O, dispatch, capacity/ID release or
resource cleanup is enabled.** This is distinct from v1 operation replies and from
future operation completion.

## Canonical operation reference

First strictly validate an entire canonical v2 operation envelope using
`vm-requests2.md`; invalid/truncated/non-v2 data cannot acquire a reference.
Hash exactly:

```
SHA256("sting-vmwire/2/operation-reference\x00" || uint32_be(payload_length) || payload)
```

The domain has exactly one trailing NUL. The length includes the complete
80-byte envelope, body and proposal. Include every byte, without reserializing
mutable decoded state, normalizing Linux strings, hashing only a plan or dropping
capacities/body data. Direction-local framing sequences and frame headers are
not included: the reference binds the canonical operation, not one write attempt.
The envelope's request ID is included. The reference also copies exact session,
incarnation, target, request ID and operation into independently owned metadata.

For the canonical 80-byte destroy envelope with session `11` repeated 16 times,
incarnation `22` repeated 16 times, target `33` repeated 16 times and request
UINT64_MAX, the digest is
`469ffb83415aba251573843193dd3d9a5cc8b7294ce1fd70d4712e37b0134ee5`.

A reference is not a MAC, credential, attestation, current resource/content lease
or authenticated provenance token. Its expectation must come from the locally
owned immutable outstanding operation, not from received reply fields or an
untrusted lookup. Comparison uses all metadata and the whole digest. Hash bytes
are opaque; even all-zero digest bytes are syntactically valid, not evidence of
a corresponding operation. Only exact trusted expectation comparison associates
a reply; collision resistance is the standard SHA256 assumption.

## Reply bytes

Exactly 112 bytes. Integers unsigned big-endian. Use only an explicitly pinned
v2 continuous decoder in the **admission-reply phase**, after v2 TLS and hello.

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 1 | schema exactly 2 |
| 1 | 1 | operation 1..4, matching reference |
| 2 | 1 | decision: accept 1, refuse 2 |
| 3 | 5 | reserved zero |
| 8 | 16 | nonzero session |
| 24 | 16 | nonzero incarnation |
| 40 | 16 | nonzero target |
| 56 | 8 | nonzero request ID |
| 64 | 32 | exact canonical-operation digest |
| 96 | 16 | reserved zero |

Unknown decision/schema/operation, zero association, nonzero reserved bytes,
truncation and trailing bytes fail. Both decisions require the **same exact**
reference check. Refusal has no peer-controlled reason strings, result, exit code,
manifest, partial grant, reduced window, suggested channel IDs or implicit retry.
V1's 128-byte reply codec is not reused or automatically upgraded.

Header preflight requires reply kind, exactly 112-byte payload, nonzero request/
sequence and channel zero. Header values alone have no version/role/phase
provenance. Frame checking also requires header request equal to the trusted
expected request and decoded reference equal to the entire trusted expectation.
Sequence/reply-phase replay is **not** tracked by these pure functions: repeated
checks can pass and must never be interpreted as additional admissions.

## Owning serialized admission exchange

`AdmissionServer2` consumes one fresh server `ChannelSession2` through the
request-only receiver (`vm-receive2.md`); C `st_vmadmission_server2_new` does the
same. Construction is atomic: failure leaves the caller's session open, and
success transfers the only usable alias. The server reads at most one request at
a time, retains that immutable receipt until `Respond`, and cannot read ahead
while an outcome is outstanding. A copy/default Go value or a C alias retained
after transfer is not a second owner.

`Next`/`RECEIPT` may return a policy-permitted or policy-refused receipt. The
server may accept only a permitted receipt; asking it to accept a denied receipt
is an exchange misuse, not an admission. A policy refusal sends the exact refuse
reply but no request body, creates no plan and reserves nothing. The refused
**wire request ID remains consumed**; a strictly newer request can still be
received and accepted on the same transport. Request IDs and the decoding
sequence continue across receipts and replies.

For an accepted exec request, the server derives the complementary channel lanes
from the private negotiated budget and reserves the whole plan **before** writing
acceptance. If a well-formed current request exceeds shared lifetime capacity or
the 64-ID channel registry, the server converts the decision to refuse and sends
that exact reply without disturbing previously admitted plans. A non-exec
admission carries no channels and reserves no byte capacity.

`AdmissionClient2` consumes one fresh client bound session, assigns internally
increasing request IDs starting after the empty ledger, and performs exactly one
request/reply exchange at a time. It fully writes the canonical request before
committing the request ID and outgoing sequence, then reads exactly one bounded
reply frame for that ID. Refusal consumes the request ID but reserves no local
capacity. Acceptance reserves the locally derived plan only after the reply's
whole reference (digest, operation, request, session/incarnation/target) matches
the privately retained canonical request. A full reply write is not evidence that
the peer processed, dispatched, completed or cleaned up anything.

Both directions require a current caller `RequestGrant`/`st_vmreceive_grant` with
the exact private binding/contract, nonzero target and a known operation mask.
Grant expiry and the caller deadline bound the complete exchange — the sends
carry no fixed per-call cap, so a peer draining slowly under backpressure stays
bounded by the grant rather than a fresh emission fence. Only the reads keep
their caps: the request read its fresh five-second `RequestTimeout`, the
client's completion-reply read `ExchangeTimeout`. Go installs/clears deadlines
and joins its cancellation
callback before publishing a decision. C uses its owning loop watches/timers,
detaches them before completion and checks final time before publishing. Any
partial/zero/mismatched/lost write, malformed or oversized reply, wrong reference,
replay of an older reply, decoder/sequence failure or clock expiry terminally
closes/frees the owner and returns neither a decision nor a usable handle. No
implicit retry or resynchronization exists.

## Claims, ownership and remaining gates

An accept is an authenticated peer's **claim** of accepting exact operation bytes
only after an eventual transport/lifecycle owner checks it. It is not initial
credit, full-write evidence, proof the receiver processed a write, launch
permission, process completion, cancellation acknowledgement or cleanup proof.
Neither accept nor refuse commits/releases local accounting or reclaims IDs.
No smaller/new budget is negotiated in this payload.

The request-only receive owner consumes every wire request ID including policy
refusals (`vm-receive2.md`), separately from accepted ledger IDs. The serialized
exchange above integrates that replay owner with immutable request bytes/reference,
both endpoints' budget reservations and their complementary plans, full-write
commits, deadlines and cancellation. It still does not define byte delivery,
credit, drain settlement, current resource leases or cleanup. A lost reply fences
the owner; an echoed digest or locally completed write by itself cannot establish
remote processing or resource state.

Go reference/reply values copy all metadata; failed functions return zero values.
C reference construction validates before hashing, copies metadata and publishes
only after successful hashing. Even a hash implementation that partially writes
its output before returning failure leaves the caller's output unchanged. C
encode/decode/frame errors preserve output bytes. Reply encode/decode supports
aliases via temporary snapshots; reference input/output aliasing is not promised.
No payload views escape reference construction. Payload-sized hashing scratch is
bounded by the validated envelope cap, not an unbounded queue or channel buffer.

Next gates remain current operation/resource/lease authorization, dispatch and
cleanup-backed capacity/ID release. The frame-to-window byte/credit/EOF/drain
owner is now implemented separately (`vm-data2.md`) and consumes exactly one
admitted plan; it adds no dispatch, lease, cleanup or release authority, and
accepted plans here still have no direct byte API of their own. Exec remains
disabled. A refusal on shared capacity does not release or re-credit any existing
plan.

## Verification

Native/Linux ordinary and ASan/UBSan-peer Go-race gates pass 320 shared request
reference cases and 1,017 reply records. They cover both decisions/all operations,
strict size/version/reserved/association, independent pinned digest, changed
body/plan/request metadata, C aliases/output poisoning and injected hash failure.
Twenty repeat rounds pass per platform. Native fuzz passes 538,308 executions in
ten seconds. Six independent Go/C domain/whole-payload/digest-check/reserved/
decision/header-ID negative controls fail, as does a C hash-failure-publication
mutation. Strict Darwin ARM64/x86-64/Linux C, Clang analysis, Go vet/style and
portability checks pass. Broad native transport-package race with the new C
sanitizer peer passes (72.118 s); complete guest C test plus the focused sanitizer
gates pass, including real sandbox/cgroups. New targets are mandatory dependencies
of the existing request2/request/conformance gates. Historical unavailable Alpine
re-fetch remains a skip. No new aggregate root check or remote CI pass is claimed
for this isolated codec change.

Owning exchange tests add accepted/refused exec plans, non-exec admission,
matching complementary ledgers, lifetime capacity/ID refusal, policy refusal that
leaves the receiver live, constructor atomicity/copy rejection, late replies,
wrong reference digest/operation/request/header, replay of an old reply, refusal
of a policy-denied receipt, response-grant expiry, request/response write failures
and invalid write/read counts. The C fault shim drives real-TLS write errors,
zero/over write counts, partial request/reply writes, zero/over reply reads and
final-clock expiry after hashing/reply decode. Real Go↔C TLS passes both roles for
`accept`, `refuse`, `policy-refuse`, `duplicate`, `destroy` and `refuse-next`;
the latter proves both C client and C server consume a refused wire ID and accept
the strictly newer request with `usage:28672:3:1:2`. Both implementations reject
wrong references and enforce reply caps.

Focused admission gates pass on macOS with sanitizer and thread peers; the Linux
sanitizer-peer gate passes (11.689 s, plus a 12.471 s admission rerun inside the
guest `make test`). Twenty focused rounds pass natively (226.598 s, before the
`refuse-next` addition) and in the guest with the expanded matrix (218.872 s).
Six independent mutations are confirmed and reverted: Go skipping exact reply
reference verification accepts wrong digest/operation/request; Go reserving the
client plan before reply validation charges a refusal and races; Go mapping refuse
to accept fails liveness; C ignoring exec reservation failure accepts a duplicate
plan; C committing the request ID only on accept makes a refused ID reusable; C
treating a policy-denied receipt as permitted fails after the no-body assertion.

Full native sanitizer transport gates pass baseline/readiness/receive2/admission/
four corpus shards in 148.913/78.297/14.718/12.634/42.889/42.592/44.565/45.131 s;
Linux passes in 143.067/74.122/13.549/12.400/19.535/20.046/20.059/20.223 s. The
native TSan admission gate passes (15.760 s), and the complete guest C `make test`
passes with real sandbox/cgroups, auth lifecycle and parser/hello/channel gates;
the guest admission rerun printed `ADMISSION_OK`. The historical Alpine re-fetch
skip remains. This closes only the serialized admission exchange, not channel
bytes, dispatch, resource enforcement, production isolation or the persistent goal.
