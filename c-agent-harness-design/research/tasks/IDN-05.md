# IDN-05 Define canonical serialization.

Status: researched design proposal; implementation and acceptance remain open. Part of [IDN dossier](../03-identity-correspondence.md). [All tasks](../task-index.md).

## Original obligation

Specify ordering, integer/string/byte encoding, absent/null fields and hash domains separately from source bytes.

**Original acceptance:** Cross-host fixtures produce stable identities while preserving exact source spelling.

## Separate research pass

Search query issued for this task: `Merkle DAG canonical serialization content addressed storage paper Venti archival storage`.

Research basis: [P20 Venti: A New Approach to Archival Storage](../reading-ledger.md#p20); [P21 Implementing Linearizability at Large Scale and Low Latency](../reading-ledger.md#p21). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Define a canonical value encoding separately from exact source bytes and wire rendering. Hashes include domain and encoding version.

## Concrete mechanism

Specify length-delimited byte strings; UTF-8 text validation without implicit Unicode normalization; fixed unsigned integer byte order; tagged unions; distinct absent/null/empty values; canonical map-key ordering; ordered sequences; and explicit duplicate-key rejection. Source text retains original encoding bytes and line endings as a blob. Floating values, when needed, use a defined bit-preserving encoding with NaN policy rather than platform formatting. Decoders enforce depth/length quotas before allocation.

## Failure fixtures and acceptance work

Publish golden byte vectors for native and browser builds, including zero lengths, invalid UTF-8, large integers, null versus absent, and canonical map order. Domain separation must prevent identical payload bytes from becoming interchangeable IDs across object classes. Digest algorithm migration preserves old identifiers.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

