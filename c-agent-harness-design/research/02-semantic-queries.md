# Incremental semantic queries and negative dependencies

Research basis: P05–P08, P10, and P14 in the [reading ledger](reading-ledger.md). Tasks: [QRY-01](tasks/QRY-01.md), [QRY-02](tasks/QRY-02.md), [QRY-03](tasks/QRY-03.md), [QRY-04](tasks/QRY-04.md), [QRY-05](tasks/QRY-05.md), [QRY-06](tasks/QRY-06.md), [QRY-07](tasks/QRY-07.md).

## Query algebra and result semantics

Define a versioned operation registry: each query names its parameter/result schema, interpretation requirements, purity class, completeness definition, dependency capture method, and allowed recursion. Deterministic semantic queries are cacheable computations. Model assessments and external observations are recorded inputs with validity policies, not secretly pure query functions.

```text
SemanticKey = H(query_definition, parameters, interpretation, visibility)
ExecutionKey = H(SemanticKey, snapshot_root)
Result = {state, payload, completeness, receipt, diagnostics}
state = computing | complete | incomplete | unknown | failed | cancelled
```

A complete boolean result may be false. A complete enumeration may be empty. Unknown and incomplete are distinct from those values and from execution failure. Incomplete positive results may be useful for navigation; they cannot justify exhaustive statements. A complete result is scoped: no callers within a declared configuration and indexed workspace is not no callers in every plugin, generated module, or runtime environment.

## Trusted receipts

Provider read ports record field versions, source blobs, configuration values, generated input closures, subqueries, and searched collections. The result and its sealed trace publish atomically. Raw filesystem or environment access by an opaque provider requires a conservative declared closure and isolation; an agent-authored list of read nodes is not a trustworthy receipt.

The initial predicate scheme increments a generation for each conservatively chosen scope. For export lookup, the scope includes namespace, interpretation, membership, and visibility semantics. Insertion, removal, rename, reexport changes, completeness changes, or relevant policy changes invalidate its generation. A fine-grained predicate index can reduce false conflicts later, but must cover every write that could change the answer.

```text
A: query export(scope=S, name=foo) -> empty, complete, generation=7
B: query export(scope=S, name=foo) -> empty, complete, generation=7
A: publish insert foo; validate 7; commit scope generation=8
B: publish insert foo; expected 7 != current 8; reject/re-evaluate
```

This conflict exists even though neither query returned a node. The same contract covers directory listing, wildcard imports, glob expansion, absent Markdown anchors, and a child-list insertion location.

## Invalidation and reuse

Maintain reverse dependency indexes, but regard them as accelerators; correctness comes from validation against authoritative versions. Dirty means potentially stale. On demand, a query revalidates or recomputes. An equal result after changed inputs may share bytes while receiving new provenance. Missing reverse-index events must not let a stale receipt pass commit validation.

Query definition, provider, schema, target, environment, and visibility are part of interpretation. Permission changes are not just cache eviction concerns: disclosure must be rechecked at materialization and export. Historical caches can remain retained but inaccessible.

Recursive analyses declare an SCC engine and mathematical domain. Monotone finite-height analyses can converge by iteration; widening-based analyses must state approximation direction and stopping criteria. Nonmonotone cycles need separate semantics or rejection. Iteration limits return incomplete/unknown. No worker recursively blocks while holding the sole resource needed by its dependency.

## Concurrency and consumers

A shared job owns its snapshot and working budget; subscribers own independent delivery rights. Cancelling one subscriber cannot destroy another's result. A worker incarnation fences late replies. Pagination cursors bind result revision, sort order, and visibility and have explicit expiration.

Context assembly, transformation validation, and evidence adoption consume one receipt format. Each declares required completeness. Expensive re-evaluation occurs outside the commit coordinator; only a sealed fresh receipt enters the short publication transaction.

## Cost and proof boundary

Conservative scope generations trade unnecessary retries for simpler correctness. Measure invalidation fanout, receipt size, trace capture overhead, cold evaluation, warm reuse, and commit validation separately. This design is neither a new SSI implementation nor a claim about the chosen database's current isolation level. Its correctness depends on complete mutation coverage and trusted read capture, which must be qualified against each language provider and managed-filesystem adapter.

