# XFM-02 Define composition and commutativity laws.

Status: researched design proposal; implementation and acceptance remain open. Part of [XFM dossier](../04-transformations.md). [All tasks](../task-index.md).

## Original obligation

Specify target rebinding, list position semantics, parent deletion, copy identity and conditions for independent execution.

**Original acceptance:** Move/rename, scope/capture and disjoint-field fixtures distinguish valid composition from semantic conflict.

## Separate research pass

Search query issued for this task: `Semantic Conflict Freedom in Software Merging SafeMerge Sousa Dillig Lahiri paper`.

Research basis: [P10 A Theory of Name Resolution](../reading-ledger.md#p10); [P11 Combinators for Bi-Directional Tree Transformations](../reading-ledger.md#p11); [P12 Verifying Semantic Conflict-Freedom in Three-Way Program Merges](../reading-ledger.md#p12). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Commutativity is a qualified relation between operations, state, and interpretation. Disjoint byte ranges or field writes are insufficient.

## Concrete mechanism

For A and B, require both compositions to be defined and equivalent under a declared observation model, with preserved preconditions, identity lineage, and authority. A conservative executable sufficient rule checks write/read and write/predicate intersections plus semantic footprint closures; uncertain overlap triggers combined validation. Sequence edits use stable neighboring anchors and explicit tie policy, never mutable numeric offsets alone. Move-and-rename targets logical identity but rechecks binding in the destination scope.

## Failure fixtures and acceptance work

Enumerate both orders for rename/move, two insertions, parent deletion versus child edit, and scope capture. Compare source preservation and binding relations. A semantic checker may return unknown; unknown cannot be advertised as commutative. Observational equivalence scope must name excluded effects.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

