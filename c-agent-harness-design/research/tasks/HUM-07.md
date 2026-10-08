# HUM-07 Validate confidentiality across retrieval and restore.

Status: researched design proposal; implementation and acceptance remain open. Part of [HUM dossier](../10-trust-human-control.md). [All tasks](../task-index.md).

## Original obligation

Enforce visibility at query, context, export and reattachment boundaries; preserve redaction limitations.

**Original acceptance:** Restricted data and revoked authority do not reappear through cached summaries or restored checkpoints.

## Separate research pass

Search query issued for this task: `The Instruction Hierarchy privileged instructions prompt injection paper evaluation`.

Research basis: [P04 The Instruction Hierarchy: Training LLMs to Prioritize Privileged Instructions](../reading-ledger.md#p04); [P14 Provenance Semirings](../reading-ledger.md#p14); [P25 Macaroons: Cookies with Contextual Caveats for Decentralized Authorization in the Cloud](../reading-ledger.md#p25). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Enforce visibility at query, cache, context, export, model dispatch, and restore boundaries, including derived artifacts.

## Concrete mechanism

Bind cache keys and receipts to visibility scope; recheck current access when materializing content. Summaries carry conservative source-derived confidentiality, and declassification requires an explicit authorized operation. Restore defaults to no revived grants until current authority is established. Redaction changes replay capability and does not erase information already disclosed to an external model; retain an accurate disclosure record subject to policy.

## Failure fixtures and acceptance work

Revoke access after a summary is cached, then retrieve, export, compact, and restore it. No boundary may disclose the restricted content. Test filenames, counts, diagnostics, and embeddings as potential derived disclosures. Do not claim a full information-flow proof for arbitrary C or model internals without a separately verified enforcement model.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

