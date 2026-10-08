# Additional Go-specific deep todos

48 new tasks beyond the 299 C counterparts. All are open. These isolate Go runtime, tooling, FFI, browser and package-qualification risks rather than claiming an existing library resolves them.

## GEX-01

**Pin the Go compatibility baseline**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-BLD-01`, `GO-FND-04`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Record exact compiler/archive digest, minimum module language version and approved toolchain-update policy.
- [ ] Exercise supported native and js/wasm builds with GOTOOLCHAIN auto-download disabled in hermetic jobs.

Acceptance evidence to produce:

- [ ] A clean environment uses only declared toolchain artifacts and rejects an unavailable required version.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G02](../research/package-catalog.md), [G21](../research/package-catalog.md), [G22](../research/package-catalog.md), [G43](../research/package-catalog.md), [G47](../research/package-catalog.md), [G48](../research/package-catalog.md), [G61](../research/package-catalog.md).

## GEX-02

**Audit transitive native closure**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-BLD-05`, `GO-TDB-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Traverse selected modules and inspect generated/embedded binaries beyond go list module output.
- [ ] Classify cgo, purego, translated C, shared libraries, helper executables and system services per profile.

Acceptance evidence to produce:

- [ ] Every shipped executable/library has provenance, license, target and loader policy.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G02](../research/package-catalog.md), [G21](../research/package-catalog.md), [G22](../research/package-catalog.md), [G43](../research/package-catalog.md), [G47](../research/package-catalog.md), [G48](../research/package-catalog.md), [G61](../research/package-catalog.md).

## GEX-03

**Qualify major-version migrations**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-BLD-05`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Record current Turso, Goldmark, go-git, Podman and UI module paths as candidate observations.
- [ ] Pin actual go.mod versions and compare API/schema changes before adding dependencies.

Acceptance evidence to produce:

- [ ] Archived paths and old README assumptions cannot enter a release manifest without explicit qualification.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G02](../research/package-catalog.md), [G21](../research/package-catalog.md), [G22](../research/package-catalog.md), [G43](../research/package-catalog.md), [G47](../research/package-catalog.md), [G48](../research/package-catalog.md), [G61](../research/package-catalog.md).

## GEX-04

**Separate optional module graphs**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-BLD-01`, `GO-BLD-03`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Prototype provider/backend submodules or build-tag packages without circular core imports.
- [ ] Compare core binary/dependency closure with every optional adapter enabled independently.

Acceptance evidence to produce:

- [ ] Core/browser builds exclude unavailable native adapters and still satisfy declared capabilities.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G02](../research/package-catalog.md), [G21](../research/package-catalog.md), [G22](../research/package-catalog.md), [G43](../research/package-catalog.md), [G47](../research/package-catalog.md), [G48](../research/package-catalog.md), [G61](../research/package-catalog.md).

## GEX-05

**Generate a native-aware SBOM**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-BLD-05`, `GO-REL-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Merge module, generator, translated-code, embedded-payload and guest-image inventories.
- [ ] Track licenses/notices for copied runtime code and ports, not only top-level modules.

Acceptance evidence to produce:

- [ ] SBOM contents match the actual release archive and identify out-of-band payload checksums.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G02](../research/package-catalog.md), [G21](../research/package-catalog.md), [G22](../research/package-catalog.md), [G43](../research/package-catalog.md), [G47](../research/package-catalog.md), [G48](../research/package-catalog.md), [G61](../research/package-catalog.md).

## GEX-06

**Make provider code generation reproducible**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-MSG-07`, `GO-BLD-07`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Pin schema generators, source inputs and formatting tools in a tools closure.
- [ ] Rebuild generated Go/C/JS readers in a clean environment and compare outputs.

Acceptance evidence to produce:

- [ ] Provider schema evolution produces reviewable changes and no hidden network fetch.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G02](../research/package-catalog.md), [G21](../research/package-catalog.md), [G22](../research/package-catalog.md), [G43](../research/package-catalog.md), [G47](../research/package-catalog.md), [G48](../research/package-catalog.md), [G61](../research/package-catalog.md).

## GEX-07

