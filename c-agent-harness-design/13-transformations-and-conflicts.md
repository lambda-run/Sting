# Transformations Transactions and Conflict Resolution

Status: proposed semantic editing contract. Full AST granularity is an input to this contract, not a substitute for it.

## Transformation record

An operation identifies its recipe and provider revisions, base snapshot, target nodes and fields, source preconditions, broker-observed reads, query receipts, mutation set, intended semantic effects, authority requirements, invalidated analyses and required checks. Retain preimages or equivalent immutable references for reversible inspection and undo proposals.

Operations can preserve source locally or request full regeneration. They declare their behavior. A transformation that changes formatting globally cannot present itself as an exact local edit merely because the resulting AST parses.

## Composition

Specify how one operation changes the valid inputs and identities of another. A move followed by a rename may preserve an explicit logical target. A copy creates new occurrences whose later edits must not redirect to the original. Deleting a parent may invalidate all descendant operations.

Commutativity is a property under explicit conditions and evidence. Different fields or files do not automatically commute: two edits can change one scope, ABI, message contract, task criterion or generated artifact. Equivalent final bytes also do not necessarily imply equivalent effects or provenance.

## Semantic invariants

Recipes state invariants such as preserving binding, avoiding capture, maintaining a signature contract, retaining source trivia, updating all required references or preserving ownership semantics. Validate the applicable conditions with language-specific services and tests. Unknown dependencies widen the validation obligation or require controlled serialization.

Keep syntax validity, source fidelity, type correctness, contract compatibility and behavior evidence as separate checks. A combined candidate may satisfy one and fail another. Report failures with exact source and revision references.

## Transaction lifecycle

1. Create a private candidate at an immutable base.
2. Record observed reads and query scopes while inspecting and editing.
3. Advertise bounded edit intent for early coordination.
4. Apply operations, preserving draft state and operation history.
5. Validate the candidate against pinned inputs and policies.
6. Compare dependencies with current heads and authority.
7. Rebase or reconcile where necessary, then revalidate the combined result.
8. Conditionally publish the intended snapshot and durable events.

No database lock should span model deliberation. Intent announcements and advisory leases reduce wasted work but do not authorize publication or replace commit checks. A lease expiry cannot turn an invalid candidate into a valid one.

## Conflict classes

| Class | Example | Required response |
| --- | --- | --- |
| Text or structure | Both agents replace one body or alter a shared Markdown delimiter | Reconcile source/structure and reparse |
| Binding | One agent moves a declaration while another renames a reference | Resolve identities and check capture under the combined scope |
| Contract | Copying enqueue becomes borrowing while another agent shortens buffer lifetime | Validate ownership and runtime behavior |
| Configuration | A compiler flag changes the meaning of an unchanged header | Recompute affected semantic views |
| Predicate | Both agents create a symbol after observing its absence | Recheck scope membership and resolve the duplicate intent |
| Goal or authority | Acceptance criteria change during an attempt | Reject automatic completion of the new revision |
| Documentation | Code changes while its explanation and examples remain stale | Satisfy update obligations or authorize a no-impact decision |

## Reconciliation as durable work

A conflict object carries both intents, common base, current head, candidates, failed assumptions, evidence and acceptance requirements. A resolving actor receives a revisioned task and scope; it does not gain authority to weaken the governing criteria.

Resolution may combine edits, choose one, defer both, serialize future work or escalate an intent decision to an authorized human. Preserve rejected proposals and rationale. The resolution itself can become stale and must pass fresh publication checks.

## Undo and external consequences

An inverse source transformation is not necessarily an inverse runtime effect. Reverting a schema declaration does not restore data already migrated; reverting a tool request does not undo a remote action. Model undo as a new authorized candidate or compensating operation with its own evidence.

Maintain retained preimages and identity mappings for structural undo where possible. If intervening edits make an inverse ambiguous, produce a conflict instead of replacing current work with old bytes.

## Contention policy

Bound retries, reconciliation cost and speculative branches. Use measured contention to adjust ownership and scheduling. High-contention or poorly understood changes can be serialized without claiming that serialization proves semantic correctness. Provide clear escalation when competing goals require a product decision rather than another code merge.

Related: [query receipts](12-semantic-query-engine.md), [managed objects](04-managed-objects-and-workspaces.md), [actor protocol](05-actors-messages-and-scheduling.md), [failure examples](26-protocol-examples-and-failure-cases.md).
