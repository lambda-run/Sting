# Connection-bound immutable complementary admission agreement

Status: Go `AdmissionAgreement2`/`ClientAdmissionRecord2`/`ServerAdmissionRecord2`
and C `st_vmagreement2`/`st_vmadmission2_record` implement the immutable
complementary agreement produced by each accepted v2 admission and the
connection-bound record registries on both endpoints. The serialized admission
exchange (`vm-admission-replies2.md`) remains the only owner that commits
decisions; the agreement is its exported admission record. **No data/credit
I/O, dispatch, resource lease, capacity/ID release or cleanup authority is
granted by an agreement.** Exec remains refused.

## What an agreement is

On each accepted admission, both endpoints derive — never transmit — the
same immutable agreement:

- the exact operation reference association (`vm-admission-replies2.md`):
  binding/session/incarnation, target, wire request ID and operation kind;
- the **local-direction** lane plan of the owning TLS role, derived from the
  privately retained canonical request bytes and the privately negotiated
  channel budget (`vm-channel-admission.md`, `vm-channel-plans.md`).

Both sides compute the same lane IDs and capacities with directions mirrored
relative to their role (`LocalChannels`/`st_vmplan2_local`, server=true vs
client=false). The server derives lanes for an accepted exec before reserving
the ledger plan **before** writing its reply; the client derives its mirrored
lanes only after the reply's whole reference verifies. Non-exec acceptances
produce an agreement with an empty lane plan. Agreement contents never come
from reply fields: only the request ID and decision are taken from the reply
after the whole-reference check.

## Peer-confirmation fencing

An agreement is published only behind the exchange's own confirmation
boundary:

- **Server**: after the accept reply is fully written and the outgoing
  sequence commits. A partial/failed write fences the exchange without
  publishing any agreement; the ledger reservation and the record then die
  with it (the ledger's atomic refusal semantics are unchanged: a
  capacity/ID refusal still converts the decision to refuse, produces no
  agreement and does not disturb existing plans).
- **Client**: after the reply frame is fully read and the whole operation
  reference verifies, then the local plan reservation commits; only then is
  the record appended. A stale or replayed reply can never bind a newer
  request because the expectation comes from the privately retained
  canonical request, not from reply fields.

Cancellation or expiry at any point fences the owner and publishes nothing.

## The client's outstanding-admission/reply replay registry

`AdmissionClient2` retains one `ClientAdmissionRecord2` per committed wire
request, in strictly increasing request-ID order: the request ID, its exact
retained `RequestReference2`, the bound decision and (accepts only) the
agreement. This registry is the client's outstanding-admission/reply replay
owner: it is the only record of which requests were committed and which
reply each received; a request ID can never be reused, decreased or
replayed, and a second reply can never bind an outstanding request (the
exchange reads exactly one bounded reply per admitted request). A refused
admission still publishes a record — it consumed the wire ID — with no
agreement. `AdmissionClient2.Agreement()` returns the last *accepted*
agreement.

The server mirrors it: `AdmissionServer2` retains `ServerAdmissionRecord2`s
for every committed receipt/decision pair in request order — including
consumed policy refusals, which reserve no plan — and `Agreement()` returns
the last accepted agreement. Both registries are connection-bound: they die
with the exchange and are not VM-wide admission state, reconnect state or
resource lifecycle evidence.

## Snapshot semantics

Snapshots (`Records`, `Outstanding`, `st_vmadmission_server2_records`,
`st_vmadmission_client2_outstanding`) return independent copies in request
order; mutating a snapshot cannot affect the owner. Lane snapshots are
independent copies that never alias ledger state. In C, record agreement
pointers are borrowed and stay valid while the owning exchange lives.

## Still open

Current operation authorization, target/content leases, dispatch, byte
delivery through `ChannelData2`, transport settlement and cleanup-backed
capacity/ID release remain unimplemented; agreement existence is none of
those. An agreement is the credential a future data-phase owner consumes —
it is not itself I/O.

## Verification

Go `agreement2_test.go` drives a real TLS pair through accept/refuse/non-exec
exchanges and asserts identical complementary agreements (same key/
operation/lane IDs and capacities, mirrored directions), record parity
between the server's records and the client's outstanding registry,
refused-admission records with no agreement, snapshot independence and nil
safety. Native `go test -race` passes with the C sanitizer admission peer.
