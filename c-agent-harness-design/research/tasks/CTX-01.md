# CTX-01 Specify the context manifest.

Status: researched design proposal; implementation and acceptance remain open. Part of [CTX dossier](../01-context-assembly.md). [All tasks](../task-index.md).

## Original obligation

Define exact instruction roles, source revisions, task/plan inputs, tool schemas, ordering, rendering, omissions and model settings for each invocation.

**Original acceptance:** A stored manifest reconstructs the actual serialized request without consulting mutable current heads.

## Separate research pass

Search query issued for this task: `MemGPT paper memory tiers event queue main context external context`.

Research basis: [P01 MemGPT: Towards LLMs as Operating Systems](../reading-ledger.md#p01); [P02 Lost in the Middle: How Language Models Use Long Contexts](../reading-ledger.md#p02); [P26 Linearizability: A Correctness Condition for Concurrent Objects](../reading-ledger.md#p26). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Freeze the invocation as an immutable manifest and a content-addressed serialized request, with a separate transport receipt. The manifest is an input artifact, not a promise that the provider exposed its entire internal prompt.

## Concrete mechanism

Record role boundaries, item ordering, task and plan revisions, tool-schema digest, model identifier, adapter/renderer/tokenizer versions, settings, input attachments, retrieval receipts, omissions, and requested output budget. Store request bytes before dispatch. Credentials stay outside the request artifact; any credential-dependent routing is represented by a nonsecret identity. If a retention policy redacts payloads, mark exact replay unavailable instead of reconstructing from current heads.

## Failure fixtures and acceptance work

Change the task head, tool schema, tokenizer, and document after dispatch; reconstruct identical application request bytes from the old manifest. Distinguish application request replay from deterministic model-output replay. Hash canonical metadata separately from raw HTTP encoding.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