**Verify canonical bytes across runtimes**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-IDN-05`, `GO-MEM-06`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Build independent C/Go/browser encoders for the chosen bounded object schema.
- [ ] Test map order, unknown fields, signed zero if allowed, Unicode, absent/null and integer limits.

Acceptance evidence to produce:

- [ ] All approved encoders produce identical digest inputs or reject the same unsupported value.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-07`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G02](../research/package-catalog.md), [G21](../research/package-catalog.md), [G22](../research/package-catalog.md), [G43](../research/package-catalog.md), [G47](../research/package-catalog.md), [G48](../research/package-catalog.md), [G61](../research/package-catalog.md).

## GEX-08

**Qualify SDK transport behavior**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-HST-02`, `GO-OPS-03`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Inspect exact model SDK retry, timeout, streaming-buffer and error-wrapping source.
- [ ] Disable implicit retries where outcomes are ambiguous and map request/usage IDs into operation records.

Acceptance evidence to produce:

- [ ] Lost-response fixtures produce the intended settlement and billing-uncertainty state.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-08`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G02](../research/package-catalog.md), [G21](../research/package-catalog.md), [G22](../research/package-catalog.md), [G43](../research/package-catalog.md), [G47](../research/package-catalog.md), [G48](../research/package-catalog.md), [G61](../research/package-catalog.md).

## GEX-09

**Inventory every Go AST field**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-LNG-11`, `GO-CMP-03`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Generate a schema inventory from the pinned go/ast version and enumerate token/comment/directive gaps.
- [ ] Add native-field preservation and source-chunk selectors without reducing nodes to shared generic facts.

Acceptance evidence to produce:

- [ ] Every required Go syntax field appears in the coverage report and survives no-op serialization.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-09`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G07](../research/package-catalog.md), [G12](../research/package-catalog.md), [G13](../research/package-catalog.md).

## GEX-10

**Qualify Go module and workspace loading**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-CMP-02`, `GO-LNG-07`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Exercise go.mod/go.work, vendor mode, replace directives, local dependencies and test variants.
- [ ] Capture go/packages driver invocations and supply declared overlays/materialized inputs under network denial.

Acceptance evidence to produce:

- [ ] A changed local replacement or workspace file invalidates the correct package universe.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-10`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G07](../research/package-catalog.md), [G12](../research/package-catalog.md), [G13](../research/package-catalog.md).

## GEX-11

**Specify Go semantic identity across loads**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-IDN-01`, `GO-CMP-04`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Map types.Object, package IDs, instantiated types and method selections to harness identities.
- [ ] Preserve separate universes for tests, build tags and toolchain/provider changes.

Acceptance evidence to produce:

- [ ] Two independent loads neither alias unrelated symbols nor lose justified correspondence.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-11`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G07](../research/package-catalog.md), [G12](../research/package-catalog.md), [G13](../research/package-catalog.md).

## GEX-12

**Preserve Go directives and formatting**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-CMP-03`, `GO-CMP-05`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Build fixtures for go:embed, go:generate, build constraints, cgo preambles, line directives and compiler comments.
- [ ] Compare dst-based printing, go/format and local source patches with explicit formatting intent.

Acceptance evidence to produce:

- [ ] Untouched regions retain required bytes and semantic directives remain attached correctly.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-12`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G07](../research/package-catalog.md), [G12](../research/package-catalog.md), [G13](../research/package-catalog.md).

## GEX-13

**Qualify Go generics and analysis SSA**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-CMP-07`, `GO-CTR-07`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Cover type parameters, constraints, instantiation, interfaces, closures and incomplete packages.
- [ ] Export SSA origins and conservative call/effect unknowns separately from optimization IR.

Acceptance evidence to produce:

- [ ] Unsupported reflection/unsafe/assembly behavior cannot certify complete no-call/no-effect results.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-13`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G07](../research/package-catalog.md), [G12](../research/package-catalog.md), [G13](../research/package-catalog.md).

## GEX-14

**Design Go actor-frame generation subset**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-ACT-02`, `GO-CMP-11`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Specify supported suspension statements and captured durable value types before generating code.
- [ ] Reject arbitrary stack capture, unbounded closure state and unsupported defer/control-flow semantics.

Acceptance evidence to produce:

- [ ] Generated transitions match handwritten reference traces across restart and schema migration.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-14`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G07](../research/package-catalog.md), [G12](../research/package-catalog.md), [G13](../research/package-catalog.md).

## GEX-15

