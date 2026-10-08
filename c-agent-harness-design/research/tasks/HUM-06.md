# HUM-06 Build reviewable decision views.

Status: researched design proposal; implementation and acceptance remain open. Part of [HUM dossier](../10-trust-human-control.md). [All tasks](../task-index.md).

## Original obligation

Show exact base/current/candidate changes, criteria, evidence, uncertainty, costs and pending effects.

**Original acceptance:** An authorized operator can resolve competing intents using concrete revision-bound information.

## Separate research pass

Search query issued for this task: `Guidelines for Human AI Interaction Amershi 2019 paper user control`.

Research basis: [P12 Verifying Semantic Conflict-Freedom in Three-Way Program Merges](../reading-ledger.md#p12); [P14 Provenance Semirings](../reading-ledger.md#p14); [P26 Linearizability: A Correctness Condition for Concurrent Objects](../reading-ledger.md#p26). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Present a decision bundle tied to exact base/current/candidate revisions and the specific authorization requested.

## Concrete mechanism

Include semantic and textual diffs, correspondence ambiguity, changed criteria, required/available evidence, failed checks, uncertainty, authority scope, expected effects, known/estimated/unknown cost, and retention/rollback limits. Link to full Markdown artifacts without requiring the model's prose summary to be trusted. Refreshing the view does not retarget an approval silently; if inputs change, the old decision remains about the old bundle.

## Failure fixtures and acceptance work

Open a review, modify the candidate and policy, then click the old approval in a fixture. The broker rejects stale preconditions or records approval only for the original candidate. Test restricted evidence and inaccessible sources; the view must disclose limits without leaking hidden details.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

