# Research by individual todo

All 77 audit tasks received separate search queries and individual design notes. The original 222 implementation tasks are preserved in the [source backlog](../sources/original-backlog.md), but this research pass specifically addresses the eleven gaps and their 77 tasks. Research readiness is not implementation completion.

Each note preserves the original obligation and acceptance condition, identifies primary-paper foundations, and gives a concrete mechanism plus failure fixtures. See the [reading ledger](reading-ledger.md) for exact inspected sections and limits, and [search log](task-search-log.json) for the per-task queries.

## CTX Revisioned context assembly

[Integration dossier](01-context-assembly.md).

| Task | Research note | Paper foundations | Implementation |
|---|---|---|---|
| CTX-01 | [Specify the context manifest.](tasks/CTX-01.md) | P01, P02, P26 | Open |
| CTX-02 | [Implement typed context items.](tasks/CTX-02.md) | P04, P14 | Open |
| CTX-03 | [Implement budgeted assembly.](tasks/CTX-03.md) | P01, P02, P03 | Open |
| CTX-04 | [Version memory and summaries.](tasks/CTX-04.md) | P01, P14 | Open |
| CTX-05 | [Enforce compaction invariants.](tasks/CTX-05.md) | P03, P04 | Open |
| CTX-06 | [Handle invalidation during invocation.](tasks/CTX-06.md) | P05, P06, P07 | Open |
| CTX-07 | [Add context inspection and parity fixtures.](tasks/CTX-07.md) | P02, P14, P28 | Open |

## QRY Incremental semantic queries

[Integration dossier](02-semantic-queries.md).

| Task | Research note | Paper foundations | Implementation |
|---|---|---|---|
| QRY-01 | [Specify query identities and result states.](tasks/QRY-01.md) | P05, P06, P08 | Open |
| QRY-02 | [Capture dynamic dependency receipts.](tasks/QRY-02.md) | P05, P06, P14 | Open |
| QRY-03 | [Implement predicate and membership receipts.](tasks/QRY-03.md) | P07, P08 | Open |
| QRY-04 | [Implement correct incremental reuse.](tasks/QRY-04.md) | P05, P06, P07 | Open |
| QRY-05 | [Define recursive analysis behavior.](tasks/QRY-05.md) | P08, P10 | Open |
| QRY-06 | [Implement bounded concurrent queries.](tasks/QRY-06.md) | P15, P17, P22 | Open |
| QRY-07 | [Integrate query receipts with commits and context.](tasks/QRY-07.md) | P07, P21, P26 | Open |

## IDN Identity and correspondence

[Integration dossier](03-identity-correspondence.md).

| Task | Research note | Paper foundations | Implementation |
|---|---|---|---|
| IDN-01 | [Specify identity domains.](tasks/IDN-01.md) | P09, P18, P20 | Open |
| IDN-02 | [Specify move copy split and merge lineage.](tasks/IDN-02.md) | P09, P10 | Open |
| IDN-03 | [Implement typed correspondence edges.](tasks/IDN-03.md) | P10, P11, P14 | Open |
| IDN-04 | [Bind identity to configuration.](tasks/IDN-04.md) | P06, P10 | Open |
| IDN-05 | [Define canonical serialization.](tasks/IDN-05.md) | P20, P21 | Open |
| IDN-06 | [Implement provider and schema lineage migration.](tasks/IDN-06.md) | P09, P23, P24 | Open |
| IDN-07 | [Validate cross-language and embedded mappings.](tasks/IDN-07.md) | P10, P11, P31 | Open |

## XFM Transformation composition

[Integration dossier](04-transformations.md).

| Task | Research note | Paper foundations | Implementation |
|---|---|---|---|
| XFM-01 | [Specify transformation records.](tasks/XFM-01.md) | P06, P11, P12 | Open |
| XFM-02 | [Define composition and commutativity laws.](tasks/XFM-02.md) | P10, P11, P12 | Open |
| XFM-03 | [Define structural inversion.](tasks/XFM-03.md) | P11, P21 | Open |
| XFM-04 | [Implement combined-candidate validation.](tasks/XFM-04.md) | P10, P12, P31 | Open |
| XFM-05 | [Persist reconciliation protocols.](tasks/XFM-05.md) | P12, P14, P26 | Open |
| XFM-06 | [Bound contention and escalation.](tasks/XFM-06.md) | P15, P22, P26 | Open |
| XFM-07 | [Test publication races and authority changes.](tasks/XFM-07.md) | P07, P21, P26 | Open |

## PLN Executable planning

[Integration dossier](05-executable-planning.md).

| Task | Research note | Paper foundations | Implementation |
|---|---|---|---|
| PLN-01 | [Specify goal task plan attempt and acceptance types.](tasks/PLN-01.md) | P13, P14 | Open |
| PLN-02 | [Define alternatives branches and joins.](tasks/PLN-02.md) | P13, P21, P22 | Open |
| PLN-03 | [Define resource and budget inheritance.](tasks/PLN-03.md) | P15, P16, P25 | Open |
| PLN-04 | [Implement replanning semantics.](tasks/PLN-04.md) | P06, P13, P22 | Open |
| PLN-05 | [Specify evidence reuse decisions.](tasks/PLN-05.md) | P06, P14 | Open |
| PLN-06 | [Implement completion and documentation gates.](tasks/PLN-06.md) | P13, P14, P26 | Open |
| PLN-07 | [Validate historical and current status projections.](tasks/PLN-07.md) | P14, P26 | Open |

## LIV Progress and resources

[Integration dossier](06-progress-resources.md).

