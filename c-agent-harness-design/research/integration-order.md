# Integration order and remaining proof obligations

This is a proposed dependency order for implementing the researched contracts. It does not reduce the full AST, language, browser, isolation, or recovery scope. All original implementation tasks remain open. The [77 task notes](task-index.md) retain their original IDs and acceptance criteria.

## First vertical slice

Build one local authoritative workspace with immutable object blobs, typed IDs, head generations, operation outcomes, and a single publication coordinator. Implement an export-membership query over a deliberately small fixture provider, then two actors that both observe an absent name and propose insertion. Add stop, revocation, provider-version change, duplicate delivery, and a crash after commit before acknowledgement. The fixture provider is a protocol test backend, never advertised as full language support.

Deliverable: C components whose recorded schedules refine the commit model, with actual database/object-store durability qualification and a concrete explanation of every rejected proposal. This establishes the contract backbone on which rich providers can rely.

## Dependency waves

| Wave | Work | Required gate before dependent work claims correctness |
|---|---|---|
| A | IDN-01/05, MEM-01/02/06, SPC-01/02, local object store and outcome records | Cross-host encoding, lifetime contracts, replayable event boundaries |
| B | QRY-01/02/03/07, XFM-01/07, HUM-02/03/04 | Negative-read and authority races against real persistence |
| C | CTX-01 through CTX-07, OPS-01/02/03/06 | Exact invocation reconstruction, no partial tool dispatch, late-result fencing |
| D | PLN-01 through PLN-07, XFM-02 through XFM-06 | Criterion-bound goal acceptance and bounded reconciliation |
| E | LIV-01 through LIV-07, QRY-04/05/06, MEM-03/04/05/07 | Resource conservation, saturation progress/failure, complete physical-model benchmarks |
| F | IDN-02/03/04/06/07 and complete provider adapters | Full native representation/field coverage, mapping and semantic operation fixtures |
| G | OPS-04/05/07, browser and isolation adapters | Explicit supported-capability parity and descendant/effect lifecycle qualification |
| H | UPG-01 through UPG-07, HUM-05/07 | Independent bootstrap and clean-host restore with no grant resurrection |
| I | HUM-01/06, SPC-03 through SPC-07 and integrated cross-wave tests | Reviewable decisions and evidence-bounded product/demo claims |

These waves overlap where useful. Trust labels, control reserves, restore constraints, and observability must shape early interfaces even when their full implementations mature later. Waiting until the final wave to design them would recreate the component-contract gaps.

## Decisions now proposed

- One local serialized publication authority with concurrent immutable preparation and validation.
- Conservative scope-generation receipts as the first correct implementation of negative dependencies.
- Full native language payloads plus typed cross-representation edges; no reduced universal AST as the source of truth.
- Structural obligation preservation outside lossy context summaries.
- Separate attempt eligibility, operation outcome, external-effect settlement, and billing knowledge.
- Owner-thread mutation and retained immutable snapshots before optional lock-free optimization.
- Checkpoint/restart at actor safe points before arbitrary in-process C patching.
- Independent recovery tools and verified backup closure in another failure domain.

## Open research and engineering spikes

| Question | Competing approaches / cost | Concrete resolution experiment |
|---|---|---|
| Predicate granularity | Namespace generation is simpler but overinvalidates; finer ranges need complete mutation coverage | Trace invalidation fanout and conflict rate on real multi-agent edit histories |
| Query recursion | Finite monotone domain, widening, stratification, or unsupported semantics | Provider-specific soundness argument and small exhaustive reference evaluator |
| Physical chunks | Locality versus write amplification and retained arena size | Same complete field corpus across sizes/layouts; include history and generated code |
| Coordinator scale | Simple local serial authority versus partitioned ownership | Measure short-transaction service time and accepted throughput before distribution |
| Semantic edit independence | Conservative footprint rejection versus stronger relational checks | Capture/ABI/ownership corpus with false-conflict and missed-conflict measurements |
| Context quality | Packing/compression/paging under model-specific behavior | Position permutation, obligation recall, contradictory evidence, and compaction-depth tests |
| Provider hermeticity | Instrumented reads versus conservative input-closure capture | Hidden environment/include/generated-input mutation tests |
| Historical decoders | Retain executable readers versus archival-only interpretation | Security policy, schema migration, and restore drills with unavailable readers |
| Remote effects | Idempotency/status lookup versus operator reconciliation | Per-provider loss-before/after-ack tests and documented retention windows |
| Browser persistence | Browser-only semantics versus remote authoritative broker | Qualification of durability, process capability, offline behavior, and recovery limits |
| Liveness proof | Phase reservations and interruptibility assumptions | Combined wait graph, bounded models, real saturation tests, and assumption-failure reporting |
| Full semantic merge | Supported formal fragments versus tests/review | Explicit observation model and unknown outcomes for uncovered semantics |

The literature supplies useful mechanisms and failure models, not a ready-made proof for their composition. The integration gates are what turn those mechanisms into a harness contract. No numerical footprint, concurrency, build-speed, or recovery target is reported as achieved in this research package.
