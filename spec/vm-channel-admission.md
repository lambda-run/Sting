# Shared channel admission ledger (local owner)

Status: Go `ChannelAdmission` and C `st_vmadmit` implement **local accounting**
for one shared, trusted connection budget. Go `ChannelSession2` and C
`st_vmchannels2` now bind exactly one ledger to private one-use authenticated
readiness provenance. A separate bounded channel-proposal codec now exists
(`vm-channel-plan2.md`), as do typed operation envelopes (`vm-requests2.md`);
wire admission agreement does not.
**No production endpoint, payload transport, operation authorization,
operation authority, capacity release/reuse or exec is enabled.**

## Construction and bounds

Copy one exact nonzero session/incarnation and a syntactically valid v2 hello
channel budget (`vm-hello2.md`). Use its negotiated aggregate capacity,
per-channel maximum and total channel count, not a new full grant per request.
C exposes the same canonical syntax predicate as
`st_vmhello2_windows_valid`; no synthetic enforcement profile is needed.

The constructor retains no borrowed metadata. The serialized ledger owns all
request plans/windows; no mutable window pointer or plan view escapes. It has
fixed registries for at most 64 plans and 64 channel IDs. Since each accepted plan
has at least one channel, plan count cannot exceed channel count. It allocates
no payload-sized storage, queue, cgroup or VM resource; the capacity budget is
not an attestation of process RSS or host memory enforcement.

Go's self-ownership check rejects default/shallow-copied ledger values without
mutating their original owner. C is opaque and must not be copied or used after
free. Every call requires one serialized caller; concurrent request plans do
not make the API safe for concurrent method calls.

## Atomic reservation

One reservation supplies an exact binding, nonzero target and request ID, plus
an immutable list of channel ID/capacity/local direction entries. The complete
plan is validated before committing anything:

- Binding must match the ledger and target must be nonzero.
- Accepted request IDs strictly increase, with no wrap. Different targets do
  not create separate request-ID namespaces.
- Channel IDs are nonzero and unique within the plan **and across all accepted
  plans**, regardless of target, direction or settlement.
- Directions are receive/send only. Each capacity is positive and fits the
  negotiated per-channel maximum.
- Count fits the remaining **shared** channel count. The sum of all channel
  capacities, not buffered usage or current credit, fits the remaining shared
  aggregate. Each addition is checked before it happens.
- Only after the whole plan/window owner is successfully constructed are its
  key, IDs, capacity/count and last accepted request committed.

Refusal changes no counters, IDs, window state or accepted-request watermark and
does not abort existing work. A trusted local caller can retry a refused plan.
**This watermark is not a wire replay counter**: the future request/transport
owner must consume every received request ID, including refused operations,
before invoking this ledger. No reservation is evidence of a current target/
content lease or permission to execute.

## Steps, fencing and lifetime

Every Step checks the complete association and dispatches only to its owned
request plan/channel. It uses the unchanged window actions in
`vm-channel-plans.md`, including zero initial credit, full-write staging and
drained-claim phases. Any step/association/direction/action/byte-shape failure
terminally aborts **all** admitted plans. There is no partial recovery. The future
transport owner must also close/fence its stream; this local ledger cannot do so.

Read-only local-end/settlement queries return false for missing, mismatched or
failed keys without opening channels. A copied Usage snapshot reports committed
capacity, channel/plan counts, last accepted request and terminal failure.
Snapshots remain available after abort and retain all reservations.

**Reservations and IDs last until the entire ledger is destroyed.** EOF, local
end, drained peer claims, abort and free do not prove VM/resource cleanup or
authorize ID reuse on a surviving stream. There is deliberately no release API
before a trusted transport/resource lifecycle owner exists. Consequently at most
64 channels can ever be reserved in this conservative owner's lifetime, even if
earlier requests settle. Closing/destroying local accounting is not remote
cancellation acknowledgement or proof of cleanup.

## Authenticated bound owner

`NewChannelSession2` / `st_vmchannels2_new` require the expected current local
binding and TLS role. They inspect readiness provenance without consuming it,
construct a ledger from the **private negotiated** window profile, then commit the
one-use claim. Returned failure leaves readiness unchanged/open and caller-owned;
success transfers the original TLS connection and continuous decoder, not a
reset/copy/new stream. Go clears the supplied ReadyStream2 value. C callers must
relinquish the original pointer. All aliases must be relinquished; no C dangling
pointer is safe. Go shallow copies of the bound owner are invalid and cannot
close or mutate the original.

No public raw I/O, mutable decoder or ledger pointer escapes. The private stream
is retained for the future typed transport implementation. Independent local
ledger constructors cannot mint another bound owner for this readiness token.
Public profile/counter/version/role mutations, stale expected binding and repeat
claims fail before consumption. A negotiated profile is still metadata, not VM
attestation, current target/content lease or proof the peer remains alive.

Reservation refusal preserves the active transport and all reservations. Any
Step failure terminally aborts the ledger **and closes the raw transport**, without
TLS close_notify or remote cleanup claims. Explicit Close is idempotent on the
live owner, also aborts accounting and retains failed usage snapshots until
destruction. Old readiness cancellation callbacks cannot close the transferred
stream. This owner currently registers no I/O watches, queues, timers or endpoint;
future private I/O must own/detach its watches before operations that can close.
The bound session itself does not consume wire request IDs or implement frame-to-
window dispatch. A fresh server session can now transfer exclusively into the
request-only I/O/replay owner in `vm-receive2.md`, which reserves no ledger capacity
and exposes no channel I/O. That owner is not a wire admission agreement.

## Verification and remaining integration

Native/Linux ordinary/C ASan/UBSan and Go-race gates cover independent byte/count
limits, mixed concurrent plans, exact keys/directions/actions, failed-reservation
rollback, monotonic/exhausted request IDs, global channel-ID collisions, input
ownership, copied/default Go owners and unchanged C error outputs. Positive
1..64-lane matrices test settlement without budget refresh. Actual Go↔C
differential traces compare every action and usage snapshot across deterministic
and randomized sessions. Fuzzing checks bounds, atomic refusal and no revival.
Independent Go/C mutations reject weakened aggregate/count/ID/atomicity/fencing
checks. The bounded binary test-peer input is not a production protocol.

Actual both-role Go↔C TLS/readiness/bound-owner tests verify unchanged decoder
identity/counters, post-handoff framing, negotiated byte/count/per-channel limits,
no budget refresh after settlement, failed construction without consumption,
one-use/copy/default/mutated provenance, retained readiness-handle cancellation,
transport closure on step failure, usage snapshots after Close and C fd reuse
after repeated Close/Free. Tests access private framing solely to verify stream
continuity, not to dispatch typed operations. Independent Go/C mutations reject
weakened one-use/binding/private-budget/close/decoder-transfer checks.

Typed proposal codecs and complementary direction/capacity policy now exist in
`vm-channel-plan2.md`; they are not called by this owner and prove no wire agreement.
Still required: exact operation/proposal acceptance/refusal,
wire replay ownership and immutable endpoint admission agreement, then transport-bound byte/
drain owners and operation authorization. Any future reservation release/reuse
needs independent current resource/lease postconditions, not merely
`ChannelsSettled`. Stream-bound accounting is not global VM admission across
multiple connections, guest enforcement, or proof of resource cleanup. Keep
dispatch and exec refused until those gates are proven.
