# IDN-03 Implement typed correspondence edges.

Status: researched design proposal; implementation and acceptance remain open. Part of [IDN dossier](../03-identity-correspondence.md). [All tasks](../task-index.md).

## Original obligation

Represent source/tokens/macros/syntax/bindings/lowered forms/IR/runtime and document relationships with exact endpoints.

**Original acceptance:** Many-to-many and missing mappings are explicit and reverse edits fail when no justified source mapping exists.

## Separate research pass

Search query issued for this task: `Combinators for bidirectional tree transformations lenses Foster 2007 paper`.

Research basis: [P10 A Theory of Name Resolution](../reading-ledger.md#p10); [P11 Combinators for Bi-Directional Tree Transformations](../reading-ledger.md#p11); [P14 Provenance Semirings](../reading-ledger.md#p14). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Represent correspondence as typed, directional, qualified edges with explicit cardinality and evidence. Navigation and justified reverse editing are separate capabilities.

## Concrete mechanism

Edges carry endpoint representation IDs, relation kind, configuration condition, producer version, mapping domain, exact/approximate/ambiguous status, and evidence. Macro spelling-to-expansion may be one-to-many; optimization can merge or remove IR instructions; runtime observations attach to build identity. A source edit through a view requires a registered reverse-edit operation with preconditions and retained complements, not merely an edge that permits navigation.

## Failure fixtures and acceptance work

Exercise token pasting, repeated macro expansion, inlining, dead-code elimination, generated wrappers, and a documentation fence. Missing mappings remain first-class. A request to edit optimized IR without a sound source operation yields an unsupported or ambiguous outcome.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