**Inspect current TypeScript native APIs**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-LNG-03`, `GO-LNG-07`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Obtain current release source and supported API documentation rather than archived staging-roadmap claims.
- [ ] Compare public protocol, helper exporter and maintained internal-API fork with a Babel fidelity reference.

Acceptance evidence to produce:

- [ ] The chosen route has pinned fixtures, lifecycle rules and no unsupported stable-Go-API claim.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-15`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G07](../research/package-catalog.md), [G12](../research/package-catalog.md), [G13](../research/package-catalog.md).

## GEX-16

**Evaluate incremental Go loading**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-CMP-09`, `GO-QRY-04`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Measure full go/packages reload versus retained worker/package snapshots after local and configuration edits.
- [ ] Use dependency receipts and provider-generation fences around cache reuse.

Acceptance evidence to produce:

- [ ] Reuse yields equivalent required facts and reports memory retained by old package universes.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-16`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G05](../research/package-catalog.md), [G06](../research/package-catalog.md), [G07](../research/package-catalog.md), [G12](../research/package-catalog.md), [G13](../research/package-catalog.md).

## GEX-17

**Audit Turso loader and ABI**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-TDB-01`, `GO-TDB-02`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Inspect platform payload resolution, extraction path, library permissions and ABI version checking.
- [ ] Test missing/corrupt/wrong-architecture libraries and fail closed before opening authoritative state.

Acceptance evidence to produce:

- [ ] A hostile search path cannot substitute a library and unsupported targets fail explicitly.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-17`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G14](../research/package-catalog.md), [G15](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md), [G19](../research/package-catalog.md), [G20](../research/package-catalog.md), [G21](../research/package-catalog.md), [G26](../research/package-catalog.md), [G27](../research/package-catalog.md).

## GEX-18

**Audit FFI pointer and callback ownership**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-CTR-02`, `GO-SEC-06`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Specify copied bytes, pinned buffers, opaque handles, callbacks and foreign-thread entry for every binding.
- [ ] Compare purego and cgo behavior using exact supported targets and native sanitizer fixtures.

Acceptance evidence to produce:

- [ ] No native code retains invalid Go memory or calls a released callback after cancellation.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-18`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G14](../research/package-catalog.md), [G15](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md), [G19](../research/package-catalog.md), [G20](../research/package-catalog.md), [G21](../research/package-catalog.md), [G26](../research/package-catalog.md), [G27](../research/package-catalog.md).

## GEX-19

**Qualify FFI cancellation and blocking**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-TDB-04`, `GO-OPS-06`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Interrupt long queries/parses through supported native APIs or killable worker boundaries.
- [ ] Track thread/connection state after cancellation and prohibit reuse until safe settlement.

Acceptance evidence to produce:

- [ ] A blocked native call cannot consume all control/recovery capacity indefinitely.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-19`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G14](../research/package-catalog.md), [G15](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md), [G19](../research/package-catalog.md), [G20](../research/package-catalog.md), [G21](../research/package-catalog.md), [G26](../research/package-catalog.md), [G27](../research/package-catalog.md).

## GEX-20

**Compare FFI with sidecar failure containment**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-LNG-05`, `GO-PRF-09`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Run the same parser/database workload in-process and behind a worker protocol.
- [ ] Measure serialization, startup, crash blast radius and total RSS including workers.

Acceptance evidence to produce:

- [ ] The route decision names required security and recovery properties, not only call overhead.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-20`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G14](../research/package-catalog.md), [G15](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md), [G19](../research/package-catalog.md), [G20](../research/package-catalog.md), [G21](../research/package-catalog.md), [G26](../research/package-catalog.md), [G27](../research/package-catalog.md).

## GEX-21

**Build full Clang exporter coverage**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-CMP-01`, `GO-LNG-11`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Enumerate required tokens, macro records, template/type facts, CFG and source/IR mappings.
- [ ] Implement missing exporter fields in a pinned C++ helper with generated Go readers.

Acceptance evidence to produce:

- [ ] A libclang-only route is accepted only if it actually covers the required inventory.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-21`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G14](../research/package-catalog.md), [G15](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md), [G19](../research/package-catalog.md), [G20](../research/package-catalog.md), [G21](../research/package-catalog.md), [G26](../research/package-catalog.md), [G27](../research/package-catalog.md).

## GEX-22

