# Go builds, modules and reproducibility

8 Go counterparts; all implementation work remains open.

## Workstream contract

Keep the core import graph small and optional native/provider dependencies outside it. Pin toolchains, modules, generators and payloads. Reproducibility includes environment, build tags, generated schemas, embedded UI and native artifacts. C interfaces remain where a provider or shared fixture requires them; Go ports use narrow consumer-owned interfaces.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-BLD-01

**Create the source repository and modules.**

Status: **open**. Route: Go toolchain plus isolated optional provider modules.

C trace: `BLD-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Establish core, host, tools, protocol, tests, and examples boundaries; add build/run instructions and repository guidance before parallel coding begins.

Prerequisites: `GO-FND-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Create core, host-adapter and provider module boundaries with explicit dependency direction.
- [ ] Establish go.mod/go.sum policy and a separate tools/generator closure without fetching at runtime.

Acceptance evidence to produce:

- [ ] A core-only build does not accidentally import optional VM, desktop or compiler packages.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-BLD-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G02](../research/package-catalog.md), [G16](../research/package-catalog.md), [G26](../research/package-catalog.md), [G61](../research/package-catalog.md).
Inherited theory: P06, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-BLD-02

**Create small explicit Go interfaces and shared wire contracts.**

Status: **open**. Route: Go toolchain plus isolated optional provider modules.

C trace: `BLD-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Specify error handling, ownership, allocation, cancellation, and thread assumptions; keep platform APIs behind adapters.

Prerequisites: `GO-BLD-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Write small Go interfaces for storage, tracked reads, effect dispatch and provider leases.
- [ ] Document slice/map aliasing, Close ownership, context behavior and typed errors.

Acceptance evidence to produce:

- [ ] A consumer can test each adapter with a fake without bypassing authority or durability.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-BLD-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G02](../research/package-catalog.md), [G16](../research/package-catalog.md), [G26](../research/package-catalog.md), [G61](../research/package-catalog.md).
Inherited theory: P06, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-BLD-03

**Implement native and Wasm build targets.**

Status: **open**. Route: Go toolchain plus isolated optional provider modules.

C trace: `BLD-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Build the shared execution core for native and browser hosts; expose a small stable host ABI and make unsupported operations explicit.

Prerequisites: `GO-BLD-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define native, browser js/wasm and optional Wasm-worker build profiles.
- [ ] Bundle matching runtime support files and declare target-specific native exclusions.

Acceptance evidence to produce:

- [ ] Unsupported FFI imports cannot leak into a browser build through a transitive dependency.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-BLD-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G02](../research/package-catalog.md), [G16](../research/package-catalog.md), [G26](../research/package-catalog.md), [G61](../research/package-catalog.md).
Inherited theory: P06, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-BLD-04

**Set compiler diagnostics and debug profiles.**

Status: **open**. Route: Go toolchain plus isolated optional provider modules.

C trace: `BLD-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Enable useful warnings and separate debug, sanitizer, and release profiles; make optimization and debug-symbol choices inspectable.

Prerequisites: `GO-BLD-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Configure vet, race-enabled supported targets, fuzz entry points and debug symbol profiles.
- [ ] Retain native sanitizer builds for C/Rust/FFI workers instead of treating Go as universal memory safety.

Acceptance evidence to produce:

- [ ] Debug/production variants preserve protocol compatibility and document instrumentation overhead.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-BLD-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G02](../research/package-catalog.md), [G16](../research/package-catalog.md), [G26](../research/package-catalog.md), [G61](../research/package-catalog.md).
Inherited theory: P06, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-BLD-05

**Record the dependency and license inventory.**

Status: **open**. Route: Go toolchain plus isolated optional provider modules.

C trace: `BLD-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Distinguish execution dependencies, bundled libraries, optional tooling, compiler requirements, and model services; decide static linking where supported. Account separately for the Tree-sitter C runtime, each grammar and external scanner, parser-generation tools, optional language runtimes/servers, and browser loaders. For rich tooling, distinguish JS libraries embedded via a C engine, native Rust libraries behind a C ABI, isolated external runtimes, and any strict all-C implementation. A C interface or self-contained executable does not eliminate bundled dependencies.

Prerequisites: `GO-BLD-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Inventory Go modules, translated/generated code, native payloads, guest images and licenses.
- [ ] Record source commits and maintenance owners beyond a simple go.sum listing.

Acceptance evidence to produce:

- [ ] The SBOM accounts for the actual linked and distributed closure.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-BLD-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G02](../research/package-catalog.md), [G16](../research/package-catalog.md), [G26](../research/package-catalog.md), [G61](../research/package-catalog.md).
Inherited theory: P06, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-BLD-06

**Emit the build manifest.**

Status: **open**. Route: Go toolchain plus isolated optional provider modules.

C trace: `BLD-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Record all source and generated inputs, compiler and linker versions, target, flags, dependency hashes, ABI/schema versions, and output hashes. Include the exact Turso engine/ABI build and distinguish its dependency build from ordinary C harness rebuilds. Use the REV-03 declared-input manifest format and record unavailable or non-hermetic inputs; a cache hit requires the applicable REV-06 eligibility checks.

Prerequisites: `GO-BLD-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Emit a manifest with toolchain, build tags, source revision, modules, generators and environment policy.
- [ ] Include embedded asset and native payload digests in the release identity.

Acceptance evidence to produce:

- [ ] Two builds with different hidden compiler/provider inputs cannot share a declared manifest.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-BLD-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G02](../research/package-catalog.md), [G16](../research/package-catalog.md), [G26](../research/package-catalog.md), [G61](../research/package-catalog.md).
Inherited theory: P06, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-BLD-07

**Make rebuilds incremental and reproducible.**

Status: **open**. Route: Go toolchain plus isolated optional provider modules.

C trace: `BLD-07`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Cache by complete build inputs, invalidate changed headers and flags, and verify artifact reproducibility or record unavoidable differences.

Prerequisites: `GO-BLD-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Separate dependency acquisition, cold compile, cached compile, link and packaging measurements.
- [ ] Pin cache keys and test clean-host rebuilds with network disabled after acquisition.

Acceptance evidence to produce:

- [ ] Reproducibility failures identify the changing input rather than being hidden by a warm cache.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-BLD-07`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G02](../research/package-catalog.md), [G16](../research/package-catalog.md), [G26](../research/package-catalog.md), [G61](../research/package-catalog.md).
Inherited theory: P06, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-BLD-08

**Add continuous build checks.**

Status: **open**. Route: Go toolchain plus isolated optional provider modules.

C trace: `BLD-08`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Run meaningful native/Wasm compatibility and artifact checks on supported targets; keep compiler-tooling builds separate from fast runtime rebuilds.

Prerequisites: `GO-BLD-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Build the supported profile matrix in CI and test schema/golden compatibility.
- [ ] Fail on forbidden imports, missing notices, unpinned generators and target drift.

Acceptance evidence to produce:

- [ ] A dependency update cannot silently drop a supported browser or native profile.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-BLD-08`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G01](../research/package-catalog.md), [G02](../research/package-catalog.md), [G16](../research/package-catalog.md), [G26](../research/package-catalog.md), [G61](../research/package-catalog.md).
Inherited theory: P06, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

