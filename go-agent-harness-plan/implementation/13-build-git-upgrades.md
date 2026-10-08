# Sealed builds, Git projection and whole-system upgrades

Revision 2. **Design and deep todos; all implementation remains open.**

**Integration decision:** Reuse Go/Git primitives; implement dependency closure, version-set compatibility and independent activation.

**API surface to qualify:** Go module/vendor/toolchain controls; go-git storer.CheckAndSetReference; optional libgit2 adapter; immutable version-set manifests and independent supervisor protocol.

## Proposed design

A reproducible build manifest includes source revision, exact Go toolchain/archive digest, target, build tags, CGO settings, compiler/linker flags, module graph, replacements, generated source, native toolchain, environment allowlist and embedded assets. Dependency acquisition is a separate phase with recorded network observations. A sealed phase disables undeclared module/toolchain fetching and runs under actual network/filesystem restriction; environment variables are configuration, not the security boundary. Warm-cache success does not establish an offline build closure.

Git remains an interoperable source/history projection. The authoritative proposal, actor, receipt and authority objects may live in the harness store. Publish projection intents through an outbox keyed to accepted harness revisions. A Git commit can exist before the branch ref advances; treat orphan objects as recoverable projection state. G83 exposes checked reference updates, but a reference's hash returning to an earlier value is still ABA. Track harness generations and serialize/coordinate multi-ref publications; do not assume one checked ref update atomically updates all refs or metadata.

Self-modification produces a candidate version set, never an in-place overwrite of the running broker. A version set pins executable, schemas, provider protocol, query rules/evaluator, database migration state, policy interpreter, embedded assets and restore tools. Compatibility is directional: which reader understands which objects/messages, which writer emits what, and whether mixed versions may coexist. Unknown required fields or semantic changes fail compatibility even when decoding succeeds.

Activation protocol: stage and verify closure; run migration/compatibility checks against a retained snapshot; quiesce or fence affected writers; create a checkpoint; persist activation intent; start candidate under an independent supervisor; perform readiness checks; atomically change active generation; release admitted work. Crashes before/after each point have explicit restart decisions. If a physical migration is irreversible for old readers, rollback requires an old compatible database image or a validated forward repair. Switching the executable alone is insufficient.

The bootstrap/restore path must not depend on starting the broken harness or reading its newest schema through the broken evaluator. Keep a minimal versioned restore reader and complete backup closure on independent storage. A clean-host test supplies only documented prerequisites and archive material. Optional desktop/terminal interfaces are separate closures; a single Go executable does not erase native webview or compiler-worker dependencies.

The algorithms, harness types and acceptance rules above are proposed engineering contracts. Package observations are attributed to the source IDs; they do not establish that this integration already works.

## Implementation tasks

## GDX-073

**Build a sealed Go dependency manifest** — status: open.