**Build Rust helper compatibility ledger**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-LNG-07`, `GO-IDN-06`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Pin rust-analyzer syntax/HIR APIs, schema mappings, cfg inputs and proc-macro protocol.
- [ ] Import upstream fixtures and isolate procedural macro/build-script execution.

Acceptance evidence to produce:

- [ ] An upstream upgrade cannot silently change identity or reduce macro/source coverage.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-22`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G14](../research/package-catalog.md), [G15](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md), [G19](../research/package-catalog.md), [G20](../research/package-catalog.md), [G21](../research/package-catalog.md), [G26](../research/package-catalog.md), [G27](../research/package-catalog.md).

## GEX-23

**Build Python syntax/semantic correspondence**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-LNG-07`, `GO-IDN-03`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Pair LibCST snapshots with a qualified type-analysis provider under a pinned Python/import environment.
- [ ] Map provider-local copied nodes to durable source occurrences and label dynamic uncertainty.

Acceptance evidence to produce:

- [ ] CST metadata is never presented as proof of all runtime bindings or call targets.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-23`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G14](../research/package-catalog.md), [G15](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md), [G19](../research/package-catalog.md), [G20](../research/package-catalog.md), [G21](../research/package-catalog.md), [G26](../research/package-catalog.md), [G27](../research/package-catalog.md).

## GEX-24

**Qualify embedded Babel/Markdown runtimes**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-LNG-03`, `GO-MD-02`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Bundle the exact required packages for Goja and Sobek and retain Node/browser reference outputs.
- [ ] Test module/host APIs, interruption, plugin node coverage, printer behavior and memory exhaustion.

Acceptance evidence to produce:

- [ ] Embedded JS is adopted only after the full package corpus passes and containment limits are explicit.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-24`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G14](../research/package-catalog.md), [G15](../research/package-catalog.md), [G17](../research/package-catalog.md), [G18](../research/package-catalog.md), [G19](../research/package-catalog.md), [G20](../research/package-catalog.md), [G21](../research/package-catalog.md), [G26](../research/package-catalog.md), [G27](../research/package-catalog.md).

## GEX-25

**Measure GC cost of the rich graph**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-MEM-03`, `GO-PRF-03`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Compare pointer-rich AST retention with packed integer-index blocks and leased native snapshots.
- [ ] Capture heap, allocation, stack and GC profiles over many revisions and concurrent queries.

Acceptance evidence to produce:

- [ ] Any compact representation preserves full logical fields and reports retained bytes after release.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-25`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G04](../research/package-catalog.md), [G33](../research/package-catalog.md), [G34](../research/package-catalog.md), [G55](../research/package-catalog.md), [G57](../research/package-catalog.md), [G58](../research/package-catalog.md).

## GEX-26

**Prevent slice and pool alias leaks**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-MEM-01`, `GO-ACT-05`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Review every async boundary for subslices, shared maps, pooled buffers and captured closures.
- [ ] Add targeted mutation/reuse fixtures and charge full backing capacity when borrowed.

Acceptance evidence to produce:

- [ ] Publishing a message/frame freezes its logical value despite sender buffer reuse.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-26`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G04](../research/package-catalog.md), [G33](../research/package-catalog.md), [G34](../research/package-catalog.md), [G55](../research/package-catalog.md), [G57](../research/package-catalog.md), [G58](../research/package-catalog.md).

## GEX-27

**Account for memory outside Go**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-ACT-07`, `GO-PRF-03`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Aggregate native allocations, mmap regions, child RSS, guest memory and browser linear memory.
- [ ] Compare runtime metrics with OS/backend measurements under representative peaks.

Acceptance evidence to produce:

- [ ] Resource admission does not rely on GOMEMLIMIT as a total-process hard limit.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-27`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G04](../research/package-catalog.md), [G33](../research/package-catalog.md), [G34](../research/package-catalog.md), [G55](../research/package-catalog.md), [G57](../research/package-catalog.md), [G58](../research/package-catalog.md).

## GEX-28

**Bound timers and goroutine lifetimes**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-ACT-06`, `GO-CTR-05`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Track contexts, timers, channels and spawned workers by owner/generation.
- [ ] Stress cancelled waits, closed streams, abandoned subscriptions and restart loops.

Acceptance evidence to produce:

- [ ] Quiescence returns counts to declared baselines without relying only on process exit.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-28`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G04](../research/package-catalog.md), [G33](../research/package-catalog.md), [G34](../research/package-catalog.md), [G55](../research/package-catalog.md), [G57](../research/package-catalog.md), [G58](../research/package-catalog.md).

