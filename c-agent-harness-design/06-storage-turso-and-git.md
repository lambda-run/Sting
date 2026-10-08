# Storage Turso and Git

Status: proposed persistence model. Turso adoption, exact native ABI, schema, isolation behavior and browser storage strategy require a pinned prototype.

## Authority and representations

Use the state store for managed objects, revision heads, attempts, messages, query receipts, evidence, conflicts and activation metadata. Use immutable blob or artifact storage for large payloads. Git can preserve source trees and source-oriented history through a narrow C interface. Define which authority decides publication; the database and Git cannot independently elect conflicting current versions.

The same logical snapshot can reference a Git tree, a set of managed object revisions, language facts and executable artifacts. A source commit is not automatically an activation, accepted task result or portable runtime checkpoint.

## Proposed logical records

| Record family | Essential information |
| --- | --- |
| Objects and revisions | Logical ID, class, schema, immutable payload reference and provenance |
| Heads and snapshots | Selected revisions, generations, expected prior values and commit decision |
| Attempts and plans | Governing task/plan revisions, input manifests, status and completion evidence |
| Messages | Inbox receipts, deduplication keys, outbox entries, routing and protocol state |
| Effects | Intent, dispatch, settlement or uncertainty, external correlation and reconciliation |
| Language facts | Exact source/configuration/provider revisions, typed facts and completeness |
| Queries and contexts | Definitions, scope receipts, result references and selected model-visible inputs |
| Candidates and conflicts | Read sets, mutation set, validation obligations, competing intents and decisions |
| Activation and recovery | Version-set manifest, checkpoints, fences, trial state and fallback roots |
| Retention | Active references, reader pins, backups, tombstones and collection epochs |

These are logical entities, not a settled table-per-entity design. Select keys and indexes from measured access patterns. Distinguish an exact query receipt needed for correctness from a disposable search index used to find likely relevant nodes.

## Turso C boundary

Pin the engine, header/ABI version, build flags and integration mode. Specify database and statement handle ownership, parameter binding, returned buffer lifetime, error categories, asynchronous completion, interruption, thread use and shutdown. A C wrapper must not allow database work to block the actor scheduler indefinitely.

Record the actual underlying engine dependencies and toolchain. A C ABI does not imply the engine is implemented in C. Evaluate the engine's documented and observed transaction, durability and platform behavior under the chosen configuration rather than assuming compatibility from a familiar SQL interface.

## Transaction design

Keep transactions short. Perform model calls, parsing and compilation outside a database transaction against immutable inputs. Publication verifies current grants, head generations, object reads, query scopes, candidate evidence and required artifact availability, then atomically writes the authoritative decision and durable outgoing events.

Test write skew, predicate or membership changes, duplicate operation IDs and concurrent task completion. If the selected engine cannot express the required validation directly, use an explicit serialized commit service or another justified mechanism. A database default isolation level must not silently define the harness's semantic correctness contract.

## Database and artifact publication

A proposed order is to prepare immutable artifacts first, verify their availability and durability, then commit database references and publication intent. Publish external references such as Git heads through an idempotent reconciler. The exact order must be chosen and fault-tested; it is not an established implementation.

Record crash states for preparation before commit, commit before acknowledgement, and commit before external reference publication. Orphaned prepared artifacts can be collected after proving no live intent references them. A committed snapshot whose required artifact is unavailable must be detected and handled under the recovery contract.

## Durable effects and checkpoints

The effect journal distinguishes intent, dispatched, settled, failed and uncertain states. On restart, reconcile uncertain operations before replaying actions that may already have happened. Inbox/state/outbox atomicity covers local state changes, not remote systems.

A checkpoint barrier captures a consistent set of actor frames, mailbox positions, pending operations, code/schema versions and roots. Checkpoint serialization excludes process-local pointers and descriptors. Restoring a checkpoint reacquires resources under current authorization and reports resources that cannot be reattached.

## Compact physical storage

Evaluate immutable chunks, arenas, packed node tables, interned strings, structural sharing and copy-on-write structures. Fine-grained logical revisions can be represented by larger physical blocks with field-level indexes. Decide which facts are materialized and which are derived on demand.

Measure index amplification, minimum allocation size, copy cost, source-to-AST expansion, snapshot pinning, cache duplication and repeated edit history. Full representation fidelity remains required; compact storage must not omit fields or extension data. Explicitly cap disposable caches while preserving active roots and accepted evidence.

## Retention and disaster recovery

One root registry should cover Git, managed objects, messages, checkpoints, active candidates, in-flight readers, backups and fallback versions. Collection must coordinate with publication and pin acquisition. Deduplication records need a documented retention policy distinct from ordinary logs.

Backups must include a consistent closure of authoritative database state, referenced blobs, Git objects, decoding schemas, recovery binaries and required configuration. Keep secret recovery policy separate from public manifests. Test restoration on a clean host with the original runtime unavailable. Local rollback alone does not satisfy this requirement.

Related: [identities](03-identities-revisions-and-provenance.md), [managed objects](04-managed-objects-and-workspaces.md), [recovery](17-self-modification-and-recovery.md), [open decisions](23-open-decisions-and-risks.md).
