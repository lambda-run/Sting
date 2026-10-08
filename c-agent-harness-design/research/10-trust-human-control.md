# Trust provenance and human control protocols

Research basis: P04, P14, P21–P26 in the [reading ledger](reading-ledger.md). Tasks: [HUM-01](tasks/HUM-01.md), [HUM-02](tasks/HUM-02.md), [HUM-03](tasks/HUM-03.md), [HUM-04](tasks/HUM-04.md), [HUM-05](tasks/HUM-05.md), [HUM-06](tasks/HUM-06.md), [HUM-07](tasks/HUM-07.md).

## Labels and authority

Keep four independent dimensions: authenticated origin, instruction authority, confidentiality, and epistemic status. Authentic tool output may contain malicious data. A user-authored Markdown document is not automatically policy. A model summary may accurately report a governing decision without being authorized to create one.

A derived artifact records source edges and conservative confidentiality. Combining sources cannot silently broaden disclosure or elevate instruction authority. Claims retain uncertainty and acceptance evidence; provenance is not truth. Prompt formatting helps the model interpret these boundaries, while broker checks enforce tool, mutation, and disclosure authority independently.

This is a protocol for controlled boundaries, not a whole-program information-flow proof over arbitrary C, plugins, or model internals. That stronger property would require a separate formal enforcement model.

## Promotion and grants

Policy promotion names an exact document revision, governing scope, affected goals/actors, evaluator consequences, expected policy head, and authorizing principal. Ordinary Markdown edits change content only. Promotion, demotion, and revocation are separate operations in the coordinator's authoritative order.

Delegated grants narrow scope, operations, time, and budgets; they never expand a parent's authority. Credentials remain in host-controlled storage and are represented in model context only by nonsecret capability descriptions. Current authority is checked at publication and dispatch authorization, not merely when the actor was created.

## Operator command record

```text
HumanCommand {
  command_id, authenticated_principal,
  exact_original_input, normalized_command, schema_version,
  target_ref, expected_revision_or_generation,
  requested_scope, attached_decision_bundle,
  accepted_event, resulting_transition, outcome
}
```

Commands include pause/resume, stop, goal amendment, reprioritization, grant withdrawal, candidate acceptance/rejection, and recovery authorization. Idempotency uses command ID and payload digest. Interpretation must not widen an ambiguous instruction. A decision bundle contains exact candidate/base/current revisions, changed criteria, evidence, uncertainty, effects, costs, and rollback limits.

Pause stops new ordinary execution/dispatch according to a stated policy; already running calls can continue candidate-only or be cancelled if requested. Stop additionally fences attempt publication and starts settlement. The returned status distinguishes command accepted, execution drained, and effects reconciled.

## Race table

| Earlier authoritative event | Later event | Required outcome |
|---|---|---|
| Revoke grant | Publish or authorize dispatch | Reject affected new action |
| Publish | Stop | Preserve committed revision; report it |
| Authorize dispatch | Stop | Attempt cancellation; preserve possible/applied effect |
| Amend goal criteria | Accept old evaluation | Reject or require explicit revalidation |
| Candidate changes | Approval of old bundle | Approval remains scoped to old candidate; no silent retarget |
| Stop | Late model/tool result | Store original result/effect observation; do not advance replacement |

A local order governs local authorization decisions. It cannot retroactively cancel a remote effect already authorized and dispatched. Exact history must reflect this limitation.

## Independent human access

Emergency fencing and recovery run outside the candidate's model/UI loop and failure domain. A hung actor scheduler must not block stop. The supervisor has narrow, independently versioned authority and reserved resources. If storage failure prevents durable recording, it reports that fact while fencing effects where possible; later reconciliation preserves what can be established.

Confidentiality is checked at retrieval, cache materialization, context dispatch, export, and restore. Summary caches and embeddings remain derived data with labels. Access revocation cannot undo information already sent to a provider; the disclosure record must remain honest. Restore starts without assuming old grants are still valid.

Validation combines prompt-injection/summary-laundering fixtures, exact decision replay, stale approval races, independent emergency stop, and revoked-cache/restore tests. Human control is part of the revision protocol, not an informal instruction that the next model response may forget.