## GEX-29

**Design explicit resource leases**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-MEM-05`, `GO-OPS-05`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Give rows, connections, provider snapshots, files, PTYs and JS callbacks idempotent Close/release contracts.
- [ ] Add ownership-transfer records and crash expiry where resources cross process boundaries.

Acceptance evidence to produce:

- [ ] GC/finalizers are not required for correctness or bounded recovery of scarce resources.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-29`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G04](../research/package-catalog.md), [G33](../research/package-catalog.md), [G34](../research/package-catalog.md), [G55](../research/package-catalog.md), [G57](../research/package-catalog.md), [G58](../research/package-catalog.md).

## GEX-30

**Benchmark actor runtime integration**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-ACT-04`, `GO-PRF-06`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Implement the same durable turn fixture using custom scheduling and candidate frameworks.
- [ ] Measure bytes, fairness, cancellation and inbox/outbox persistence rather than upstream microbenchmarks.

Acceptance evidence to produce:

- [ ] A framework is selected only when it preserves the harness protocol without hidden unbounded queues.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-30`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G04](../research/package-catalog.md), [G33](../research/package-catalog.md), [G34](../research/package-catalog.md), [G55](../research/package-catalog.md), [G57](../research/package-catalog.md), [G58](../research/package-catalog.md).

## GEX-31

**Check scheduler reproducibility boundaries**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-SPC-02`, `GO-LIV-07`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Separate deterministic transition ordering from ordinary Go runtime scheduling.
- [ ] Build fake I/O/time sources and record scheduler choices; use synctest for supported blocking tests.

Acceptance evidence to produce:

- [ ] A deterministic-test claim states which external/native behaviors remain outside the model.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-31`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G04](../research/package-catalog.md), [G33](../research/package-catalog.md), [G34](../research/package-catalog.md), [G55](../research/package-catalog.md), [G57](../research/package-catalog.md), [G58](../research/package-catalog.md).

## GEX-32

**Evaluate small-kernel verification**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-SPC-01`, `GO-CTR-02`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Select authority dispatch, ownership transfer or generation-fence functions for Gobra/behavioral-model experiments.
- [ ] Document supported Go subset, trusted adapters and correspondence to executable code.

Acceptance evidence to produce:

- [ ] Verification results are scoped and do not imply proof of FFI, runtime or the entire harness.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-32`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G04](../research/package-catalog.md), [G33](../research/package-catalog.md), [G34](../research/package-catalog.md), [G55](../research/package-catalog.md), [G57](../research/package-catalog.md), [G58](../research/package-catalog.md).

## GEX-33

**Qualify the js/wasm module graph**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-WEB-01`, `GO-BLD-03`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Compile the intended browser core with real dependencies and enumerate unsupported imports.
- [ ] Pin compiler/runtime JS pair and test worker startup across supported browsers.

Acceptance evidence to produce:

- [ ] Browser support is based on actual builds and behavior rather than pure-Go labels.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-33`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G51](../research/package-catalog.md), [G52](../research/package-catalog.md), [G53](../research/package-catalog.md), [G54](../research/package-catalog.md), [G63](../research/package-catalog.md), [G64](../research/package-catalog.md).

## GEX-34

**Specify JS callback and buffer lifetime**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-WEB-02`, `GO-MEM-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Wrap syscall/js handles behind a registry with generation, ownership and explicit release.
- [ ] Define structured-clone versus transferable-buffer semantics and reject stale callbacks.

Acceptance evidence to produce:

- [ ] Worker replacement/cancellation cannot leak callback roots or reuse detached buffers.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-34`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G51](../research/package-catalog.md), [G52](../research/package-catalog.md), [G53](../research/package-catalog.md), [G54](../research/package-catalog.md), [G63](../research/package-catalog.md), [G64](../research/package-catalog.md).

## GEX-35

**Qualify browser database atomicity**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-WEB-04`, `GO-TDB-07`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Test selected SQLite Wasm VFS/OPFS mode under two tabs, quota pressure and forced termination.
- [ ] Record worker requirements, locking, storage persistence grants and unsupported browser modes.

Acceptance evidence to produce:

