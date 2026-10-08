# Shared contract and atomicity model

Status: proposed normative design, revision 1. Research complete at the scope recorded in the reading ledger; production implementation remains open. This document resolves cross-component vocabulary for the eleven dossiers and 77 task notes. Where these proposals are more precise than earlier prose, they are a reviewable design refinement, not evidence that existing code implements them.

## Authority and state boundaries

The initial local deployment has one commit coordinator per independently authoritative workspace. Parsing, querying, model work, candidate construction, and verification run concurrently on immutable snapshots. The coordinator serializes short validation/publication decisions. It never waits for a model, compiler, network effect, or another actor while holding its commit lane or a database transaction. This is a deliberate implementation hypothesis; sustained commit throughput must be measured before choosing a distributed coordinator.

Durable authority consists of immutable objects plus transactional references: heads with monotonically increasing generations, current grants and revocations, task criteria, accepted publications, operation outcomes, and an append-only decision log. Heads may move back to an old revision but their generations never rewind. Content hashes identify bytes under an encoding/hash domain; logical IDs identify entities; neither substitutes for authority.

All authoritative mutations must pass through this coordinator or an explicitly equivalent adapter contract. A mounted workspace, shell, Git binding, parser, or database handle must not bypass it. Files exposed to tools are snapshot materializations or candidate overlays. Importing their changes constructs a proposal. Unmanaged external files remain observations and cannot be assumed transactional.

## Common immutable reference

```text
Ref = {domain, logical_id, revision_id}
Interpretation = {language, provider_digest, schema_digest,
                  target, dialect, options_digest, generated_inputs_digest}
ActorFence = {actor_id, incarnation, attempt_id, attempt_revision}
HeadExpectation = {head_id, generation, revision_id}
```

References to a current head are resolved once at operation start and the resolution recorded. A durable record never relies on a pointer, process ID alone, wall-clock order alone, or a mutable path to reconstruct its input. Paths remain useful locators with their own membership receipts. Unknown provider fields are retained in a native payload, with explicit adapter coverage, rather than discarded by a universal AST.

## Dependency receipt

```text
Receipt = {
  query_definition, parameters, snapshot, interpretation,
  value_digest, execution_state, completeness_scope,
  object_reads: [(Ref, field_path, field_version)],
  predicates: [(predicate_id, arguments, scope_id, scope_generation)],
  subqueries: [receipt_id], observations: [observation_id],
  visibility_scope, policy_dependencies, producer_fence,
  created_at_event, receipt_schema
}
```

A field path is typed and schema-versioned, not an unescaped textual selector. A predicate covers precisely the searched collection or a conservative enclosing scope. An empty result still has a receipt. Changes to membership, meaning, interpretation, or index completeness invalidate the corresponding scope generation. A trusted provider declares its coverage; an incomplete or opaque provider requires broader validation or blocks an operation that needs exhaustiveness.

Query execution state and value are separate: a completed boolean query may return true or false; a partial enumeration may contain useful items; unknown means the requested fact is not established. Failed, cancelled, and computing are not false. Completeness has a scope, configuration, and revision. A negative claim outside that scope is invalid even if the payload is an empty vector.

Receipt validation can reject conservatively on any version change. A later optimization may re-evaluate a query and establish value equivalence, but must issue a new receipt tied to the new dependencies. Retaining a cached value does not retain obsolete provenance or read permissions. See [QRY dossier](02-semantic-queries.md) and papers P05–P08 in the [ledger](reading-ledger.md).

## Prepare, validate, publish

1. **Observe:** resolve and pin immutable input roots; obtain authority-scoped query/context receipts.
2. **Construct:** run a typed transformation or import an overlay, recording actual reads, intended effects, preimages, and new immutable objects.
3. **Validate candidate:** parse and check the combined candidate under declared configurations. Evidence identifies the exact candidate, criterion definition, tool/provider, and dependency closure.
4. **Make objects durable:** persist and verify the candidate's referenced object closure through the storage adapter. Until committed, these objects are prepared roots with bounded retention; orphan objects are safe to collect later.
5. **Enter coordinator:** deduplicate operation ID; check actor/attempt fence, cancellation, expected head generations, current policy/grants, all receipts, and exact candidate evidence. Reconciliation that changes the candidate returns to step 3 outside the lane.
6. **Commit atomically:** append the decision, update heads/generations and predicate scopes, attach evidence, store the idempotent operation outcome, and create any permitted outbox intents in one authoritative transaction.
7. **Notify:** update disposable projections and deliver messages from committed records. Notification failure cannot undo publication or cause duplicate publication on retry.

