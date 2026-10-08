# C and Go compiler relationships

12 Go counterparts; all implementation work remains open.

## Workstream contract

Retain the C compiler workstream and add corresponding Go analysis; changing the broker language does not remove C macros or IR requirements. Compiler configuration is part of every fact's identity. Source, analysis SSA and optimizing compiler IR remain distinct, with conditional and ambiguous correspondence explicitly represented.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-CMP-01

**Choose the compiler integration boundary.**

Status: **open**. Route: Rich compiler workers plus Go analysis provider.

C trace: `CMP-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Prototype libclang inspection and a separate LibTooling worker where deeper C++ APIs are needed; compare capabilities, size, startup, and maintenance cost. Implement the C compiler adapter behind LNG's common query, provenance, edit-proposal, and validation contracts while retaining its richer C-specific results.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Compare Clang C API versus LibTooling helper and Go packages/types/SSA boundaries.
- [ ] Document full-field access, stability, crash isolation and compiler-version coupling.

Acceptance evidence to produce:

- [ ] A convenience binding is rejected where its missing detail violates the language contract.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-CMP-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G07](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md).
Inherited theory: P06, P09, P10, P12, P31 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-CMP-02

**Ingest compilation configuration.**

Status: **open**. Route: Rich compiler workers plus Go analysis provider.

C trace: `CMP-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Track compile commands, include paths, defines, generated headers, target ABI, and supported conditional configurations.

Prerequisites: `GO-CMP-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Capture C compilation databases and Go module/workspace/build-tag configurations.
- [ ] Resolve headers/modules/generated inputs through sealed snapshots and declared dependency requests.

Acceptance evidence to produce:

- [ ] An environment or include-path change invalidates affected facts even when source bytes match.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-CMP-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G07](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md).
Inherited theory: P06, P09, P10, P12, P31 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-CMP-03

**Index tokens macros and source locations.**

Status: **open**. Route: Rich compiler workers plus Go analysis provider.

C trace: `CMP-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Preserve source text, comments, spelling versus expansion locations, include relationships, and inactive-configuration limitations.

Prerequisites: `GO-CMP-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Export C spelling/expansion locations and Go token/directive/source spans.
- [ ] Preserve inactive branches, generated regions and exact byte-to-position maps.

Acceptance evidence to produce:

- [ ] Diagnostics and edits never confuse macro expansion bytes with writable source bytes.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-CMP-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G07](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md).
Inherited theory: P06, P09, P10, P12, P31 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-CMP-04

**Build the typed symbol index.**

Status: **open**. Route: Rich compiler workers plus Go analysis provider.

C trace: `CMP-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Index declarations, definitions, references, types, linkage, and layouts across translation units; define identities and rename/move tracking. Persist selected stable compiler facts in TDB-03, keyed by source revision and analysis configuration; retain compiler-owned AST pointers only inside their owning process.

Prerequisites: `GO-CMP-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Build typed declarations, scopes, uses, overload/method relations and conditional symbols.
- [ ] Assign stable harness identities independently of compiler object addresses.

Acceptance evidence to produce:

- [ ] Multiple configurations can produce distinct semantic entities from the same source occurrence.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-CMP-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G07](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md).
Inherited theory: P06, P09, P10, P12, P31 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-CMP-05

**Implement structural edit operations.**

Status: **open**. Route: Rich compiler workers plus Go analysis provider.

C trace: `CMP-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Start with explicit operations such as replace function body, rename symbol, and change declaration; enforce revision and content preconditions and preserve unrelated text. Submit mutations of managed C objects through the object broker and validate a lossless source representation plus its revision-specific compiler view.

Prerequisites: `GO-CMP-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Implement language-specific structural edits using typed selectors and retained preimages.
- [ ] Reparse and validate the combined candidate with the appropriate compiler context.

Acceptance evidence to produce:

- [ ] A declaration move that changes visibility or capture is detected before publication.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-CMP-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G07](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md).
Inherited theory: P06, P09, P10, P12, P31 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-CMP-06

**Build dependency and impact queries.**

Status: **open**. Route: Rich compiler workers plus Go analysis provider.

C trace: `CMP-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Track callers, callees, type/layout consumers, includes, and generated inputs; mark unresolved indirect calls and alias relationships. Resolve typed links between C symbols/contracts and Markdown documentation or plan nodes through MD-04, keyed to the same source/build snapshot. Symbol mentions alone do not establish a dependency.

