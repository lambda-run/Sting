# CTX-05 Enforce compaction invariants.

Status: researched design proposal; implementation and acceptance remain open. Part of [CTX dossier](../01-context-assembly.md). [All tasks](../task-index.md).

## Original obligation

Preserve criteria, capabilities, pending effects, conflict state, decisions and uncertainty across compaction.

**Original acceptance:** Adversarial and stale-source fixtures show that compaction neither drops obligations nor promotes tool text into policy.

## Separate research pass

Search query issued for this task: `LLMLingua prompt compression budget controller paper limitations`.

Research basis: [P03 LLMLingua: Compressing Prompts for Accelerated Inference of Large Language Models](../reading-ledger.md#p03); [P04 The Instruction Hierarchy: Training LLMs to Prioritize Privileged Instructions](../reading-ledger.md#p04). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Preserve obligations structurally, outside free-form summarization. Compaction may shorten explanatory text while carrying exact references to governing records.

## Concrete mechanism

Define an obligation set with criterion IDs, unresolved effect IDs, grant descriptions, conflict IDs, human decisions, and uncertainty entries. The compaction validator compares before/after required sets and refuses missing or authority-upgraded entries. Markdown summaries expose links to these records and cannot override them. Validate source closures before accepting a summary; stale summaries can remain historical but are ineligible to justify current action.

## Failure fixtures and acceptance work

Use adversarial retrieved text, contradictions, unfinished external calls, renamed criteria, and nested summaries. Assert set preservation and nonpromotion of authority mechanically. Human review or model evaluation assesses prose usefulness separately; structural preservation is not a proof that the prose conveys every nuance.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

