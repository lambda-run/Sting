# Sandbox backends and actor placement

7 Go counterparts; all implementation work remains open.

## Workstream contract

A sandbox backend implements capabilities and lifecycle, not just Start/Stop. The Go SDK controls external runtime components whose versions and host prerequisites remain explicit. Placement groups actors by trust, resource and latency policy; it must not imply one VM per actor unless measurements justify that choice.

Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).

## GO-VM-01

**Define the sandbox backend contract.**

Status: **open**. Route: Firecracker/Podman adapters; explicit experimental comparisons.

C trace: `VM-01`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Standardize create, launch, exec, stop, resource accounting, filesystem attachment, network policy, cleanup, and optional snapshot/restore.

Prerequisites: `GO-REV-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define backend methods for prepare, start, exec, inspect, signal, snapshot, destroy and settlement.
- [ ] Negotiate filesystem/network/device/resource features and explicit unsupported states.

Acceptance evidence to produce:

- [ ] A requested isolation guarantee cannot disappear behind a common interface.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-VM-01`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G28](../research/package-catalog.md), [G37](../research/package-catalog.md), [G38](../research/package-catalog.md), [G39](../research/package-catalog.md), [G40](../research/package-catalog.md), [G41](../research/package-catalog.md).
Inherited theory: P16, P22, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-VM-02

**Check platform prerequisites.**

Status: **open**. Route: Firecracker/Podman adapters; explicit experimental comparisons.

C trace: `VM-02`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Document KVM and host requirements for Firecracker, container/runtime requirements for Podman, and supported smol machines configurations.

Prerequisites: `GO-VM-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Check KVM, namespaces, cgroups, privileges, kernel ABI and runtime versions before admission.
- [ ] Record host facts in the execution manifest and distinguish unavailable from misconfigured.

Acceptance evidence to produce:

- [ ] Unsupported hosts receive a precise failure rather than an insecure automatic fallback.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-VM-02`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G28](../research/package-catalog.md), [G37](../research/package-catalog.md), [G38](../research/package-catalog.md), [G39](../research/package-catalog.md), [G40](../research/package-catalog.md), [G41](../research/package-catalog.md).
Inherited theory: P16, P22, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-VM-03

**Build a Firecracker evaluation backend.**

Status: **open**. Route: Firecracker/Podman adapters; explicit experimental comparisons.

C trace: `VM-03`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Create a minimal guest image, configure appropriate jailer/host controls, broker I/O, enforce limits, and measure total guest plus VMM costs.

Prerequisites: `GO-VM-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Wrap the Firecracker SDK with VMM/jailer/guest artifact pinning and bounded boot/cleanup.
- [ ] Restrict network/volume setup through a privileged host broker where required.

Acceptance evidence to produce:

- [ ] Crash or timeout during VM creation leaves no unowned tap, process, mount or disk lease.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-VM-03`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G28](../research/package-catalog.md), [G37](../research/package-catalog.md), [G38](../research/package-catalog.md), [G39](../research/package-catalog.md), [G40](../research/package-catalog.md), [G41](../research/package-catalog.md).
Inherited theory: P16, P22, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-VM-04

**Build a Podman comparison backend.**

Status: **open**. Route: Firecracker/Podman adapters; explicit experimental comparisons.

C trace: `VM-04`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Choose rootless operation where viable, constrain mounts/network/resources, and document the host-kernel trust boundary.

Prerequisites: `GO-VM-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Wrap current Podman bindings with restricted service access and exact API/runtime pairing.
- [ ] Compare rootless containers, resource limits and descendant cleanup under the same workloads.

Acceptance evidence to produce:

- [ ] Container measurements include image/service closure and do not claim VM-equivalent isolation.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-VM-04`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G28](../research/package-catalog.md), [G37](../research/package-catalog.md), [G38](../research/package-catalog.md), [G39](../research/package-catalog.md), [G40](../research/package-catalog.md), [G41](../research/package-catalog.md).
Inherited theory: P16, P22, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-VM-05

**Evaluate smol machines.**

Status: **open**. Route: Firecracker/Podman adapters; explicit experimental comparisons.

C trace: `VM-05`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Measure branching, checkpoint/restore, incremental memory/disk, pauses, and platform constraints on the same workload. Prepare questions for the founder without sending messages.

Prerequisites: `GO-VM-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Identify the exact Small Machines product, API, license and execution assumptions.
- [ ] Build a comparable backend only after the service/runtime contract is inspected.

Acceptance evidence to produce:

- [ ] No capability or footprint claim is inferred from the founder encounter or product name.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-VM-05`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G28](../research/package-catalog.md), [G37](../research/package-catalog.md), [G38](../research/package-catalog.md), [G39](../research/package-catalog.md), [G40](../research/package-catalog.md), [G41](../research/package-catalog.md).
Inherited theory: P16, P22, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-VM-06

**Choose actor placement policies.**

Status: **open**. Route: Firecracker/Podman adapters; explicit experimental comparisons.

C trace: `VM-06`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Compare many actors per trust boundary with stronger per-workload isolation; bound scheduling density and noisy-neighbor impact.

Prerequisites: `GO-VM-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Define pooling and placement by trust domain, working-set size, compiler reuse and effect authority.
- [ ] Compare per-actor, per-project and shared worker placement with isolation-aware quotas.

Acceptance evidence to produce:

- [ ] Cross-tenant reuse cannot leak source, credentials or stale snapshot state.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-VM-06`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G28](../research/package-catalog.md), [G37](../research/package-catalog.md), [G38](../research/package-catalog.md), [G39](../research/package-catalog.md), [G40](../research/package-catalog.md), [G41](../research/package-catalog.md).
Inherited theory: P16, P22, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

## GO-VM-07

**Validate cleanup and snapshot assumptions.**

Status: **open**. Route: Firecracker/Podman adapters; explicit experimental comparisons.

C trace: `VM-07`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.

> Remove abandoned guests/views, reconcile external connections on restore, protect secrets in snapshots, and record version/CPU/OS compatibility requirements.

Prerequisites: `GO-VM-01`. These are minimum entry dependencies; the original contract and named acceptance gates still apply.

Go implementation work:

- [ ] Test partial startup, orphan descendants, guest snapshots and restored network credentials.
- [ ] Fence snapshot-restored generations before enabling any host effects.

Acceptance evidence to produce:

- [ ] Restoring a VM cannot resurrect a revoked grant or duplicate an unsettled operation.

Deliverable: a versioned design/implementation change and evidence record keyed by `GO-VM-07`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.

Package/source inputs: [G28](../research/package-catalog.md), [G37](../research/package-catalog.md), [G38](../research/package-catalog.md), [G39](../research/package-catalog.md), [G40](../research/package-catalog.md), [G41](../research/package-catalog.md).
Inherited theory: P16, P22, P30 in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).

