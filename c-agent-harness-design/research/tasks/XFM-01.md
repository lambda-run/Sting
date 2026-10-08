# XFM-01 Specify transformation records.

Status: researched design proposal; implementation and acceptance remain open. Part of [XFM dossier](../04-transformations.md). [All tasks](../task-index.md).

## Original obligation

Define recipe revisions, targets, preconditions, observed reads, writes, intended effects, invalidation and required evidence.

**Original acceptance:** Every accepted edit is explainable as a typed operation against exact inputs.

## Separate research pass

Search query issued for this task: `A Framework for the Definition of Safe Refactorings paper name binding`.

Research basis: [P06 Build Systems à la Carte](../reading-ledger.md#p06); [P11 Combinators for Bi-Directional Tree Transformations](../reading-ledger.md#p11); [P12 Verifying Semantic Conflict-Freedom in Three-Way Program Merges](../reading-ledger.md#p12). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Represent a transformation as a versioned partial operation against an exact base, with declared intent and independently captured reads.

## Concrete mechanism

The record contains recipe digest, typed target IDs, expected fields, predicate receipts, actual read trace, proposed writes, ordering anchors, intended semantic effects, invalidated analyses, preimages, authority scope, and required checks. A recipe's claimed read set is only a planning hint; trusted execution supplies the validation set. Unrestricted tool edits are imported as candidate bytes plus a conservative whole-scope dependency, then parsed and attributed.

## Failure fixtures and acceptance work

Reject an operation with missing preconditions, mismatched source schema, or untracked generated input. Explain an accepted edit from stored records alone. A transformation that cannot identify its semantic effect may still be proposed, but must not be classified as a proven safe refactoring.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

