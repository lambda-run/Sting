# Managed files, FUSE and enforceable isolation

Revision 2. **Design and deep todos; all implementation remains open.**

**Integration decision:** Wrap os.Root and platform sandbox APIs; keep authority in the broker; qualify Firecracker/Podman separately.

**API surface to qualify:** os.OpenRoot/Root operations where supported; go-fuse handles and mount lifecycle; Landlock strict configuration; Firecracker/Podman control APIs and process supervisor.

## Proposed design

Managed AST/document objects are authoritative revisions, not writable paths. A workspace projection maps a pinned snapshot into readable files and routes authorized edits back through proposals. Raw tool writes go to an attempt-owned overlay whose diff is imported and validated before publication. A protected object must not become writable through an alternate mount, hardlink, inherited descriptor, provider callback or Git checkout path. FUSE is a projection interface, not the sole security boundary.

Give each open projected file a snapshot/handle generation and defined read consistency. A writable temporary handle owns a private buffer/overlay; close or flush produces a candidate operation under its original authority epoch. Revoking a grant fences acceptance even if the process retains a descriptor. Rename/unlink semantics operate on projection entries and cannot directly replace authoritative objects. Hardlinks, symlinks, executable bits, special files, extended attributes and filesystem case/normalization each require explicit policy and import behavior.

