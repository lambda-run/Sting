# IDN-07 Validate cross-language and embedded mappings.

Status: researched design proposal; implementation and acceptance remain open. Part of [IDN dossier](../03-identity-correspondence.md). [All tasks](../task-index.md).

## Original obligation

Add explicit adapters for generated code, fences, FFI/schema boundaries and virtual files.

**Original acceptance:** Delimiter changes and generated wrappers invalidate stale maps; spelling similarity alone never creates a verified edge.

## Separate research pass

Search query issued for this task: `MLIR Scaling Compiler Infrastructure for Domain Specific Computation paper 2021`.

Research basis: [P10 A Theory of Name Resolution](../reading-ledger.md#p10); [P11 Combinators for Bi-Directional Tree Transformations](../reading-ledger.md#p11); [P31 Finding and Understanding Bugs in C Compilers](../reading-ledger.md#p31). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Keep cross-language adapters explicit and complete within their declared coverage. A shared graph does not replace each language's full native representation.

## Concrete mechanism

An embedded region stores host delimiters, byte/character coordinate maps, indentation/escape rules, language choice, provider revision, and generated-prefix/suffix spans. FFI edges cite schema, ABI, linkage, and build evidence. Generated files record generator and input closure; regeneration is a new interpretation. A language capability ledger identifies every retained native field, editable field, mapping limitation, and unsupported operation without reducing the original language scope.

## Failure fixtures and acceptance work

Change a Markdown fence delimiter, template escape, generated prelude, and foreign ABI. Revalidate source maps and invalidate affected edits. Preserve Babel-like detailed payloads behind C-facing ports rather than claiming a reduced common tree captures the language completely.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

