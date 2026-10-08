# SPC-05 Generate language coverage fixtures.

Status: researched design proposal; implementation and acceptance remain open. Part of [SPC dossier](../11-executable-specifications.md). [All tasks](../task-index.md).

## Original obligation

Tie tests to all selected node fields, operations, extensions and configurations in the completeness ledger.

**Original acceptance:** Missing coverage remains visible and cannot be counted as fully supported language functionality.

## Separate research pass

Search query issued for this task: `Finding and Understanding Bugs in C Compilers Csmith 2011 paper`.

Research basis: [P10 A Theory of Name Resolution](../reading-ledger.md#p10); [P11 Combinators for Bi-Directional Tree Transformations](../reading-ledger.md#p11); [P31 Finding and Understanding Bugs in C Compilers](../reading-ledger.md#p31). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Generate tests from a complete language/provider capability ledger, supplemented by differential, metamorphic, and hand-written boundary fixtures.

## Concrete mechanism

The ledger lists node variants and fields, trivia, errors, preprocessing, dialects, extensions, configurations, generated/embedded mappings, and transformation coverage. Defined-behavior C generators are useful for execution comparisons; separate fixtures cover intentionally invalid syntax and unsupported semantics without using their behavior as an oracle. Round-trip tests verify exact preserved bytes; binding tests verify semantic relationships. Full language scope remains a requirement even when implementation is staged.

## Failure fixtures and acceptance work

Measure coverage per field and operation, including rare macros, malformed Markdown, JS/TS extensions, Rust expansions, and FFI boundaries. Missing entries remain open. A compiler fuzzing subset or a common AST schema cannot be used to declare full language support.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