**Entry prerequisites:** [GEX-01](../backlog/go-specific.md#gex-01), [GEX-02](../backlog/go-specific.md#gex-02).

**Implementation work:**

- [ ] Record modules, replacements, toolchain, generated/native inputs, environment and assets with immutable digests.
- [ ] Separate acquisition from builds and disable undeclared fetching with both toolchain configuration and sandbox policy.

**Failure cases to exercise:** Auto toolchain download, local replace path, cgo header lookup, generated network input.

**Acceptance gate:**

- [ ] A clean empty-cache build succeeds from the declared closure or names every missing input.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G01 — Go toolchain](https://go.dev/dl/): primary documentation inspected.
- [G87 — Go module reference](https://go.dev/ref/mod): primary API documentation inspected.

## GDX-074

**Implement generation-aware Git projection** — status: open.

**Entry prerequisites:** [GO-GIT-03](../backlog/git.md#go-git-03), [GO-REV-05](../backlog/rev.md#go-rev-05), [GDX-002](../implementation/01-storage-publication.md#gdx-002), [GDX-004](../implementation/01-storage-publication.md#gdx-004).

**Implementation work:**

- [ ] Persist projection intent after harness acceptance and compare expected Git refs before updating them.
- [ ] Track projection generation separately from ref hashes and reconcile objects/ref updates idempotently after crashes.

**Failure cases to exercise:** Ref returns to old hash, object written without ref, external Git writer, stale projection intent.

**Acceptance gate:**

- [ ] ABA refs and duplicate outbox delivery cannot project a superseded revision over a newer one.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G29 — go-git v6](https://github.com/go-git/go-git): primary documentation inspected.
- [G30 — go-git compatibility matrix](https://github.com/go-git/go-git/blob/main/COMPATIBILITY.md): search-discovery; deeper qualification open.
- [G31 — git2go/libgit2](https://github.com/libgit2/git2go): search-discovery; deeper qualification open.
- [G83 — go-git reference storage API](https://pkg.go.dev/github.com/go-git/go-git/v6/plumbing/storer): primary API documentation inspected.

**Inherited theoretical basis:** [P06 — Build Systems à la Carte](https://www.microsoft.com/en-us/research/wp-content/uploads/2018/03/build-systems-final.pdf), [P09 — Incremental Computation with Names](https://research.cs.queensu.ca/home/jana/papers/noma/Hammer15_names.pdf), [P14 — Provenance Semirings](https://www.cs.ucdavis.edu/~green/papers/pods07.pdf), [P20 — Venti: A New Approach to Archival Storage](https://www.usenix.org/legacy/events/fast02/quinlan/quinlan_html/), [P26 — Linearizability: A Correctness Condition for Concurrent Objects](https://www.cs.cmu.edu/~wing/publications/HerlihyWing90.pdf), [P29 — All File Systems Are Not Created Equal: On the Complexity of Crafting Crash-Consistent Applications](https://www.usenix.org/system/files/conference/osdi14/osdi14-paper-pillai.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-075

**Define multi-ref and index coordination** — status: open.

**Entry prerequisites:** [GO-GIT-04](../backlog/git.md#go-git-04), [GO-GIT-06](../backlog/git.md#go-git-06), [GDX-074](../implementation/13-build-git-upgrades.md#gdx-074).

**Implementation work:**

- [ ] Enumerate which refs/index/worktree operations require one logical publication and qualify backend atomicity.
- [ ] Use a broker serialization or explicit staged protocol when the selected Git API cannot atomically cover the required set.

**Failure cases to exercise:** Branch plus tag split, index mismatch, worktree locked, ref update failure halfway.

**Acceptance gate:**

- [ ] Partial Git projection is visible and recoverable without falsely reporting whole-publication success.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G29 — go-git v6](https://github.com/go-git/go-git): primary documentation inspected.
- [G30 — go-git compatibility matrix](https://github.com/go-git/go-git/blob/main/COMPATIBILITY.md): search-discovery; deeper qualification open.
- [G31 — git2go/libgit2](https://github.com/libgit2/git2go): search-discovery; deeper qualification open.
- [G83 — go-git reference storage API](https://pkg.go.dev/github.com/go-git/go-git/v6/plumbing/storer): primary API documentation inspected.

**Inherited theoretical basis:** [P20 — Venti: A New Approach to Archival Storage](https://www.usenix.org/legacy/events/fast02/quinlan/quinlan_html/), [P26 — Linearizability: A Correctness Condition for Concurrent Objects](https://www.cs.cmu.edu/~wing/publications/HerlihyWing90.pdf), [P29 — All File Systems Are Not Created Equal: On the Complexity of Crafting Crash-Consistent Applications](https://www.usenix.org/system/files/conference/osdi14/osdi14-paper-pillai.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-076

**Implement version-set compatibility checks** — status: open.

**Entry prerequisites:** [GO-UPG-01](../backlog/upg.md#go-upg-01), [GO-UPG-02](../backlog/upg.md#go-upg-02), [GDX-073](../implementation/13-build-git-upgrades.md#gdx-073), [GDX-057](../implementation/10-model-tools-schemas.md#gdx-057).

**Implementation work:**

- [ ] Encode directional schema/protocol/evaluator/database/restore compatibility and required capabilities in a signed or authority-approved manifest.
- [ ] Reject unsupported mixed reader/writer sets before migration or admission of new work.

**Failure cases to exercise:** Old actor reader, changed query equality, policy interpreter drift, incompatible provider fields.

**Acceptance gate:**

- [ ] A decoder accepting bytes cannot alone certify semantic compatibility across an upgrade.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G87 — Go module reference](https://go.dev/ref/mod): primary API documentation inspected.
- [G84 — JSON Schema Go compiler](https://pkg.go.dev/github.com/santhosh-tekuri/jsonschema/v6): primary API documentation inspected.

**Inherited theoretical basis:** [P21 — Implementing Linearizability at Large Scale and Low Latency](https://web.stanford.edu/~ouster/cgi-bin/papers/rifl.pdf), [P23 — Kitsune: Efficient, General-purpose Dynamic Software Updating for C](https://www.cs.umd.edu/~mwh/papers/kitsune.pdf), [P24 — Online, Asynchronous Schema Change in F1](https://www.vldb.org/pvldb/vol6/p1045-rae.pdf), [P29 — All File Systems Are Not Created Equal: On the Complexity of Crafting Crash-Consistent Applications](https://www.usenix.org/system/files/conference/osdi14/osdi14-paper-pillai.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-077

**Implement fenced activation and rollback selection** — status: open.

**Entry prerequisites:** [GO-UPG-03](../backlog/upg.md#go-upg-03), [GO-UPG-04](../backlog/upg.md#go-upg-04), [GDX-051](../implementation/09-actor-admission.md#gdx-051), [GDX-076](../implementation/13-build-git-upgrades.md#gdx-076).

**Implementation work:**

- [ ] Persist staged, checkpointed, activation-intent and active-generation transitions under an independent supervisor.
- [ ] Define crash outcomes and database restore requirements for each reversible or irreversible migration.

**Failure cases to exercise:** Crash after migration, candidate fails readiness, two active writers, old binary/new schema.

**Acceptance gate:**

- [ ] Restart always selects a complete compatible version set; binary rollback cannot open an incompatible migrated store.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G41 — os/exec](https://pkg.go.dev/os/exec): primary documentation inspected.
- [G67 — Turso v0.8.2 driver implementation](https://github.com/tursodatabase/turso/blob/bindings/go/v0.8.2/bindings/go/driver_db.go): pinned implementation sections inspected.
- [G87 — Go module reference](https://go.dev/ref/mod): primary API documentation inspected.

**Inherited theoretical basis:** [P09 — Incremental Computation with Names](https://research.cs.queensu.ca/home/jana/papers/noma/Hammer15_names.pdf), [P18 — CETS: Compiler-Enforced Temporal Safety for C](https://acg.cis.upenn.edu/papers/ismm10_cets.pdf), [P23 — Kitsune: Efficient, General-purpose Dynamic Software Updating for C](https://www.cs.umd.edu/~mwh/papers/kitsune.pdf), [P24 — Online, Asynchronous Schema Change in F1](https://www.vldb.org/pvldb/vol6/p1045-rae.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-078

**Prove clean-host restoration closure** — status: open.

**Entry prerequisites:** [GO-UPG-06](../backlog/upg.md#go-upg-06), [GO-UPG-07](../backlog/upg.md#go-upg-07), [GDX-006](../implementation/01-storage-publication.md#gdx-006), [GDX-077](../implementation/13-build-git-upgrades.md#gdx-077).

**Implementation work:**

- [ ] Package bootstrap reader, decoders, database/object backups, journal positions, manifests and required native payloads.
- [ ] Restore on an empty host/profile and verify heads, pending effects, authority revalidation and independent recovery commands.

**Failure cases to exercise:** Lost local disk, missing decoder, incomplete backup roots, unavailable original service.

**Acceptance gate:**

- [ ] Recovery does not require the original cache, live harness, local revision store or unavailable signing identity.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G21 — Turso Go driver](https://pkg.go.dev/turso.tech/database/tursogo): primary documentation inspected.
- [G25 — zombiezen SQLite](https://pkg.go.dev/zombiezen.com/go/sqlite): search-discovery; deeper qualification open.
- [G87 — Go module reference](https://go.dev/ref/mod): primary API documentation inspected.

**Inherited theoretical basis:** [P20 — Venti: A New Approach to Archival Storage](https://www.usenix.org/legacy/events/fast02/quinlan/quinlan_html/), [P22 — Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](https://www.usenix.org/system/files/osdi22-sethi.pdf), [P29 — All File Systems Are Not Created Equal: On the Complexity of Crafting Crash-Consistent Applications](https://www.usenix.org/system/files/conference/osdi14/osdi14-paper-pillai.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.
