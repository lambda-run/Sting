# MEM-03 Prototype compact source and tree storage.

Status: researched design proposal; implementation and acceptance remain open. Part of [MEM dossier](../07-c-ownership-storage.md). [All tasks](../task-index.md).

## Original obligation

Compare arenas, chunks, packed nodes, interning and copy-on-write while preserving all required fields.

**Original acceptance:** Measure allocation overhead, locality, retained bytes and source-to-tree expansion on complete fixtures.

## Separate research pass

Search query issued for this task: `RRB Trees Efficient Immutable Vectors Bagwell Rompf 2011 paper`.

Research basis: [P19 RRB-Trees: Efficient Immutable Vectors](../reading-ledger.md#p19); [P20 Venti: A New Approach to Archival Storage](../reading-ledger.md#p20). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Prototype packed immutable chunks with logical field addressing, rather than allocating every semantic atom independently.

## Concrete mechanism

Store node records in typed arrays or compact arenas; use offsets for strings, tokens, trivia, field tables, and child vectors. A field selector resolves through schema metadata into a chunk, so logical granularity need not equal allocation granularity. Copy-on-write replaces changed chunks and path nodes; native provider payloads remain available for complete fidelity. Compare candidate chunk sizes and persistent sequence structures on full source, macro, documentation, and history workloads.

## Failure fixtures and acceptance work

Measure bytes per source byte, allocations, cache locality, parse/query latency, one-field edit write amplification, and retained history after long edit sequences. Include huge nodes and mixed encodings. Do not select one layout from synthetic tiny ASTs or drop rare fields to improve the benchmark.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