Prerequisites: `GO-CMP-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Track build, include/import, symbol and predicate dependencies through query receipts.
- [ ] Separate conservative impact from proven complete impact and record unknown edges.

Acceptance evidence to produce:

- [ ] Dynamic or unresolved dependencies cannot yield a definitive no-impact answer.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-CMP-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G07](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md).
Inherited theory: P06, P09, P10, P12, P31 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-CMP-07

**Connect AST analysis to control flow and IR.**

Status: **open**. Route: Rich compiler workers plus Go analysis provider.

C trace: `CMP-07`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Expose selected control/data-flow and LLVM IR analyses with provenance; document optimization effects and incomplete source mappings.

Prerequisites: `GO-CMP-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Export CFG/def-use and analysis IR with provider-versioned IDs and origin edges.
- [ ] Keep Go x/tools SSA distinct from optimizing compiler IR and C lowering stages.

Acceptance evidence to produce:

- [ ] Optimized/generated instructions preserve many-to-many or absent source mappings honestly.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-CMP-07`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G07](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md).
Inherited theory: P06, P09, P10, P12, P31 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-CMP-08

**Link executable failures to source versions.**

Status: **open**. Route: Rich compiler workers plus Go analysis provider.

C trace: `CMP-08`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Resolve debug information and build IDs into the exact source snapshot, symbol, and available IR context for a failure.

Prerequisites: `GO-CMP-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Bind crash/test traces to executable build IDs and exact source/toolchain manifests.
- [ ] Resolve stack/inlining evidence through retained debug/source maps.

Acceptance evidence to produce:

- [ ] Diagnostics from an old binary cannot be attached as proof for a new source snapshot.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-CMP-08`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G07](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md).
Inherited theory: P06, P09, P10, P12, P31 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-CMP-09

**Implement incremental invalidation.**

Status: **open**. Route: Rich compiler workers plus Go analysis provider.

C trace: `CMP-09`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Reparse affected translation units after source, header, flag, or generated-input changes; prevent cross-revision cache contamination. Publish each completed analysis generation atomically and make queries name the matching source and configuration snapshot. Expose precise analysis provenance and conservative impact edges to REV-06; incomplete AST or IR knowledge must not authorize evidence reuse. Share source/configuration invalidation rules with LNG; syntactic changed ranges alone are insufficient to bound semantic impact.

Prerequisites: `GO-CMP-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Implement configuration-aware invalidation and output-equivalence checks by analysis kind.
- [ ] Preserve source-fidelity invalidation even where type results remain equivalent.

Acceptance evidence to produce:

- [ ] Comment edits can reuse appropriate type facts without reusing stale source spans.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-CMP-09`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G07](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md).
Inherited theory: P06, P09, P10, P12, P31 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-CMP-10

**Sandbox compiler workers and bound analysis.**

Status: **open**. Route: Rich compiler workers plus Go analysis provider.

C trace: `CMP-10`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Treat source, plugins, and build scripts as untrusted when appropriate; apply limits and expose timeouts or incomplete analysis rather than invented certainty. Apply the same worker boundary to language servers, grammar external scanners, compiler plugins, and project-triggered code generation; report capability loss when required execution is disallowed.

Prerequisites: `GO-CMP-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Run compilers and procedural code under bounded worker/sandbox profiles.
- [ ] Limit input size, CPU, memory, output and dependency acquisition.

Acceptance evidence to produce:

- [ ] A malicious or nonterminating build plugin cannot block the broker's emergency control path.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-CMP-10`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G07](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md).
Inherited theory: P06, P09, P10, P12, P31 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-CMP-11

**Prototype AST generated actor frames.**

Status: **open**. Route: Rich compiler workers plus Go analysis provider.

C trace: `CMP-11`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> After the explicit frame API works, evaluate lowering selected C functions at declared yield points into resumable frames. Preserve stable continuation/schema identities and reject unsupported live pointers or resources; keep this experiment outside the first demo.

Prerequisites: `GO-CMP-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Prototype an explicit Go actor-frame generator and retain the C generator investigation.
- [ ] Restrict the supported suspension syntax and version captured-state schemas.

Acceptance evidence to produce:

- [ ] Generated frames resume supported programs correctly and reject unsupported control flow.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-CMP-11`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G07](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md).
Inherited theory: P06, P09, P10, P12, P31 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-CMP-12

**Define controlled IR transformations.**

Status: **open**. Route: Rich compiler workers plus Go analysis provider.

C trace: `CMP-12`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Version transformation recipes and compiler inputs alongside source; validate ABI, state, and behavior after a pass change. Treat optimized IR as a derived artifact rather than assuming it can round-trip to the original C.

Prerequisites: `GO-CMP-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define IR transformation permissions, compiler-stage identity and required semantic evidence.
- [ ] Keep arbitrary optimization rewrites outside ordinary AST edit authority.

Acceptance evidence to produce:

- [ ] An IR proposal cannot publish merely because it serializes or compiles successfully.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-CMP-12`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G07](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md).
Inherited theory: P06, P09, P10, P12, P31 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