- [ ] A reported durable publication survives the stated failure model or is honestly scoped weaker.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-35`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G51](../research/package-catalog.md), [G52](../research/package-catalog.md), [G53](../research/package-catalog.md), [G54](../research/package-catalog.md), [G63](../research/package-catalog.md), [G64](../research/package-catalog.md).

## GEX-36

**Design offline authority semantics**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-WEB-05`, `GO-HUM-07`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Separate offline proposal creation from permission to perform remote effects after reconnect.
- [ ] Revalidate grants, plan revisions and unresolved operations against the current broker epoch.

Acceptance evidence to produce:

- [ ] Restored browser state cannot redispatch an old privileged operation automatically.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-36`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G51](../research/package-catalog.md), [G52](../research/package-catalog.md), [G53](../research/package-catalog.md), [G54](../research/package-catalog.md), [G63](../research/package-catalog.md), [G64](../research/package-catalog.md).

## GEX-37

**Measure browser-local language closure**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-LNG-10`, `GO-WEB-08`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Build required Markdown/JS/Go provider fixtures in actual browser workers where feasible.
- [ ] List remote-only operations, toolchain/export-data needs and explicit source disclosure.

Acceptance evidence to produce:

- [ ] Browser demos distinguish local execution from remote-assisted analysis per operation.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-37`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G51](../research/package-catalog.md), [G52](../research/package-catalog.md), [G53](../research/package-catalog.md), [G54](../research/package-catalog.md), [G63](../research/package-catalog.md), [G64](../research/package-catalog.md).

## GEX-38

**Qualify TinyGo as a separate experiment**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-WEB-01`, `GO-PRF-02`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Pin a current TinyGo release and compile the exact reduced candidate package graph.
- [ ] Execute encoding, cancellation, reflection and provider fixtures rather than relying on old support tables.

Acceptance evidence to produce:

- [ ] Unsupported semantics remain visible and cannot redefine the standard Go profile's completion criteria.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-38`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G51](../research/package-catalog.md), [G52](../research/package-catalog.md), [G53](../research/package-catalog.md), [G54](../research/package-catalog.md), [G63](../research/package-catalog.md), [G64](../research/package-catalog.md).

## GEX-39

**Design UI-to-broker review binding**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-WEB-06`, `GO-HUM-06`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Bind every diff/approval/stop action to exact object digests, revisions and authenticated command IDs.
- [ ] Support stale-view refresh, reconnect cursors and complete decision receipts.

Acceptance evidence to produce:

- [ ] An old browser tab cannot approve a changed proposal or lose a stop request silently.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-39`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G51](../research/package-catalog.md), [G52](../research/package-catalog.md), [G53](../research/package-catalog.md), [G54](../research/package-catalog.md), [G63](../research/package-catalog.md), [G64](../research/package-catalog.md).

## GEX-40

**Qualify desktop and terminal shells**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-REL-02`, `GO-WEB-06`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Compare embedded web UI, Bubble Tea and optional Wails using explicit host/runtime closure.
- [ ] Keep all durable state and authority in the broker regardless of UI framework.

Acceptance evidence to produce:

- [ ] The chosen UI adds measured value without hiding webview/system dependencies or weakening review semantics.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-40`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G51](../research/package-catalog.md), [G52](../research/package-catalog.md), [G53](../research/package-catalog.md), [G54](../research/package-catalog.md), [G63](../research/package-catalog.md), [G64](../research/package-catalog.md).

## GEX-41

**Define Go executable activation handoff**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-RCV-02`, `GO-UPG-02`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Build candidate process manifests and supervised socket/port ownership transfer.
- [ ] Coordinate checkpoint, generation selection, readiness and rollback without in-process plugin mutation.

Acceptance evidence to produce:

- [ ] A crash at every handoff point leaves one authorized generation and a usable fallback.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-41`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G23](../research/package-catalog.md), [G24](../research/package-catalog.md), [G48](../research/package-catalog.md), [G50](../research/package-catalog.md), [G59](../research/package-catalog.md), [G60](../research/package-catalog.md).

## GEX-42

**Preserve independent repair compatibility**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-UPG-05`, `GO-REL-04`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define a minimal backup/activation manifest readable by an older retained repair binary.
- [ ] Test restoring current state using retained decoders without loading optional provider SDKs.

Acceptance evidence to produce:

- [ ] Main-runtime/database startup failure cannot disable backup verification and version selection.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-42`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G23](../research/package-catalog.md), [G24](../research/package-catalog.md), [G48](../research/package-catalog.md), [G50](../research/package-catalog.md), [G59](../research/package-catalog.md), [G60](../research/package-catalog.md).

