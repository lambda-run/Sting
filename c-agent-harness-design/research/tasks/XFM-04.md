# XFM-04 Implement combined-candidate validation.

Status: researched design proposal; implementation and acceptance remain open. Part of [XFM dossier](../04-transformations.md). [All tasks](../task-index.md).

## Original obligation

Reparse and validate syntax, source preservation, binding, contracts, builds and documentation on the merged snapshot.

**Original acceptance:** Two individually valid candidates that violate a combined ownership or ABI contract cannot publish unchecked.

## Separate research pass

Search query issued for this task: `Semantic Conflict Freedom in Software Merging verification product programs paper`.

Research basis: [P10 A Theory of Name Resolution](../reading-ledger.md#p10); [P12 Verifying Semantic Conflict-Freedom in Three-Way Program Merges](../reading-ledger.md#p12); [P31 Finding and Understanding Bugs in C Compilers](../reading-ledger.md#p31). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Validate the combined candidate, not just each proposal independently. Checks are versioned evidence with a declared assurance level.

## Concrete mechanism

Construct a candidate root and run syntax/source round-trip checks, name-resolution preservation or intended changes, type/ownership/ABI checks, builds, tests, documentation gates, and any supported relational verification. Bind every result to the candidate and configuration matrix. The commit coordinator only verifies evidence freshness; expensive checks run outside its lane. A rebased candidate requires new checks unless explicit dependency-based reuse is justified.

## Failure fixtures and acceptance work

Combine individually valid edits that capture a name, break ownership, or change a public ABI without docs. Publication must reject missing required evidence. Distinguish static proof within a supported fragment, test evidence, heuristic analysis, and unknown; no passing test suite becomes a universal semantic guarantee.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