os.Root supplies useful descriptor-relative path confinement [G71](https://go.dev/blog/osroot), but mount topology and existing file descriptors remain part of the threat model. Validate the actual filesystem profile instead of treating path normalization as isolation. Landlock's optional BestEffort behavior [G72](https://pkg.go.dev/github.com/landlock-lsm/go-landlock/landlock) is inappropriate where the profile requires enforcement. Require the selected rights/ABI to be active or refuse untrusted execution. Apply restrictions at a lifecycle point consistent with thread/process inheritance; qualify native initializers and child creation paths.

Isolation profiles are distinct: local restricted process, rootless container, microVM and browser worker/Wasm. Firecracker and Podman supply different kernel, privilege and startup contracts. Pin guest image/kernel, writable overlay, network policy, credentials, device exposure and syscall policy. Broker access remains narrow across all profiles; do not pass host Git credentials or database handles into a guest simply because the process is isolated.

Creation and cleanup form a durable resource journal: reserve ID, record desired resources, create, verify, activate, revoke, stop, reap, confirm disposal. Reconcile orphan mounts, tap devices, cgroups, guest disks and process groups after crashes. A cleanup failure quarantines affected paths/IDs and remains visible. Test the claim 'cannot break the active core' as broker/restore invariants, not as an absolute claim about all kernels or native code.

The algorithms, harness types and acceptance rules above are proposed engineering contracts. Package observations are attributed to the source IDs; they do not establish that this integration already works.

## Implementation tasks

## GDX-061

**Implement revision-backed workspace projection** — status: open.

**Entry prerequisites:** [GO-VFS-01](../backlog/vfs.md#go-vfs-01), [GO-VFS-06](../backlog/vfs.md#go-vfs-06), [GDX-015](../implementation/03-go-analysis-edit-engine.md#gdx-015), [GDX-004](../implementation/01-storage-publication.md#gdx-004).

**Implementation work:**

- [ ] Define path-to-object mappings, snapshot read consistency and attempt-owned writable overlays.
- [ ] Import writes as preimage-checked transformation proposals with current authority and receipt validation.

**Failure cases to exercise:** Alternate path, stale snapshot handle, overwrite via rename, raw Git checkout.

**Acceptance gate:**

- [ ] No raw file write directly mutates accepted managed objects.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G32 — go-fuse](https://github.com/hanwen/go-fuse): primary documentation inspected.
- [G71 — Traversal-resistant Go file access](https://go.dev/blog/osroot): primary API documentation inspected.

**Inherited theoretical basis:** [P25 — Macaroons: Cookies with Contextual Caveats for Decentralized Authorization in the Cloud](https://theory.stanford.edu/~ataly/Papers/macaroons.pdf), [P29 — All File Systems Are Not Created Equal: On the Complexity of Crafting Crash-Consistent Applications](https://www.usenix.org/system/files/conference/osdi14/osdi14-paper-pillai.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-062

**Define FUSE handle and filesystem edge semantics** — status: open.

**Entry prerequisites:** [GO-VFS-03](../backlog/vfs.md#go-vfs-03), [GO-VFS-04](../backlog/vfs.md#go-vfs-04), [GDX-061](../implementation/11-filesystems-sandboxes.md#gdx-061).

**Implementation work:**

- [ ] Version open handles and specify flush/close/rename/unlink behavior plus symlink/hardlink/xattr policy.
- [ ] Preserve per-handle authority lineage while fencing publication after revocation or attempt replacement.

**Failure cases to exercise:** Hardlink alias, unlink-open file, delayed flush, case-fold collision.

**Acceptance gate:**

- [ ] A stale descriptor cannot publish into a newer run, and unsupported filesystem features fail explicitly.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G32 — go-fuse](https://github.com/hanwen/go-fuse): primary documentation inspected.

**Inherited theoretical basis:** [P25 — Macaroons: Cookies with Contextual Caveats for Decentralized Authorization in the Cloud](https://theory.stanford.edu/~ataly/Papers/macaroons.pdf), [P29 — All File Systems Are Not Created Equal: On the Complexity of Crafting Crash-Consistent Applications](https://www.usenix.org/system/files/conference/osdi14/osdi14-paper-pillai.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-063

**Qualify os.Root and filesystem boundaries** — status: open.

**Entry prerequisites:** [GO-VFS-05](../backlog/vfs.md#go-vfs-05), [GO-SEC-04](../backlog/sec.md#go-sec-04), [GDX-061](../implementation/11-filesystems-sandboxes.md#gdx-061).

**Implementation work:**

- [ ] Use descriptor-relative APIs for supported operations and document unsupported operations requiring a broker alternative.
- [ ] Exercise symlink replacement, mount crossings, inherited descriptors and concurrent rename against each supported OS/filesystem.

**Failure cases to exercise:** Mount substitution, magic link, inherited writable descriptor, platform API gap.

**Acceptance gate:**

- [ ] Path confinement claims match the observed profile and do not imply a mount or process isolation boundary.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G71 — Traversal-resistant Go file access](https://go.dev/blog/osroot): primary API documentation inspected.

**Inherited theoretical basis:** [P04 — The Instruction Hierarchy: Training LLMs to Prioritize Privileged Instructions](https://arxiv.org/html/2404.13208v1), [P18 — CETS: Compiler-Enforced Temporal Safety for C](https://acg.cis.upenn.edu/papers/ismm10_cets.pdf), [P25 — Macaroons: Cookies with Contextual Caveats for Decentralized Authorization in the Cloud](https://theory.stanford.edu/~ataly/Papers/macaroons.pdf), [P29 — All File Systems Are Not Created Equal: On the Complexity of Crafting Crash-Consistent Applications](https://www.usenix.org/system/files/conference/osdi14/osdi14-paper-pillai.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-064

**Enforce mandatory Landlock rights** — status: open.

**Entry prerequisites:** [GO-SEC-01](../backlog/sec.md#go-sec-01), [GO-SEC-04](../backlog/sec.md#go-sec-04), [GDX-063](../implementation/11-filesystems-sandboxes.md#gdx-063).

**Implementation work:**

- [ ] Map each profile's mandatory restrictions to available kernel ABI/rights and reject unavailable enforcement.
- [ ] Validate installation timing, thread/process inheritance and child/native-initializer behavior without BestEffort success masking failure.

**Failure cases to exercise:** Old kernel, unsupported network right, multithreaded startup, zero effective rules.

**Acceptance gate:**

- [ ] Untrusted execution never starts with weaker restrictions than its declared mandatory profile.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G40 — Go Landlock](https://github.com/landlock-lsm/go-landlock): primary documentation inspected.
- [G72 — Go Landlock enforcement API](https://pkg.go.dev/github.com/landlock-lsm/go-landlock/landlock): primary API documentation inspected.

**Inherited theoretical basis:** [P04 — The Instruction Hierarchy: Training LLMs to Prioritize Privileged Instructions](https://arxiv.org/html/2404.13208v1), [P18 — CETS: Compiler-Enforced Temporal Safety for C](https://acg.cis.upenn.edu/papers/ismm10_cets.pdf), [P25 — Macaroons: Cookies with Contextual Caveats for Decentralized Authorization in the Cloud](https://theory.stanford.edu/~ataly/Papers/macaroons.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-065

**Specify microVM and container resource closures** — status: open.

**Entry prerequisites:** [GO-VM-03](../backlog/vm.md#go-vm-03), [GO-VM-04](../backlog/vm.md#go-vm-04), [GDX-064](../implementation/11-filesystems-sandboxes.md#gdx-064), [GDX-050](../implementation/09-actor-admission.md#gdx-050).

**Implementation work:**

- [ ] Define Firecracker and Podman manifests covering images, kernels, mounts, network, devices, users and broker channels.
- [ ] Qualify startup/termination, host privilege and disk/memory costs independently for each profile.

**Failure cases to exercise:** Writable host mount, unexpected network, guest disk exhaustion, unavailable virtualization.

**Acceptance gate:**

- [ ] A container result cannot be used as evidence for a microVM guarantee or browser capability.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G37 — Firecracker Go SDK](https://github.com/firecracker-microvm/firecracker-go-sdk): primary documentation inspected.
- [G38 — Podman Go bindings](https://github.com/podman-container-tools/podman/blob/main/pkg/bindings/README.md): primary documentation inspected.

**Inherited theoretical basis:** [P16 — Resource Containers: A New Facility for Resource Management in Server Systems](https://www.usenix.org/events/osdi99/full_papers/banga/banga.pdf), [P22 — Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](https://www.usenix.org/system/files/osdi22-sethi.pdf), [P30 — Scientific Benchmarking of Parallel Computing Systems: Twelve Ways to Tell the Masses When Reporting Performance Results](https://htor.ethz.ch/publications/img/hoefler-scientific-benchmarking.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-066

**Implement crash-reconciled sandbox cleanup** — status: open.

**Entry prerequisites:** [GO-VM-07](../backlog/vm.md#go-vm-07), [GO-OPS-06](../backlog/ops.md#go-ops-06), [GDX-011](../implementation/02-ffi-worker-ownership.md#gdx-011), [GDX-065](../implementation/11-filesystems-sandboxes.md#gdx-065).

**Implementation work:**

- [ ] Journal resource creation and ownership before activation, then fence and dispose resources through idempotent transitions.
- [ ] Reconcile orphan process groups, mounts, guest disks and network resources after broker/worker crashes.

**Failure cases to exercise:** Crash during mount, failed unmount, orphan child, reused resource ID.

**Acceptance gate:**

- [ ] Each created resource is active under one owner, disposed, or quarantined with a bounded recovery path.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G37 — Firecracker Go SDK](https://github.com/firecracker-microvm/firecracker-go-sdk): primary documentation inspected.
- [G38 — Podman Go bindings](https://github.com/podman-container-tools/podman/blob/main/pkg/bindings/README.md): primary documentation inspected.
- [G41 — os/exec](https://pkg.go.dev/os/exec): primary documentation inspected.

**Inherited theoretical basis:** [P16 — Resource Containers: A New Facility for Resource Management in Server Systems](https://www.usenix.org/events/osdi99/full_papers/banga/banga.pdf), [P18 — CETS: Compiler-Enforced Temporal Safety for C](https://acg.cis.upenn.edu/papers/ismm10_cets.pdf), [P21 — Implementing Linearizability at Large Scale and Low Latency](https://web.stanford.edu/~ouster/cgi-bin/papers/rifl.pdf), [P22 — Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](https://www.usenix.org/system/files/osdi22-sethi.pdf), [P30 — Scientific Benchmarking of Parallel Computing Systems: Twelve Ways to Tell the Masses When Reporting Performance Results](https://htor.ethz.ch/publications/img/hoefler-scientific-benchmarking.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.
