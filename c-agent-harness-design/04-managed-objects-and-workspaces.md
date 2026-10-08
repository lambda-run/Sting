# Managed Objects and Workspace Views

Status: proposed broker design inspired by the user's Niwa work. Niwa implementation parity is a separate comparison task.

## Managed and ordinary content

Selected plans, task definitions, acceptance criteria, contracts, runtime configuration, documentation and source objects should be mutable only through typed broker operations. Models and ordinary tools may receive read-only projections and private candidate views. Scratch files, temporary outputs and explicitly unmanaged content can remain writable under separate capabilities.

Choose managed classes deliberately. “Everything revision-aware” does not require serializing every temporary byte as a permanent object. It requires capturing decision-relevant inputs, transitions and accepted outputs with enough provenance to explain and validate the result.

## Broker request contract

A mutation proposal needs authenticated caller identity and incarnation, a scoped capability, operation ID, exact base snapshot, expected object revisions and head generations, broker-issued read receipts, typed changes, declared intended effects, and requested validation. Limits apply to node counts, payload sizes, traversal work and retained candidate state.

The broker checks current authority, object-class rules, structural validity, dependency freshness, documentation obligations and commit preconditions. Client-supplied identities or role labels do not establish authority. A model can express intent and propose dependencies, but the broker and query service record observed inputs independently.

## Candidate lifecycle

1. Read an authorized immutable snapshot and obtain read receipts.
2. Open a private candidate rooted at that snapshot.
3. Apply typed operations while preserving unfinished or invalid draft states where the class permits them.
4. Produce a diff covering source, structure, contracts, documentation and expected effects.
5. Validate the combined candidate under pinned providers and policies.
6. Recheck current authority and dependencies at publication.
7. Commit the snapshot or return a structured conflict with exact changed assumptions.

Draft validity and publish validity differ. A model must be able to construct an intermediate incomplete program without that program becoming active. An invalid draft remains contained and visible; it cannot bypass publication requirements by being written through a filesystem projection.

## Filesystem projections

A projection names the source snapshot, object mappings and materialization rules. Ordinary compiler and editor tools may require files, so provide controlled private trees. Importing their results creates a candidate transaction; it does not directly replace managed authoritative content.

Imports preserve source bytes, capture additions, deletions and renames, identify the base snapshot, and detect concurrent head changes. Define behavior for atomic-save rename patterns, symlinks, hard links, inherited descriptors, mmap, file watchers, open-unlink operations and stale directory handles. A path string check alone does not protect a backing store.

## FUSE role

FUSE is an optional native adapter over the same workspace API. It is not the only enforcement mechanism and is not required for browser execution. Begin with isolated materialized directories if useful, while keeping the final API compatible with snapshot mounts, private writes, import, commit and discard.

If a FUSE view accepts writes, define which writes are temporary candidate edits and when they become typed broker proposals. Decide visibility and close/fsync semantics explicitly. A process exit or file close must not silently mean that a semantic transaction passed validation.

## Atomic publication

A task update, code edit and required documentation change may form one intended snapshot. Use one authoritative commit decision for the selected heads and evidence, with recoverable preparation of external artifacts. Avoid treating separate Git and database writes as a magically atomic transaction.

The publisher must handle stale revisions, revoked authority, interrupted validation, duplicate requests, orphaned artifacts and ambiguous acknowledgements. A retry with the same operation ID returns or reconciles the prior decision. A new candidate after rebase receives its own identity and fresh validation.

## Recovery and inspection

Persist candidate state, conflict objects, intended operations and references to evidence so another actor can resume after a context reset. Do not require reconstructing edit intent from an unstructured transcript. The inspector should show who proposed a mutation, which capabilities were checked, what changed, why a conflict occurred and which exact snapshot was published.

Acceptance fixtures include denied raw writes to a managed contract, legitimate tool-based materialization and import, stale snapshot rejection, concurrent renames, hard-link and descriptor bypass attempts, context-reset resumption, and idempotent handling of a duplicate publication request.

Related: [storage](06-storage-turso-and-git.md), [transformations](13-transformations-and-conflicts.md), [security](16-security-and-isolation.md), [failure cases](26-protocol-examples-and-failure-cases.md).