## GEX-43

**Qualify update metadata and trust rotation**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-REL-05`, `GO-HUM-02`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Evaluate go-tuf v2 against offline, expired, rollback and compromised-repository cases.
- [ ] Keep release authenticity distinct from candidate acceptance and live capability authority.

Acceptance evidence to produce:

- [ ] A signed but incompatible or unauthorized self-update is rejected.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-43`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G23](../research/package-catalog.md), [G24](../research/package-catalog.md), [G48](../research/package-catalog.md), [G50](../research/package-catalog.md), [G59](../research/package-catalog.md), [G60](../research/package-catalog.md).

## GEX-44

**Test cross-language protocol conformance**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-MSG-07`, `GO-UPG-03`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Run C/Go/JS codecs and transition adapters against shared malformed and valid message fixtures.
- [ ] Preserve unknown optional fields and reject unsupported mandatory features during coexistence.

Acceptance evidence to produce:

- [ ] A Go rewrite can interoperate without reinterpreting historical identities or acceptance records.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-44`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G23](../research/package-catalog.md), [G24](../research/package-catalog.md), [G48](../research/package-catalog.md), [G50](../research/package-catalog.md), [G59](../research/package-catalog.md), [G60](../research/package-catalog.md).

## GEX-45

**Audit storage alternatives as named profiles**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-TDB-08`, `GO-PRF-09`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Compare Turso, modernc and ncruces with identical transaction/backup/cancellation fixtures.
- [ ] Record actual backend changes, licenses, native closure, target support and memory costs.

Acceptance evidence to produce:

- [ ] Selection never treats all SQLite-compatible engines as behaviorally interchangeable.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-45`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G23](../research/package-catalog.md), [G24](../research/package-catalog.md), [G48](../research/package-catalog.md), [G50](../research/package-catalog.md), [G59](../research/package-catalog.md), [G60](../research/package-catalog.md).

## GEX-46

**Keep search indexes disposable and scoped**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-MD-08`, `GO-QRY-03`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Evaluate lexical storage first, then optional vector routes with full native dependency accounting.
- [ ] Enforce visibility and freshness filtering before results enter context or negative queries.

Acceptance evidence to produce:

- [ ] Index lag or ACL filtering cannot create an authoritative global absence claim.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-46`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G23](../research/package-catalog.md), [G24](../research/package-catalog.md), [G48](../research/package-catalog.md), [G50](../research/package-catalog.md), [G59](../research/package-catalog.md), [G60](../research/package-catalog.md).

## GEX-47

**Create package qualification evidence records**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-BLD-05`, `GO-VAL-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Store documented, source-inspected, compiled, behavior-tested, fault-tested and measured statuses separately.
- [ ] Link each package/profile decision to exact versions, test artifacts and a maintenance owner.

Acceptance evidence to produce:

- [ ] A successful documentation lookup cannot be mistaken for an installed or production-qualified dependency.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-47`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G23](../research/package-catalog.md), [G24](../research/package-catalog.md), [G48](../research/package-catalog.md), [G50](../research/package-catalog.md), [G59](../research/package-catalog.md), [G60](../research/package-catalog.md).

## GEX-48

**Run the C-versus-Go decision gate**

Status: **open**. Route: Go-specific qualification or implementation.

Prerequisites: `GO-DEM-01`, `GO-DEM-04`, `GO-DEM-05`, `GO-PRF-09`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Execute one complete constrained-edit/cancellation/conflict/update/browser scenario on equivalent contracts.
- [ ] Publish full fidelity, dependency, resource and recovery results with uncertainty and unresolved gaps.

Acceptance evidence to produce:

- [ ] The language choice is supported by retained evidence rather than assumed compile-time or footprint advantages.

Deliverable: a versioned design/implementation change and evidence record keyed by `GEX-48`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G21](../research/package-catalog.md), [G23](../research/package-catalog.md), [G24](../research/package-catalog.md), [G48](../research/package-catalog.md), [G50](../research/package-catalog.md), [G59](../research/package-catalog.md), [G60](../research/package-catalog.md).

