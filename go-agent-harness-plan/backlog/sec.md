# Go and native security boundaries

7 Go counterparts; all implementation work remains open.

## Workstream contract

Go reduces some memory-corruption risks but does not contain arbitrary in-process code, data races, unsafe packages or native faults. Security is defined by attacker capabilities and enforced boundaries. Provider output and retrieved Markdown retain low authority through transformations. Supply-chain scope includes native payloads and generators as well as Go modules.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-SEC-01

**Define the threat model.**

Status: **open**. Route: Capability broker plus OS isolation and supply-chain controls.

C trace: `SEC-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Cover buggy generated C, untrusted tools/build inputs, tenant boundaries, credential exposure, unauthorized effects, and resource exhaustion.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define trusted broker/supervisor boundaries and attackers controlling prompts, repositories, tools or providers.
- [ ] Include native crashes, malicious build scripts and compromised package payloads.

Acceptance evidence to produce:

- [ ] Each security claim maps to a concrete boundary and testable adversary action.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-SEC-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G26](../research/package-catalog.md), [G27](../research/package-catalog.md), [G37](../research/package-catalog.md), [G38](../research/package-catalog.md), [G39](../research/package-catalog.md), [G40](../research/package-catalog.md), [G57](../research/package-catalog.md), [G60](../research/package-catalog.md), [G61](../research/package-catalog.md).
Inherited theory: P04, P18, P25 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-SEC-02

**Specify capability enforcement ownership.**

Status: **open**. Route: Capability broker plus OS isolation and supply-chain controls.

C trace: `SEC-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Place permission decisions and effect authorization outside candidate-controlled code; define revocation and scoped delegation to subagents. Bind operation capabilities to authenticated runtime identities, object scopes, and permitted actions rather than model-supplied agent names.

Prerequisites: `GO-SEC-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Centralize capability grants, delegation, revocation and dispatch checks in the host broker.
- [ ] Prevent worker adapters and UI code from importing direct authority mutation APIs.

Acceptance evidence to produce:

- [ ] A forged or historical grant reference fails current authorization checks.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-SEC-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G26](../research/package-catalog.md), [G27](../research/package-catalog.md), [G37](../research/package-catalog.md), [G38](../research/package-catalog.md), [G39](../research/package-catalog.md), [G40](../research/package-catalog.md), [G57](../research/package-catalog.md), [G60](../research/package-catalog.md), [G61](../research/package-catalog.md).
Inherited theory: P04, P18, P25 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-SEC-03

**Design secret and network handling.**

Status: **open**. Route: Capability broker plus OS isolation and supply-chain controls.

C trace: `SEC-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Use least-privilege credentials, explicit egress policy, redacted logs/checkpoints, and revocable references where feasible. Historical manifests use opaque credential references and redacted observations; restoring history must not restore revoked authority, and low-entropy secrets must not be exposed through public content hashes.

Prerequisites: `GO-SEC-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Scope secrets and network destinations per operation with audited injection and redaction.
- [ ] Distinguish stored request artifacts from secret-bearing live transport.

Acceptance evidence to produce:

- [ ] Replay/logging cannot reveal credentials or bypass destination restrictions.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-SEC-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G26](../research/package-catalog.md), [G27](../research/package-catalog.md), [G37](../research/package-catalog.md), [G38](../research/package-catalog.md), [G39](../research/package-catalog.md), [G40](../research/package-catalog.md), [G57](../research/package-catalog.md), [G60](../research/package-catalog.md), [G61](../research/package-catalog.md).
Inherited theory: P04, P18, P25 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-SEC-04

**Contain candidate code and build tools.**

Status: **open**. Route: Capability broker plus OS isolation and supply-chain controls.

C trace: `SEC-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Choose process, container, Wasm, or VM isolation by profile; document shared-kernel and shared-process boundaries without treating the profiles as equivalent. Deny direct access to managed backing stores through mount, process, descriptor, and broker boundaries appropriate to each profile.

