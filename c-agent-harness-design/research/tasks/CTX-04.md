# CTX-04 Version memory and summaries.

Status: researched design proposal; implementation and acceptance remain open. Part of [CTX dossier](../01-context-assembly.md). [All tasks](../task-index.md).

## Original obligation

Separate event history, assertions, accepted knowledge, summaries and working hypotheses; retain evidence and omitted scope.

**Original acceptance:** An actor can rehydrate a summary's supporting source snapshot and inspect unresolved disagreements.

## Separate research pass

Search query issued for this task: `Generative Agents Interactive Simulacra Human Behavior paper memory reflection retrieval`.

Research basis: [P01 MemGPT: Towards LLMs as Operating Systems](../reading-ledger.md#p01); [P14 Provenance Semirings](../reading-ledger.md#p14). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Separate memory records into observations, assertions, hypotheses, accepted decisions, and summaries. A summary is a versioned derived artifact, never an edit of event history.

## Concrete mechanism

Store source closure, summarizer version and invocation, selected scope, omissions, contradictory claims, uncertainty, and validity receipts. Accepted knowledge requires an acceptance record with scoped criteria; model confidence is not acceptance. Summary replacement appends a revision and supersession relation. Rehydration first checks visibility, then resolves exact historical objects; unavailable evidence yields an explicit availability status. Summary chains have depth and retained-byte accounting.

## Failure fixtures and acceptance work

Create contradictory observations and summarize twice. The second summary must retain disagreement references and access restrictions. Delete only a permitted cache and rehydrate from durable sources. If policy permits source deletion, the inspector reports reduced reproducibility rather than laundering the summary into independent evidence.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

