# CTX-07 Add context inspection and parity fixtures.

Status: researched design proposal; implementation and acceptance remain open. Part of [CTX dossier](../01-context-assembly.md). [All tasks](../task-index.md).

## Original obligation

Expose selected items, source paths, omissions and policies on native/browser inspectors with visibility checks.

**Original acceptance:** A useful task can be explained from exact context provenance on both hosts, including redacted and unavailable inputs.

## Separate research pass

Search query issued for this task: `Model Cards for Model Reporting paper evaluation documentation limitations`.

Research basis: [P02 Lost in the Middle: How Language Models Use Long Contexts](../reading-ledger.md#p02); [P14 Provenance Semirings](../reading-ledger.md#p14); [P28 FoundationDB: A Distributed Unbundled Transactional Key Value Store](../reading-ledger.md#p28). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Expose the same manifest semantics in native and browser inspectors, with authorization applied to every expansion, not just to the parent page.

## Concrete mechanism

The inspector displays request order, required obligations, selected nodes, omission reasons, source/summary chains, stale dependencies, and application-visible transport status. Redacted items have opaque placeholders; counts and filenames may themselves be restricted. Export is a new disclosure operation with its own policy check. Show tokenizer estimates and provider-reported usage separately, including unavailable or uncertain values.

## Failure fixtures and acceptance work

Replay identical fixtures through both renderers and compare normalized item IDs, roles, and provenance. Revoke access between opening the manifest and expanding a source. The UI must fail that expansion without leaking cached details, while retaining a useful redacted explanation.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