The linearization point for local publication is step 6's successful durable transaction under the adapter's documented recovery semantics. A timeout while awaiting that result is uncertain: resolve by operation ID. Git export, filesystem views, search indexes, and UI state are projections unless a separate adapter explicitly gives them authoritative transactional status.

A database transaction alone cannot validate days of actor reasoning. The receipt recheck is the bridge from old observations to the short transaction. There is no claim that a selected Turso version already supplies this entire protocol. Its transaction, checkpoint, crash, and C-binding semantics remain implementation qualification work.

## External effects and human decisions

Dispatch authorization is a different linearization point from publication. The broker commits a dispatch intent after checking current authority and eligibility, then attempts the external call. A crash between durable intent and network transmission can leave dispatch uncertain; a crash after provider execution but before acknowledgement can leave effect and billing uncertain. Supported provider idempotency, status lookup, or explicit reconciliation resolves this. Local deduplication cannot create guarantees absent from the remote service.

Revocation and stop enter the same authoritative order as local publication and dispatch authorization. If revocation wins, new incompatible commits/dispatches fail. If dispatch authorization wins, the already authorized in-flight operation may complete; the command result names it. Emergency fencing first prevents new work, then cleanup reconciles what already escaped. A historical valid decision remains in history even after current authority changes.

Attempt eligibility and effect settlement are independent. Cancellation can immediately fence the attempt while its effect state remains `in_flight` or `unknown`. Late replies go to their original operation record and effect ledger; they never silently become the replacement attempt's output. A new attempt may explicitly adopt eligible evidence after validation.

## Retention and restoration

Pins, prepared candidates, active queries, model manifests, outbox operations, migration trials, backups, and accepted evidence are explicit roots with owners and budgets. Garbage collection marks from a consistent root set. A new durable root cannot be installed against objects already eligible for deletion without a retention barrier; marking and root publication coordinate through generations/epochs or the same serialized root transaction.

A checkpoint captures authoritative metadata and the complete reachable durable-object closure. A backup additionally transfers that closure into a separate failure domain, records decoder/runtime requirements and integrity metadata, and proves actual availability there. A Git commit alone is not this closure. A hash alone is not a backup. Current revocation state may be newer than a restored checkpoint; recovery therefore defaults to no inherited dispatch authority until reauthorized or reconciled with an authoritative revocation source.

## Named invariants

| ID | Invariant | Boundary |
|---|---|---|
| I01 | Accepted publication validates all required positive and predicate reads | Commit coordinator |
| I02 | Incomplete analysis never produces an exhaustive negative assertion | Query result construction and consumers |
| I03 | An operation ID has at most one committed local outcome | Transactional deduplication |
| I04 | Cancelled or superseded attempts cannot newly publish | Attempt fence at commit |
| I05 | Revocation before dispatch authorization prevents that authorization | Broker order |
| I06 | Late results retain original identity and cannot advance a replacement | Inbox acceptance |
| I07 | Visible durable references have an available retained closure | Object persistence and root publication |
| I08 | A retained snapshot cannot contain reclaimed live memory | Pin/ownership protocol |
| I09 | Summarization cannot grant policy authority | Provenance and promotion broker |
| I10 | Goal acceptance cites current criteria and eligible evidence | Acceptance transaction |
| I11 | Activation uses a compatible complete version set | Bootstrap activation record |
| I12 | Recovery and control can run under ordinary-work saturation | Admission reservations and independent supervisor |

Safety does not imply liveness. Progress claims assume a scheduled supervisor, functioning control storage or an explicit fail-closed mode, finite or interruptible worker steps, and eventual availability of required external dependencies. If an assumption fails, the allowed outcome is a visible blocked, failed, or reconciliation-required state—not fabricated success. The bounded model checks only a stated subset of these invariants; [executable specifications](11-executable-specifications.md) identify the remaining obligations.
