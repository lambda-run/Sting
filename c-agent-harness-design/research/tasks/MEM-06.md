# MEM-06 Define portable durable encoding.

Status: researched design proposal; implementation and acceptance remain open. Part of [MEM dossier](../07-c-ownership-storage.md). [All tasks](../task-index.md).

## Original obligation

Encode values, versions and references without raw pointers, padding or platform assumptions.

**Original acceptance:** Supported native/browser checkpoints decode consistently and reject incompatible schemas.

## Separate research pass

Search query issued for this task: `Venti new approach archival data storage Quinlan Dorward 2002 paper`.

Research basis: [P20 Venti: A New Approach to Archival Storage](../reading-ledger.md#p20); [P23 Kitsune: Efficient, General-purpose Dynamic Software Updating for C](../reading-ledger.md#p23); [P24 Online, Asynchronous Schema Change in F1](../reading-ledger.md#p24). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Encode durable values independently of C struct layout, pointer width, endianness, and allocator state.

## Concrete mechanism

Use the canonical tagged encoding from IDN-05 with schema/version headers, bounded lengths, content digests, stable references, and explicit optional fields. Decoder capabilities declare required and optional fields; unknown required features fail before activation. Actor frames store continuation tags and data, not stack bytes or function pointers. Browser and native adapters may have different materialization layouts but decode the same logical object.

## Failure fixtures and acceptance work

Cross-decode golden fixtures for 32/64-bit assumptions, alignment, integer overflow, and unknown variants. Corrupt offsets and lengths before allocation. Check that a schema migration produces a new immutable object and leaves old bytes available under their original decoder contract.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

