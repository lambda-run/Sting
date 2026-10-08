# Incremental queries, negative reads and transformation laws

## Query identity and result algebra

Define a query key as `(rule identity/version, canonical parameters, source snapshot, configuration, provider/schema set, authorization view)`. Separate a reusable recipe identity from a particular execution ID. Store evaluation state independently of semantic truth: queued/running/completed/cancelled/failed; when completed, value plus completeness and coverage. An incomplete empty collection cannot become a complete false existential.

A tracked reader records dependencies as evaluations occur. Include object/field reads, collection membership, predicates/ranges, configuration, rule/provider versions, external evidence and visibility policy. Persist receipts alongside results, not only in an in-memory dependency map.

## Dependencies on absence

For `NoExport(scope, "foo")`, record the predicate and the index/scope revision over which it was complete. Two proposals that both read this absence then create `foo` conflict even though neither read an existing declaration. A simple safe implementation uses coarse per-scope membership generations. Finer range/predicate receipts are an optimization requiring sound affected-predicate enumeration.

Do not validate only returned node IDs. Also validate that the collection searched, configuration universe and completeness watermark remain valid. ACL-filtered absence is not global absence. Negative answers over a partially indexed workspace must state the covered region and cannot satisfy a global precondition.

## Incremental reuse

Use immutable memo records and a reverse dependency index. Reuse requires rule compatibility, valid receipts and sufficient coverage. Re-evaluate when dependencies might have changed; if the output is equivalent under a specified equality, downstream semantic facts may remain reusable. Source-fidelity outputs use a stricter equality than type facts: a comment-only edit can leave types unchanged while changing documentation, spans and exact source.

Salsa/Adapton supply useful algorithmic ideas [G36, P05/P06/P08/P09], but branching snapshots, authority-scoped results and commit receipts are harness work. No reviewed Go package was established as a drop-in implementation of the complete contract. Record this as a research finding, not proof that no such library exists.

## Cycles, concurrency and cancellation

Classify each query family: acyclic dependency; monotone fixed point with a lattice and convergence bound; explicitly unsupported recursion. Track strongly connected components where needed. A cycle is not silently resolved by returning an empty result. Fixed-point receipts include the component and covered inputs.

Coalesce identical in-flight work but maintain per-subscriber cancellation. One subscriber leaving must not cancel a shared computation still owned by others. A generation fence prevents abandoned workers from installing results after replacement. Bound queue size, fanout, recursion depth, retained snapshots and work per query. Reserve capacity to settle cancellation.

## Transformation record

Each operation includes input snapshot; logical selectors; expected native/schema versions; positive and negative read receipts; typed write set; preconditions; intended semantic effects; retained preimages; renderer policy; invalidated analyses; required acceptance evidence; authority; and resource budget. The write set includes scope membership and generated artifacts, not just textual ranges.

Composition is defined over operation semantics. Two edits commute only when both orders preserve preconditions and yield equivalent allowed effects under the chosen observation set. Disjoint byte ranges are a useful fast path for suspicion filtering, not a proof. Changes to scope, imports, macro definitions and build configuration can invalidate remote edits.

Rebase maps selectors and receipts to a new snapshot, rechecks preconditions and re-executes affected validation. It may produce ambiguity requiring reconciliation. Inversion creates a new operation using retained preimages and current-state validation; it does not erase history or undo an already completed external effect.

## Publication and conflict escalation

Create the combined candidate before final semantic validation. Attach exact evidence to its digest, not to each independent proposal. At publication compare all required head and authority generations again. If another publication intervenes, revalidate or reject. A database transaction cannot contain a long compiler run; use prepare/validate followed by a short conditional publication.

Reconciliation has an owner, attempt lineage, bounded alternatives and escalation policy. It can serialize a narrow scope or request human choice after repeated incompatible intent. An agent cannot auto-approve its own policy change because it resolved a code conflict.

Acceptance fixtures include absent export creation, scope capture, import alias collision, macro expansion changes, generated-file races, parser upgrades during rebase, cancelled shared queries and stale visibility-scoped cache hits. The expected result may be rejection or explicit uncertainty, not always automatic merge.

## Deeper implementation work

The [revision-2 dossier](implementation/08-query-receipt-engine.md) specifies API-level integration, state transitions, failure fixtures and additional open tasks for this area. Its current source observations qualify the proposed adapter; they do not constitute implemented behavior.
