# XFM-03 Define structural inversion.

Status: researched design proposal; implementation and acceptance remain open. Part of [XFM dossier](../04-transformations.md). [All tasks](../task-index.md).

## Original obligation

Retain preimages and lineage; model undo as a new authorized proposal with intervening-change checks.

**Original acceptance:** Undo restores intended structure where valid and returns conflicts rather than overwriting unrelated newer work.

## Separate research pass

Search query issued for this task: `Combinators bidirectional tree transformations get put lens laws paper`.

Research basis: [P11 Combinators for Bi-Directional Tree Transformations](../reading-ledger.md#p11); [P21 Implementing Linearizability at Large Scale and Low Latency](../reading-ledger.md#p21). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Undo is a new authorized transformation using retained preimages, not a head rewind that erases intervening work.

## Concrete mechanism

Record preimage fields, original parents/order anchors, deleted subtrees, correspondence changes, and the operation's postimage expectations. An inverse proposal restores those fields only when its assumptions still hold; otherwise it produces a conflict requiring a selective inverse or reconciliation. Structural inversion does not reverse external tool effects, elapsed time, model billing, or changes outside the managed graph. Retention expiry can make exact inversion unavailable.

## Failure fixtures and acceptance work

Rename then edit the body, and verify that undoing the rename preserves the body edit. Move then delete the destination and require a conflict. Test missing preimages, revoked authority, and external effects; report an explicit compensating operation separately from structural restoration.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

