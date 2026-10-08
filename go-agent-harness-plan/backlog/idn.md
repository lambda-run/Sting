# Identity and cross-representation correspondence

7 Go counterparts; all implementation work remains open.

## Workstream contract

Go pointers, compiler object identities and parser positions are ephemeral. Preserve distinct domains for source occurrences, declarations, semantic entities, expansions and IR. Correspondence may be conditional, ambiguous or many-to-many. Content deduplication is independent from logical identity and authorization.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-IDN-01

**Specify identity domains.**

Status: **open**. Route: Custom domain-tagged identities and typed lineage graph.

C trace: `IDN-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Separate logical objects, occurrences, symbols, revisions, heads, attempts, providers and evidence; define typed encoding domains. **Acceptance evidence:** Identical copied declarations remain distinguishable and head rewinds cannot hide generation changes.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Create domain-specific Go ID types and constructors with schema/hash tags.
- [ ] Reject accidental interchange between source node, symbol, operation and revision identities.

Acceptance evidence to produce:

- [ ] Equal numeric/payload values in different identity domains never alias.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-IDN-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G08](../research/package-catalog.md), [G10](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md), [G19](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P09, P18, P20 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [IDN-01](../../c-agent-harness-design/research/tasks/IDN-01.md).

## GO-IDN-02

**Specify move copy split and merge lineage.**

Status: **open**. Route: Custom domain-tagged identities and typed lineage graph.

C trace: `IDN-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Define operation-driven identity preservation, new occurrences and ambiguous matching behavior. **Acceptance evidence:** Fixtures retain intended lineage without inferring identity solely from names or nearby offsets.

Prerequisites: `GO-IDN-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define transformation-declared move, copy, split, merge and regeneration lineage records.
- [ ] Require evidence for preserved identity and retain ambiguity when matching is uncertain.

Acceptance evidence to produce:

- [ ] Copying a declaration creates a new logical entity even when bytes are identical.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-IDN-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G08](../research/package-catalog.md), [G10](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md), [G19](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P09, P10 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [IDN-02](../../c-agent-harness-design/research/tasks/IDN-02.md).

## GO-IDN-03

**Implement typed correspondence edges.**

Status: **open**. Route: Custom domain-tagged identities and typed lineage graph.

C trace: `IDN-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Represent source/tokens/macros/syntax/bindings/lowered forms/IR/runtime and document relationships with exact endpoints. **Acceptance evidence:** Many-to-many and missing mappings are explicit and reverse edits fail when no justified source mapping exists.

Prerequisites: `GO-IDN-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Implement typed correspondence edges with cardinality, configuration, evidence and uncertainty.
- [ ] Support source-to-expansion-to-IR paths without requiring a single target.

Acceptance evidence to produce:

- [ ] A macro-generated instruction can retain several origins without arbitrary selection.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-IDN-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G08](../research/package-catalog.md), [G10](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md), [G19](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P10, P11, P14 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [IDN-03](../../c-agent-harness-design/research/tasks/IDN-03.md).

## GO-IDN-04

**Bind identity to configuration.**

Status: **open**. Route: Custom domain-tagged identities and typed lineage graph.

C trace: `IDN-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Include target, defines, include paths, dialect, extensions and provider versions in semantic interpretation. **Acceptance evidence:** One header analyzed under two configurations yields distinct valid views and receipts.

Prerequisites: `GO-IDN-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Include build tags, target, module/crate graph and provider schema in semantic identity scope.
- [ ] Keep source identity stable while allowing configuration-dependent semantic entities.

Acceptance evidence to produce:

- [ ] The same source occurrence under two configurations cannot share incompatible type facts.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-IDN-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G08](../research/package-catalog.md), [G10](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md), [G19](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P06, P10 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [IDN-04](../../c-agent-harness-design/research/tasks/IDN-04.md).

## GO-IDN-05

**Define canonical serialization.**

Status: **open**. Route: Custom domain-tagged identities and typed lineage graph.

C trace: `IDN-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Specify ordering, integer/string/byte encoding, absent/null fields and hash domains separately from source bytes. **Acceptance evidence:** Cross-host fixtures produce stable identities while preserving exact source spelling.

Prerequisites: `GO-IDN-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Specify canonical encoding for IDs, lineage edges and extension fields.
- [ ] Test byte equality across C, Go and browser representations with hostile decoder cases.

Acceptance evidence to produce:

- [ ] Hashes remain stable across Go map order and transport serializer changes.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-IDN-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G08](../research/package-catalog.md), [G10](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md), [G19](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P20, P21 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [IDN-05](../../c-agent-harness-design/research/tasks/IDN-05.md).

## GO-IDN-06

**Implement provider and schema lineage migration.**

Status: **open**. Route: Custom domain-tagged identities and typed lineage graph.

C trace: `IDN-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Retain original views and decoders; produce mapped, invalidated or ambiguous identities under upgrades. **Acceptance evidence:** A schema upgrade does not silently redirect pending edits or reinterpret historical evidence.

Prerequisites: `GO-IDN-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Version provider/schema correspondence migrations with retained old decoders and source references.
- [ ] Rebuild uncertain mappings rather than assigning old IDs blindly to new parser nodes.

Acceptance evidence to produce:

- [ ] A parser upgrade cannot silently redirect a pending edit to another occurrence.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-IDN-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G08](../research/package-catalog.md), [G10](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md), [G19](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P09, P23, P24 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [IDN-06](../../c-agent-harness-design/research/tasks/IDN-06.md).

## GO-IDN-07

**Validate cross-language and embedded mappings.**

Status: **open**. Route: Custom domain-tagged identities and typed lineage graph.

C trace: `IDN-07`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Add explicit adapters for generated code, fences, FFI/schema boundaries and virtual files. **Acceptance evidence:** Delimiter changes and generated wrappers invalidate stale maps; spelling similarity alone never creates a verified edge.

Prerequisites: `GO-IDN-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Test embedded-language offsets, generated code, macros and copy/split/merge histories.
- [ ] Include Unicode encodings and source-map ambiguity.

Acceptance evidence to produce:

- [ ] Every accepted mapping states its snapshot, coordinate system and confidence/coverage.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-IDN-07`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G08](../research/package-catalog.md), [G10](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md), [G19](../research/package-catalog.md), [G47](../research/package-catalog.md).
Inherited theory: P10, P11, P31 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).
Task-specific prior research: [IDN-07](../../c-agent-harness-design/research/tasks/IDN-07.md).

