# MEM-02 Implement generation-checked handles.

Status: researched design proposal; implementation and acceptance remain open. Part of [MEM dossier](../07-c-ownership-storage.md). [All tasks](../task-index.md).

## Original obligation

Separate ephemeral handles from durable references; define slot reuse, wraparound and stale access errors.

**Original acceptance:** Late callbacks cannot target a new object in a recycled slot.

## Separate research pass

Search query issued for this task: `CETS compiler enforced temporal safety C 2010 paper`.

Research basis: [P18 CETS: Compiler-Enforced Temporal Safety for C](../reading-ledger.md#p18); [P21 Implementing Linearizability at Large Scale and Low Latency](../reading-ledger.md#p21). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Use typed process-local handles with slot and generation, fenced additionally by owning runtime/worker incarnation at asynchronous boundaries.

## Concrete mechanism

Lookup validates domain/kind, slot bounds, generation, owner, and liveness before exposing data. Reuse increments a wide generation; on wraparound retire the slot permanently or fail explicitly rather than wrap silently. Durable references use stable IDs and revisions, never these handles. Handle validation and acquiring a retained reference must be atomic with respect to destruction under the owning lock/executor.

## Failure fixtures and acceptance work

Recycle a slot and deliver a callback carrying its old handle. It receives stale-handle status and cannot observe the new object. Test concurrent lookup/destruction, forged kind tags, maximum generation, and restored frames. These checks do not protect arbitrary unchecked C pointer dereferences.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

