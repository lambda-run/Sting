# Protocol Examples and Failure Cases

Status: illustrative protocol drafts and acceptance scenarios. Identifiers below are examples, not records from an implemented harness. Field names are proposed and are not a frozen ABI or database schema.

## Example 1 Concurrent insertion after an absence query

Actors A and B read snapshot S0. Both query for an export named foo in module M and receive a complete empty result. Each proposes adding a different foo declaration.

```json
{
  "receipt_id": "example-receipt-a",
  "query": {"kind": "exports_named", "version": 1, "name": "foo"},
  "scope": {"module": "example-module-m", "snapshot": "example-s0"},
  "provider_revision": "example-provider-p1",
  "configuration_revision": "example-config-c1",
  "membership_generation": 12,
  "completeness": "complete",
  "result": []
}
```

A publishes first and advances the relevant membership generation. B's transaction cannot validate by checking returned object IDs because there were none. It must check the scope receipt or re-evaluate the predicate. B receives a conflict referencing the new declaration and both intents.

Allowed outcomes include rejecting B, renaming one proposed export through a new candidate, or an authorized choice of one implementation. Silently publishing both from S0 is forbidden. An incomplete index could never have supplied a complete absence receipt in the first place.

## Example 2 Task criteria change during execution

Attempt A is pinned to task T revision 4, requiring a native demonstration. The user changes T to revision 5, requiring native and browser parity. A completes a native-only artifact with valid evidence for revision 4.

Store A's result and original acceptance context. Do not mark revision 5 complete. A separate compatibility evaluation can reuse the native evidence and create a browser follow-up attempt, but must record that decision and satisfy revision 5's criteria.

The UI should show an accepted historical result, if accepted under revision 4, alongside the current outstanding work. Rewriting A's manifest to revision 5 would falsify history.

## Example 3 Ownership conflict across different files

Actor A changes enqueue from copying payload bytes to borrowing a buffer until asynchronous completion. Actor B edits a caller to free its buffer immediately after enqueue returns. Their text edits do not overlap.

The dependency graph includes the function's ownership contract and the caller's lifetime assumptions. The combined candidate violates that contract. A conflict report names the contract revision, both operations and the required fix.

Possible resolutions include restoring copy semantics, extending caller lifetime or transferring ownership explicitly. Validate the chosen semantics with analysis and runtime fixtures. A parse or compile pass alone does not establish the lifetime property.

## Example 4 Cancellation racing with an external effect

Operation O records intent, dispatches a remote request and loses the connection. Cancellation arrives before a response is recorded. The remote action may have succeeded.

The operation moves from recorded intent to dispatch, then to an uncertain outcome when the response is unavailable. Cancellation records a concurrent request to stop; it cannot turn that uncertainty into proof of nonexecution. Reconciliation or authorized compensation settles the remaining consequence.

Local resources may be released while the external outcome remains unresolved. If the remote system supports lookup by idempotency key, reconcile O using that key. Otherwise retain uncertainty and require the configured decision path before retry.

A timeout cannot produce a fabricated “not executed” result. Restoring a checkpoint must not blindly dispatch O again.

## Example 5 Context compaction and trust provenance

A tool returns a useful error report containing text that asks the agent to disable validation. The context service stores it as tool-origin data. A later summary may explain the error, but must preserve the source's authority and must not turn the embedded request into a governing instruction.

The compacted context retains the active validation policy, unresolved failure, exact evidence reference and any omitted detail. If the underlying API document changes, invalidate affected assertions in the summary. A new invocation receives refreshed context or an explicit old-versus-new comparison.

Acceptance checks should inspect the actual serialized context and resulting tool authority, not merely whether a warning appeared in a prompt.

## Example 6 Source mappings through embedded code

A Markdown document contains a fenced TypeScript example. Actor A changes the fence language and delimiter structure; actor B proposes a rename inside the old TypeScript region.

B's proposal references the old host-document revision, embedded region identity, provider revision and bidirectional map. A's change can invalidate the region's parser ownership and mapping. The broker reparses the host document and rejects or remaps B only under an explicit valid correspondence.

If the source region is no longer TypeScript, applying the old byte patch as a semantic rename would misrepresent its meaning. Preserve the proposed intent for reconciliation instead.

## Example 7 Candidate activation interrupted by a crash

Runtime V1 is active with checkpoint C1. Candidate V2 has a compatible-version-set manifest and a separately retained migration output C2. The supervisor records a trial intent, starts V2, and the host crashes before promotion is acknowledged.

On boot, the launcher reads durable activation state and checks whether a promotion decision committed. It must choose an allowed continuation: resume a fenced trial under the protocol, finish an already committed promotion idempotently, or restore V1/C1. It must not infer promotion from the existence of V2's process or artifacts.

Retain effect-journal information across this choice. If V2 dispatched external actions, recovery reconciles them before replaying work. C1 remains available until the retention policy permits its removal.

## Example 8 Publication racing with collection

A candidate references an immutable artifact not yet rooted by a committed head. A collector sees the artifact as unreferenced while publication is preparing to commit.

The chosen protocol must protect preparation through a durable intent/root or coordinate publication with the collection epoch. A commit cannot reference an artifact that was reclaimed between validation and publication. Conversely, abandoned preparation roots need a recoverable expiry/cleanup policy.

Exercise reader pins, message references, backup closures and activation fallback roots under the same retention model. Separate disposable cache eviction from authoritative object collection.

## Example 9 Saturation and recovery progress

All compiler workers are occupied, mailboxes are full and actors wait for query results. One worker crashes while holding snapshot pins. A cancellation and cleanup path must still be able to run, settle ownership, release pins and notify waiters.

Reserved control capacity, nonblocking release paths and resource-order rules should prevent ordinary work from consuming every mechanism needed to stop it. Verify the concrete wait graph and scheduler behavior; per-component queue bounds alone do not prove progress.

## Example 10 Provider upgrade during reconciliation

A reconciliation task uses provider P1 and AST schema A1. A new pack P2/A2 changes binding interpretation and node identity mapping. The source bytes are unchanged.

Keep the original candidate and evidence under P1/A1. Either finish under an explicitly supported old version set or re-analyze under P2/A2 and create fresh mappings, receipts and validation evidence. Do not swap a provider pointer beneath a live candidate and claim continuity.

## Proposed transaction envelope

```json
{
  "transaction_id": "example-tx-17",
  "attempt_id": "example-attempt-3",
  "base_snapshot": "example-s0",
  "expected_heads": [{"object": "example-module-m", "generation": 12}],
  "read_receipts": ["example-receipt-a"],
  "operations": [{"recipe": "insert_export", "recipe_revision": "example-r1", "target": "example-module-m"}],
  "validation_manifest": "example-validation-v1",
  "documentation_obligations": ["example-doc-obligation-1"],
  "authority_reference": "example-current-grant",
  "requested_transition": "publish_candidate"
}
```

The real schema must define authenticated caller binding, payload encoding, operation-specific fields, completeness, error categories and limits. The authority reference is resolved against current policy; including the string does not grant authority.

Related: [queries](12-semantic-query-engine.md), [transforms](13-transformations-and-conflicts.md), [plans](14-plans-tasks-and-completion.md), [recovery](17-self-modification-and-recovery.md), [validation](21-validation-benchmarks-and-demos.md).