Prerequisites: `GO-SEC-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Run candidate binaries, compilers, macros and generators in selected isolation profiles.
- [ ] Fail admission when mandatory kernel/runtime protections are unavailable.

Acceptance evidence to produce:

- [ ] Sandbox startup failure never silently falls back to unrestricted execution.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-SEC-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G26](../research/package-catalog.md), [G27](../research/package-catalog.md), [G37](../research/package-catalog.md), [G38](../research/package-catalog.md), [G39](../research/package-catalog.md), [G40](../research/package-catalog.md), [G57](../research/package-catalog.md), [G60](../research/package-catalog.md), [G61](../research/package-catalog.md).
Inherited theory: P04, P18, P25 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-SEC-05

**Protect the recovery and version stores.**

Status: **open**. Route: Capability broker plus OS isolation and supply-chain controls.

C trace: `SEC-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Separate authority to propose code from authority to corrupt retained history, activation records, acceptance rules, or fallback artifacts.

Prerequisites: `GO-SEC-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Separate authoritative, release and backup stores from worker writable mounts.
- [ ] Verify release/backup integrity and restrict deletion/retention authority.

Acceptance evidence to produce:

- [ ] A self-editing candidate cannot destroy both active state and independent recovery closure.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-SEC-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G26](../research/package-catalog.md), [G27](../research/package-catalog.md), [G37](../research/package-catalog.md), [G38](../research/package-catalog.md), [G39](../research/package-catalog.md), [G40](../research/package-catalog.md), [G57](../research/package-catalog.md), [G60](../research/package-catalog.md), [G61](../research/package-catalog.md).
Inherited theory: P04, P18, P25 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-SEC-06

**Apply Go ownership/race checks and native memory-safety verification.**

Status: **open**. Route: Capability broker plus OS isolation and supply-chain controls.

C trace: `SEC-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Use sanitizers, fuzzing, bounded parsing, ownership conventions, and targeted static analysis for critical native paths; track unresolved findings.

Prerequisites: `GO-SEC-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Translate C memory-safety tasks into Go race/alias/unsafe audits while retaining native sanitizer coverage.
- [ ] Qualify FFI pointer/callback lifetimes and optional Gobra checks for the small ownership kernel.

Acceptance evidence to produce:

- [ ] Passing Go race tests is not reported as proof of native memory safety or whole-system correctness.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-SEC-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G26](../research/package-catalog.md), [G27](../research/package-catalog.md), [G37](../research/package-catalog.md), [G38](../research/package-catalog.md), [G39](../research/package-catalog.md), [G40](../research/package-catalog.md), [G57](../research/package-catalog.md), [G60](../research/package-catalog.md), [G61](../research/package-catalog.md).
Inherited theory: P04, P18, P25 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-SEC-07

**Define runtime and supply-chain maintenance.**

Status: **open**. Route: Capability broker plus OS isolation and supply-chain controls.

C trace: `SEC-07`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Pin dependencies, record artifact provenance, review update compatibility, and maintain a practical patch/rebuild process for bundled components.

Prerequisites: `GO-SEC-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Pin modules/toolchains/payloads, generate complete SBOMs and define advisory/update response.
- [ ] Test signed metadata, rollback resistance and replacement of vulnerable native helpers.

Acceptance evidence to produce:

- [ ] A release inventory includes translated C and embedded libraries absent from ordinary module listings.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-SEC-07`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G03](../research/package-catalog.md), [G26](../research/package-catalog.md), [G27](../research/package-catalog.md), [G37](../research/package-catalog.md), [G38](../research/package-catalog.md), [G39](../research/package-catalog.md), [G40](../research/package-catalog.md), [G57](../research/package-catalog.md), [G60](../research/package-catalog.md), [G61](../research/package-catalog.md).
Inherited theory: P04, P18, P25 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

