# Target/content lease ownership

Status: Go `LeaseRegistry2`/`Lease2` (`internal/vmwire/lease2.go`) and C
`st_vmlease_registry2`/`st_vmlease2` (`src/vmlease.c`, `sting/vmlease.h`)
implement broker-side target/content lease ownership: immutable trusted
policy binding, lazy expiry, revocation/disconnect fencing, outstanding-operation
claims and explicit restart reconciliation. **A lease produces RequestGrants
for the request owners — it grants no dispatch, resource, cleanup, release or
exec authority by itself.** Physical reclamation is the later dispatcher's
job, fed by reconciliation claims.

## What a lease is

A lease binds one immutable `RequestPolicy` — exact session/incarnation
`Binding`, nonzero target identity and locally owned project/environment/
baseline content digests — to a single live connection incarnation. The
registry never rewrites trusted content: `Issue`/`st_vmlease2_issue`
requires the policy to already carry a valid binding, target, contract and
operation mask; the policy's content digests are stored, not interpreted.

Because grants are looked up by exact binding, cross-session, cross-target
or cross-baseline reuse **cannot produce a grant**: a foreign binding has no
lease and `Grant`/`st_vmlease2_grant` fails. Each binding holds at most one
live lease; re-issuing while live refuses.

## Lifecycle and fencing

- `Grant` yields the `RequestGrant` the `RequestReceiver2`/`AdmissionServer2`
  consume — only while the lease lives. A dead lease admits nothing.
- `Admitted` records each accepted wire operation as outstanding (the
  exchange's accepted record is the trigger). Duplicate or invalid request
  IDs refuse without fencing the lease.
- `Settled` removes one claim once its lifecycle postconditions are
  independently evidenced by the later dispatcher.
- `Revoke` terminates the lease: no further grants, outstanding ops fenced
  and retained as claims.
- Expiry is lazy on the trusted monotonic clock: the first access after the
  TTL terminates the lease with reason 2 and retains its claims.
- `Disconnect` records transport/incarnation loss: the lease terminates and
  its outstanding operations become claims. A timed-out or interrupted
  operation is **unknown-outcome**, never success — matching the design
  rule that channel loss invalidates the incarnation and never triggers
  host Apply.

## Reconciliation

Reconnect requires explicit reconciliation: `Reconcile`/`st_vmlease2_reconcile`
adopts claims from a **terminated** lease into a different **live** lease.
Every claim must name a real outstanding operation of the old lease — a
bogus or invented claim refuses the whole call without adopting anything,
so claims cannot migrate across targets/baselines. Adopted claims are
recorded as outstanding under the new incarnation; what the later
dispatcher does with them is separately authorized. Nothing is silently
replayed and no operation is retried by the lease owner.

Terminated leases are retained in the dead set so claims survive until
reconciled or the registry is destroyed; `Reason` reports 1 revoked,
2 expired, 3 disconnected — provenance only.

## Still open

Current operation authorization around grants (the dispatcher consuming
these leases), actual resource reclamation, dispatch and capacity/ID
release remain unimplemented; a live lease plus an admitted operation is
not dispatch authority, and a dead lease's claim is not cleanup proof.
