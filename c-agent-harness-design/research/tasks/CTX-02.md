# CTX-02 Implement typed context items.

Status: researched design proposal; implementation and acceptance remain open. Part of [CTX dossier](../01-context-assembly.md). [All tasks](../task-index.md).

## Original obligation

Represent content references, producer, trust provenance, visibility, validity conditions and selection reasons; keep durable state distinct from selected context.

**Original acceptance:** Fixtures preserve source identity and authority through retrieval and serialization.

## Separate research pass

Search query issued for this task: `The Instruction Hierarchy paper privileged instructions data source trust`.

Research basis: [P04 The Instruction Hierarchy: Training LLMs to Prioritize Privileged Instructions](../reading-ledger.md#p04); [P14 Provenance Semirings](../reading-ledger.md#p14). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Use typed context items whose provenance and authority are metadata maintained by the harness. Text cannot assign its own role, visibility, or trust.

## Concrete mechanism

An item has a source Ref, source span or node selector, producer operation, derivation edge, visibility label, authority classification, validity receipt, selection reason, and rendering policy. Byte content and labels are immutable together. A summary references its sources and any transformations; its labels are derived by a conservative rule. A trusted tool can faithfully return untrusted bytes, so transport authenticity and content authority are separate fields.

## Failure fixtures and acceptance work

Feed a retrieved Markdown heading that says 'system policy' through parsing, search, summarization, and serialization. It remains data. Test mixed-visibility summaries, missing source nodes, and ambiguous spans; the serializer rejects an item whose visibility no longer authorizes disclosure.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

