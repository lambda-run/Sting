# IDN-04 Bind identity to configuration.

Status: researched design proposal; implementation and acceptance remain open. Part of [IDN dossier](../03-identity-correspondence.md). [All tasks](../task-index.md).

## Original obligation

Include target, defines, include paths, dialect, extensions and provider versions in semantic interpretation.

**Original acceptance:** One header analyzed under two configurations yields distinct valid views and receipts.

## Separate research pass

Search query issued for this task: `A Theory of Name Resolution scope graphs Neron Tolmach Visser Wachsmuth paper`.

Research basis: [P06 Build Systems à la Carte](../reading-ledger.md#p06); [P10 A Theory of Name Resolution](../reading-ledger.md#p10). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Treat semantic interpretation as a complete versioned input closure, not a language name or compiler version string.

## Concrete mechanism

The configuration digest covers target triple/ABI, dialect, flags, defines, include search order, environment inputs actually admitted by the provider, package/module resolution, extension set, generated files, and parser/compiler binary digests. Record discovered dependencies during execution. Source occurrence identity can be shared across configurations while declarations, bindings, types, and IR views remain qualified. Unknown environment inputs make the provider nonhermetic and require explicit observation receipts.

## Failure fixtures and acceptance work

Parse the same header under two macro sets and targets, with different include shadowing. Queries and transformations must not reuse a binding or layout from the wrong view. Changing an unused option may conservatively invalidate; a future equivalence rule must itself be versioned and tested.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