| Task | Research note | Paper foundations | Implementation |
|---|---|---|---|
| LIV-01 | [Build the resource and wait model.](tasks/LIV-01.md) | P15, P16, P22 | Open |
| LIV-02 | [Specify admission and acquisition rules.](tasks/LIV-02.md) | P15, P16 | Open |
| LIV-03 | [Reserve control and recovery capacity.](tasks/LIV-03.md) | P16, P22, P28 | Open |
| LIV-04 | [Implement fair work accounting.](tasks/LIV-04.md) | P15, P16, P30 | Open |
| LIV-05 | [Reclaim abandoned ownership.](tasks/LIV-05.md) | P18, P21, P22 | Open |
| LIV-06 | [Bound restart and conflict loops.](tasks/LIV-06.md) | P13, P15, P22 | Open |
| LIV-07 | [Explore combined saturation scenarios.](tasks/LIV-07.md) | P22, P27, P28 | Open |

## MEM C ownership and physical storage

[Integration dossier](07-c-ownership-storage.md).

| Task | Research note | Paper foundations | Implementation |
|---|---|---|---|
| MEM-01 | [Specify ownership by API and object class.](tasks/MEM-01.md) | P17, P18, P22 | Open |
| MEM-02 | [Implement generation-checked handles.](tasks/MEM-02.md) | P18, P21 | Open |
| MEM-03 | [Prototype compact source and tree storage.](tasks/MEM-03.md) | P19, P20 | Open |
| MEM-04 | [Select concurrency and reclamation mechanisms.](tasks/MEM-04.md) | P17, P18 | Open |
| MEM-05 | [Implement pin and retention accounting.](tasks/MEM-05.md) | P16, P19, P20 | Open |
| MEM-06 | [Define portable durable encoding.](tasks/MEM-06.md) | P20, P23, P24 | Open |
| MEM-07 | [Validate memory failure behavior.](tasks/MEM-07.md) | P18, P22, P29 | Open |

## OPS Model and tool lifecycles

[Integration dossier](08-operation-lifecycles.md).

| Task | Research note | Paper foundations | Implementation |
|---|---|---|---|
| OPS-01 | [Specify operation state machines.](tasks/OPS-01.md) | P21, P22, P26 | Open |
| OPS-02 | [Validate streamed model requests.](tasks/OPS-02.md) | P04, P21, P22 | Open |
| OPS-03 | [Implement retry and reconciliation policy.](tasks/OPS-03.md) | P21, P26 | Open |
| OPS-04 | [Define PTY and subprocess sessions.](tasks/OPS-04.md) | P16, P22 | Open |
| OPS-05 | [Manage background services and artifacts.](tasks/OPS-05.md) | P16, P20, P22 | Open |
| OPS-06 | [Fence late replies and restored operations.](tasks/OPS-06.md) | P18, P21, P22 | Open |
| OPS-07 | [Extend controlled backends and parity tests.](tasks/OPS-07.md) | P22, P27, P28 | Open |

## UPG Upgrades and disaster restore

[Integration dossier](09-upgrades-restore.md).

| Task | Research note | Paper foundations | Implementation |
|---|---|---|---|
| UPG-01 | [Specify compatible version-set manifests.](tasks/UPG-01.md) | P23, P24 | Open |
| UPG-02 | [Define durable activation points.](tasks/UPG-02.md) | P21, P23, P29 | Open |
| UPG-03 | [Implement coexistence and fencing rules.](tasks/UPG-03.md) | P18, P23, P24 | Open |
| UPG-04 | [Preserve migrations and historical decoders.](tasks/UPG-04.md) | P09, P23, P24 | Open |
| UPG-05 | [Build an independent bootstrap path.](tasks/UPG-05.md) | P20, P23, P29 | Open |
| UPG-06 | [Specify and implement backup closure.](tasks/UPG-06.md) | P20, P29 | Open |
| UPG-07 | [Test clean-host disaster restore.](tasks/UPG-07.md) | P20, P22, P29 | Open |

## HUM Trust and human control

[Integration dossier](10-trust-human-control.md).

| Task | Research note | Paper foundations | Implementation |
|---|---|---|---|
| HUM-01 | [Define authority provenance labels.](tasks/HUM-01.md) | P04, P14, P25 | Open |
| HUM-02 | [Specify policy promotion operations.](tasks/HUM-02.md) | P04, P25, P26 | Open |
| HUM-03 | [Define operator command schemas.](tasks/HUM-03.md) | P22, P25, P26 | Open |
| HUM-04 | [Resolve operator and commit races.](tasks/HUM-04.md) | P21, P22, P26 | Open |
| HUM-05 | [Implement independent emergency control.](tasks/HUM-05.md) | P16, P22, P23 | Open |
| HUM-06 | [Build reviewable decision views.](tasks/HUM-06.md) | P12, P14, P26 | Open |
| HUM-07 | [Validate confidentiality across retrieval and restore.](tasks/HUM-07.md) | P04, P14, P25 | Open |

## SPC Executable specifications

[Integration dossier](11-executable-specifications.md).

| Task | Research note | Paper foundations | Implementation |
|---|---|---|---|
| SPC-01 | [Write the shared invariant catalog.](tasks/SPC-01.md) | P26, P27, P28 | Open |
| SPC-02 | [Build a deterministic schedule harness.](tasks/SPC-02.md) | P27, P28 | Open |
| SPC-03 | [Explore bounded protocol states.](tasks/SPC-03.md) | P26, P27 | Open |
| SPC-04 | [Create a durable-boundary fault matrix.](tasks/SPC-04.md) | P21, P29 | Open |
| SPC-05 | [Generate language coverage fixtures.](tasks/SPC-05.md) | P10, P11, P31 | Open |
| SPC-06 | [Test the audit scenarios end to end.](tasks/SPC-06.md) | P07, P22, P28 | Open |
| SPC-07 | [Bind benchmark and demo claims to evidence.](tasks/SPC-07.md) | P16, P30 | Open |


