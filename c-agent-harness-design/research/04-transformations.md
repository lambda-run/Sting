# Transformation algebra, reconciliation, and publication

Research basis: P07, P10–P12, P21, and P26 in the [reading ledger](reading-ledger.md). Tasks: [XFM-01](tasks/XFM-01.md), [XFM-02](tasks/XFM-02.md), [XFM-03](tasks/XFM-03.md), [XFM-04](tasks/XFM-04.md), [XFM-05](tasks/XFM-05.md), [XFM-06](tasks/XFM-06.md), [XFM-07](tasks/XFM-07.md).

## Operations as partial functions

A transformation T is a partial function from an exact interpreted snapshot to a candidate plus evidence obligations. Its record contains recipe revision, typed targets, preconditions, actual reads, predicate reads, writes, intended effects, invalidations, preimages, authority scope, and required checks. Failed preconditions are meaningful results, not exceptions to bypass by raw text editing.

Primitive operations include field replacement, sequence insertion/removal/reordering, move/copy/split/merge, source-region replacement, binding-aware rename, and generated-artifact regeneration. High-level refactorings expand into these operations while retaining their semantic intent. Each sequence operation uses stable anchors plus an explicit tie-breaking or conflict rule; raw array positions are not stable under concurrent insertion.

## Composition and independence

T2 composed after T1 is defined only if T2's target correspondence and preconditions hold on T1's result. Rebase means constructing T2' against a new base using justified correspondence, then validating its intent and required evidence. It is not merely shifting offsets or replaying an old patch.

Two operations commute only relative to state S, interpretation C, and an observation model O:

```text
T2(T1(S)) and T1(T2(S)) are both defined
and equivalent under O
and preserve required identity, authority, and obligation constraints.
```

An executable conservative sufficient check rejects write/read and write/predicate overlap and requires semantic footprint independence. Scope, binding, ownership, ABI, generated-input, and documentation dependencies enlarge that footprint. When completeness is unknown, the system cannot declare independence merely because fields differ.

Example: moving declaration f and renaming f may compose through logical identity. Moving f into a scope containing a different g while another operation renames f to g can capture references. The combined binding graph must validate even when the move changes only a parent field and the rename changes only a name field.

## Reconciliation object

Persist base, competing proposals, intents, receipts, failed assumptions, mapping candidates, attempted resolutions, current owner, and escalation budget. A resolver creates a new candidate; it cannot publish on the authority of prose consensus. Candidate checks bind the exact combined revision and interpretation matrix.

Validation tiers must be named: exact source preservation, syntax validity, binding/type checks, supported formal relational checks, tests, builds, and human review. A tier's success does not imply stronger tiers. Unsupported semantics produce unknown or required review, not an invented proof.

Repeated contention consumes a stable goal-lineage budget. Escalation may serialize work under a bounded lease or request an authorized choice between incompatible goals. Lease ownership never bypasses validation, and a crashed resolver does not retain perpetual control.

## Inversion and effects

An inverse proposal uses retained preimages and postimage expectations. It restores intended fields only if intervening changes permit it. Undoing a rename should preserve a later body edit; undoing a move after its destination was deleted should conflict. Historical head rewind is a different operation with wider consequences and cannot pretend unrelated work never happened.

Structural inversion does not undo model billing, remote writes, emitted messages, or real time. Those require effect-specific compensation or reconciliation. Compensation may itself fail and has a separate lifecycle.

## Atomic publication

The [shared coordinator contract](00-shared-contract.md) validates receipt freshness, expected heads, current authority, attempt eligibility, and exact evidence, then commits heads, scope generations, decision, and idempotent outcome together. Object closure is durable first. Duplicate requests with the same operation ID and digest return the same outcome; reusing an ID for changed intent fails.

Acceptance must cover both orders of move/rename, parent-delete/child-edit, negative reads, stale evidence, cancellation, and revocation. The remaining implementation work includes provider-specific semantic footprints, candidate validators, and host durability. The formal merge literature motivates stronger correctness questions; it does not solve arbitrary multi-language merging automatically.

