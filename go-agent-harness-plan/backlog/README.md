# Go implementation backlog

**431 open tasks: 299 explicit C counterparts, 48 initial Go tasks and 84 deeper implementation tasks.** Each contains retained scope, Go work, minimum prerequisites, acceptance evidence and research references. Dependencies below are entry prerequisites, not permission to omit later semantic acceptance gates.

| Workstream | Tasks | File |
|---|---:|---|
| REV — Revisioned objects, tasks and evidence | 10 | [rev.md](rev.md) |
| MD — Markdown documents and semantic retrieval | 10 | [md.md](md.md) |
| OBJ — Constrained managed objects and Niwa-inspired views | 12 | [obj.md](obj.md) |
| FND — Product scope, targets and budgets | 8 | [fnd.md](fnd.md) |
| REF — Comparison materials and failure reproduction | 5 | [ref.md](ref.md) |
| BLD — Go builds, modules and reproducibility | 8 | [bld.md](bld.md) |
| ACT — Actors and resumable frames | 9 | [act.md](act.md) |
| MSG — Messages, delegation and conflict protocols | 8 | [msg.md](msg.md) |
| HST — Host interfaces and model adapters | 8 | [hst.md](hst.md) |
| STA — Durability, checkpoints and replay | 8 | [sta.md](sta.md) |
| TDB — Turso Go storage integration | 8 | [tdb.md](tdb.md) |
| LNG — Multilanguage rich providers | 12 | [lng.md](lng.md) |
| CMP — C and Go compiler relationships | 12 | [cmp.md](cmp.md) |
| CTR — Component ownership and effect contracts | 7 | [ctr.md](ctr.md) |
| GIT — Git projection and history interoperability | 7 | [git.md](git.md) |
| TXN — Concurrent semantic transactions | 9 | [txn.md](txn.md) |
| VFS — Workspace projections and FUSE | 6 | [vfs.md](vfs.md) |
| RCV — Supervision, activation and repair | 9 | [rcv.md](rcv.md) |
| EVO — Self-modification and experiments | 7 | [evo.md](evo.md) |
| SEC — Go and native security boundaries | 7 | [sec.md](sec.md) |
| VM — Sandbox backends and actor placement | 7 | [vm.md](vm.md) |
| WEB — Browser-local Go execution and UI | 8 | [web.md](web.md) |
| OBS — Inspection, tracing and replay | 6 | [obs.md](obs.md) |
| PRF — Footprint, builds and useful throughput | 10 | [prf.md](prf.md) |
| VAL — Protocol, language and fault validation | 9 | [val.md](val.md) |
| REL — Packaging, operations and contributor docs | 6 | [rel.md](rel.md) |
| DEM — Evidence-backed demonstrations | 6 | [dem.md](dem.md) |
| CTX — Revisioned model context assembly | 7 | [ctx.md](ctx.md) |
| QRY — Incremental semantic query engine | 7 | [qry.md](qry.md) |
| IDN — Identity and cross-representation correspondence | 7 | [idn.md](idn.md) |
| XFM — Transformation composition and reconciliation | 7 | [xfm.md](xfm.md) |
| PLN — Executable planning and evidence-bound completion | 7 | [pln.md](pln.md) |
| LIV — System-wide liveness and resource ownership | 7 | [liv.md](liv.md) |
| MEM — Go ownership and physical representation | 7 | [mem.md](mem.md) |
| OPS — Complete model and tool operation lifecycles | 7 | [ops.md](ops.md) |
| UPG — Version-set compatibility and disaster restore | 7 | [upg.md](upg.md) |
| HUM — Trust provenance and human control | 7 | [hum.md](hum.md) |
| SPC — Executable combined-system specifications | 7 | [spc.md](spc.md) |
| GEX — Additional Go-specific work | 48 | [go-specific.md](go-specific.md) |

## Task index

| Go task | C obligation | Title |
|---|---|---|
| [GO-REV-01](rev.md#go-rev-01) | REV-01 | Specify canonical identities and immutable revisions. |
| [GO-REV-02](rev.md#go-rev-02) | REV-02 | Model task definitions and plan snapshots. |
| [GO-REV-03](rev.md#go-rev-03) | REV-03 | Define build and attempt input manifests. |
| [GO-REV-04](rev.md#go-rev-04) | REV-04 | Implement evidence-bound completion. |
| [GO-REV-05](rev.md#go-rev-05) | REV-05 | Publish coordinated revisions through one commit protocol. |
| [GO-REV-06](rev.md#go-rev-06) | REV-06 | Revalidate dependencies and govern evidence reuse. |
| [GO-REV-07](rev.md#go-rev-07) | REV-07 | Separate historical replay from current authority. |
| [GO-REV-08](rev.md#go-rev-08) | REV-08 | Bound history and protect reachable revisions. |
| [GO-REV-09](rev.md#go-rev-09) | REV-09 | Import and expose revision-aware planning views. |
| [GO-REV-10](rev.md#go-rev-10) | REV-10 | Validate task races replay and reuse. |
| [GO-MD-01](md.md#go-md-01) | MD-01 | Define Markdown document classes and dialect. |
| [GO-MD-02](md.md#go-md-02) | MD-02 | Evaluate Markdown tooling against the rich editing contract. |
| [GO-MD-03](md.md#go-md-03) | MD-03 | Preserve source and establish node identity. |
| [GO-MD-04](md.md#go-md-04) | MD-04 | Build the typed knowledge and code graph. |
| [GO-MD-05](md.md#go-md-05) | MD-05 | Enforce documentation through prompts tools and transitions. |
| [GO-MD-06](md.md#go-md-06) | MD-06 | Implement structural document editing and conflict handling. |
| [GO-MD-07](md.md#go-md-07) | MD-07 | Require documentation maintenance for relevant changes. |
| [GO-MD-08](md.md#go-md-08) | MD-08 | Implement revision-aware retrieval over nodes. |
| [GO-MD-09](md.md#go-md-09) | MD-09 | Expose portable document views and safe rendering. |
| [GO-MD-10](md.md#go-md-10) | MD-10 | Validate document correctness search and footprint. |
| [GO-OBJ-01](obj.md#go-obj-01) | OBJ-01 | Pin and inspect Niwa. |
| [GO-OBJ-02](obj.md#go-obj-02) | OBJ-02 | Classify managed objects and choose authority. |
| [GO-OBJ-03](obj.md#go-obj-03) | OBJ-03 | Define object identities and read receipts. |
| [GO-OBJ-04](obj.md#go-obj-04) | OBJ-04 | Implement constrained object operations. |
| [GO-OBJ-05](obj.md#go-obj-05) | OBJ-05 | Make validation and commit atomic. |
| [GO-OBJ-06](obj.md#go-obj-06) | OBJ-06 | Enforce the absence of direct write paths. |
| [GO-OBJ-07](obj.md#go-obj-07) | OBJ-07 | Preserve source fidelity for managed C. |
| [GO-OBJ-08](obj.md#go-obj-08) | OBJ-08 | Materialize controlled build and export views. |
| [GO-OBJ-09](obj.md#go-obj-09) | OBJ-09 | Integrate filesystem views with object authority. |
| [GO-OBJ-10](obj.md#go-obj-10) | OBJ-10 | Persist actor edit state and conflicts. |
| [GO-OBJ-11](obj.md#go-obj-11) | OBJ-11 | Unify object versions Git history and recovery. |
| [GO-OBJ-12](obj.md#go-obj-12) | OBJ-12 | Validate constraints and usability end to end. |
| [GO-FND-01](fnd.md#go-fnd-01) | FND-01 | Capture the product requirements. |
| [GO-FND-02](fnd.md#go-fnd-02) | FND-02 | Choose the first useful agent task. |
| [GO-FND-03](fnd.md#go-fnd-03) | FND-03 | Write the runtime and tooling boundary. |
| [GO-FND-04](fnd.md#go-fnd-04) | FND-04 | Record supported Go targets and retained C language coverage. |
| [GO-FND-05](fnd.md#go-fnd-05) | FND-05 | Define the versioned identities. |
| [GO-FND-06](fnd.md#go-fnd-06) | FND-06 | Set measurable budgets. |
| [GO-FND-07](fnd.md#go-fnd-07) | FND-07 | Keep an architecture decision log. |
| [GO-FND-08](fnd.md#go-fnd-08) | FND-08 | Set project tracking conventions. |
| [GO-REF-01](ref.md#go-ref-01) | REF-01 | Pin the comparison materials. |
| [GO-REF-02](ref.md#go-ref-02) | REF-02 | Map the component lifecycle. |
| [GO-REF-03](ref.md#go-ref-03) | REF-03 | Reproduce the reported core failure. |
| [GO-REF-04](ref.md#go-ref-04) | REF-04 | Write a capability comparison. |
| [GO-REF-05](ref.md#go-ref-05) | REF-05 | Define comparison workloads. |
| [GO-BLD-01](bld.md#go-bld-01) | BLD-01 | Create the source repository and modules. |
| [GO-BLD-02](bld.md#go-bld-02) | BLD-02 | Create small explicit Go interfaces and shared wire contracts. |
| [GO-BLD-03](bld.md#go-bld-03) | BLD-03 | Implement native and Wasm build targets. |
| [GO-BLD-04](bld.md#go-bld-04) | BLD-04 | Set compiler diagnostics and debug profiles. |
| [GO-BLD-05](bld.md#go-bld-05) | BLD-05 | Record the dependency and license inventory. |
| [GO-BLD-06](bld.md#go-bld-06) | BLD-06 | Emit the build manifest. |
| [GO-BLD-07](bld.md#go-bld-07) | BLD-07 | Make rebuilds incremental and reproducible. |
| [GO-BLD-08](bld.md#go-bld-08) | BLD-08 | Add continuous build checks. |
| [GO-ACT-01](act.md#go-act-01) | ACT-01 | Specify the actor state machine. |
| [GO-ACT-02](act.md#go-act-02) | ACT-02 | Define resumable actor frames. |
| [GO-ACT-03](act.md#go-act-03) | ACT-03 | Implement bounded mailboxes. |
| [GO-ACT-04](act.md#go-act-04) | ACT-04 | Build the scheduler. |
| [GO-ACT-05](act.md#go-act-05) | ACT-05 | Handle asynchronous completions. |
| [GO-ACT-06](act.md#go-act-06) | ACT-06 | Implement deadlines and cancellation. |
| [GO-ACT-07](act.md#go-act-07) | ACT-07 | Account for memory and resources. |
| [GO-ACT-08](act.md#go-act-08) | ACT-08 | Add actor supervision and subagents. |
| [GO-ACT-09](act.md#go-act-09) | ACT-09 | Validate concurrency boundaries. |
| [GO-MSG-01](msg.md#go-msg-01) | MSG-01 | Specify the shared message vocabulary and envelope. |
| [GO-MSG-02](msg.md#go-msg-02) | MSG-02 | Define routing authority identity and causal order. |
| [GO-MSG-03](msg.md#go-msg-03) | MSG-03 | Implement durable inbox transition and outbox processing. |
| [GO-MSG-04](msg.md#go-msg-04) | MSG-04 | Specify subagent request and cancellation lifecycles. |
| [GO-MSG-05](msg.md#go-msg-05) | MSG-05 | Express edit conflicts through the same protocol. |
| [GO-MSG-06](msg.md#go-msg-06) | MSG-06 | Implement bounded subscriptions and model wakeups. |
| [GO-MSG-07](msg.md#go-msg-07) | MSG-07 | Generate Go message types and cross-language protocol validators. |
| [GO-MSG-08](msg.md#go-msg-08) | MSG-08 | Validate transports failures and coordination cost. |
| [GO-HST-01](hst.md#go-hst-01) | HST-01 | Specify the host capability interface. |
| [GO-HST-02](hst.md#go-hst-02) | HST-02 | Implement one model adapter. |
| [GO-HST-03](hst.md#go-hst-03) | HST-03 | Harden stream and message parsing. |
| [GO-HST-04](hst.md#go-hst-04) | HST-04 | Build tool dispatch and validation. |
| [GO-HST-05](hst.md#go-hst-05) | HST-05 | Implement authenticated transport. |
| [GO-HST-06](hst.md#go-hst-06) | HST-06 | Create a controlled model and tool backend. |
| [GO-HST-07](hst.md#go-hst-07) | HST-07 | Define capability revocation and cleanup. |
| [GO-HST-08](hst.md#go-hst-08) | HST-08 | Set context and cost budgets. |
| [GO-STA-01](sta.md#go-sta-01) | STA-01 | Specify the event and checkpoint formats. |
| [GO-STA-02](sta.md#go-sta-02) | STA-02 | Implement durable append and recovery. |
| [GO-STA-03](sta.md#go-sta-03) | STA-03 | Serialize frames and mailboxes. |
| [GO-STA-04](sta.md#go-sta-04) | STA-04 | Record effect intent and settlement. |
| [GO-STA-05](sta.md#go-sta-05) | STA-05 | Implement duplicate suppression and reconciliation. |
| [GO-STA-06](sta.md#go-sta-06) | STA-06 | Capture consistent checkpoints. |
| [GO-STA-07](sta.md#go-sta-07) | STA-07 | Implement schema migrations. |
| [GO-STA-08](sta.md#go-sta-08) | STA-08 | Define retention and replay boundaries. |
| [GO-TDB-01](tdb.md#go-tdb-01) | TDB-01 | Pin the Turso engine, Go driver and native ABI closure. |
| [GO-TDB-02](tdb.md#go-tdb-02) | TDB-02 | Implement a narrow Go storage adapter. |
| [GO-TDB-03](tdb.md#go-tdb-03) | TDB-03 | Design the versioned object and compiler schema. |
| [GO-TDB-04](tdb.md#go-tdb-04) | TDB-04 | Integrate database progress with actors. |
| [GO-TDB-05](tdb.md#go-tdb-05) | TDB-05 | Implement short optimistic commit transactions. |
| [GO-TDB-06](tdb.md#go-tdb-06) | TDB-06 | Connect database durability to recovery and artifacts. |
| [GO-TDB-07](tdb.md#go-tdb-07) | TDB-07 | Preserve authority and support both host profiles. |
| [GO-TDB-08](tdb.md#go-tdb-08) | TDB-08 | Benchmark and validate the integration. |
| [GO-LNG-01](lng.md#go-lng-01) | LNG-01 | Define the shared Go analysis port and C-compatible protocol. |
| [GO-LNG-02](lng.md#go-lng-02) | LNG-02 | Specify versioned language packs. |
| [GO-LNG-03](lng.md#go-lng-03) | LNG-03 | Prototype rich JS tooling behind the Go provider interface. |
| [GO-LNG-04](lng.md#go-lng-04) | LNG-04 | Define shared graph facts and identity mappings. |
| [GO-LNG-05](lng.md#go-lng-05) | LNG-05 | Schedule isolated reusable analysis workers. |
| [GO-LNG-06](lng.md#go-lng-06) | LNG-06 | Build the language-server adapter. |
| [GO-LNG-07](lng.md#go-lng-07) | LNG-07 | Evaluate native rich syntax and semantic providers. |
| [GO-LNG-08](lng.md#go-lng-08) | LNG-08 | Support embedded languages and generated source. |
| [GO-LNG-09](lng.md#go-lng-09) | LNG-09 | Implement language-specific edit recipes and validation. |
| [GO-LNG-10](lng.md#go-lng-10) | LNG-10 | Compare rich native and browser execution profiles. |
| [GO-LNG-11](lng.md#go-lng-11) | LNG-11 | Define complete rich tooling acceptance coverage. |
| [GO-LNG-12](lng.md#go-lng-12) | LNG-12 | Validate correctness concurrency and resource cost. |
| [GO-CMP-01](cmp.md#go-cmp-01) | CMP-01 | Choose the compiler integration boundary. |
| [GO-CMP-02](cmp.md#go-cmp-02) | CMP-02 | Ingest compilation configuration. |
| [GO-CMP-03](cmp.md#go-cmp-03) | CMP-03 | Index tokens macros and source locations. |
| [GO-CMP-04](cmp.md#go-cmp-04) | CMP-04 | Build the typed symbol index. |
| [GO-CMP-05](cmp.md#go-cmp-05) | CMP-05 | Implement structural edit operations. |
| [GO-CMP-06](cmp.md#go-cmp-06) | CMP-06 | Build dependency and impact queries. |
| [GO-CMP-07](cmp.md#go-cmp-07) | CMP-07 | Connect AST analysis to control flow and IR. |
| [GO-CMP-08](cmp.md#go-cmp-08) | CMP-08 | Link executable failures to source versions. |
| [GO-CMP-09](cmp.md#go-cmp-09) | CMP-09 | Implement incremental invalidation. |
| [GO-CMP-10](cmp.md#go-cmp-10) | CMP-10 | Sandbox compiler workers and bound analysis. |
| [GO-CMP-11](cmp.md#go-cmp-11) | CMP-11 | Prototype AST generated actor frames. |
| [GO-CMP-12](cmp.md#go-cmp-12) | CMP-12 | Define controlled IR transformations. |
| [GO-CTR-01](ctr.md#go-ctr-01) | CTR-01 | Define component descriptors. |
| [GO-CTR-02](ctr.md#go-ctr-02) | CTR-02 | Define ownership contracts. |
| [GO-CTR-03](ctr.md#go-ctr-03) | CTR-03 | Define effect declarations. |
| [GO-CTR-04](ctr.md#go-ctr-04) | CTR-04 | Validate reactive dependencies. |
| [GO-CTR-05](ctr.md#go-ctr-05) | CTR-05 | Implement resource lifecycle tracking. |
| [GO-CTR-06](ctr.md#go-ctr-06) | CTR-06 | Link descriptors to source and runtime evidence. |
| [GO-CTR-07](ctr.md#go-ctr-07) | CTR-07 | Define unknown-analysis behavior. |
| [GO-GIT-01](git.md#go-git-01) | GIT-01 | Qualify Go Git integration behind a narrow projection interface. |
| [GO-GIT-02](git.md#go-git-02) | GIT-02 | Define version namespaces and lifecycle. |
| [GO-GIT-03](git.md#go-git-03) | GIT-03 | Create immutable candidate snapshots. |
| [GO-GIT-04](git.md#go-git-04) | GIT-04 | Implement conditional publication. |
| [GO-GIT-05](git.md#go-git-05) | GIT-05 | Version artifacts and evidence. |
| [GO-GIT-06](git.md#go-git-06) | GIT-06 | Preserve fallback history. |
| [GO-GIT-07](git.md#go-git-07) | GIT-07 | Design storage retention and maintenance. |
| [GO-TXN-01](txn.md#go-txn-01) | TXN-01 | Define the edit transaction protocol. |
| [GO-TXN-02](txn.md#go-txn-02) | TXN-02 | Give each actor a stable working snapshot. |
| [GO-TXN-03](txn.md#go-txn-03) | TXN-03 | Track observed and inferred dependencies. |
| [GO-TXN-04](txn.md#go-txn-04) | TXN-04 | Expose edit intent and overlap notifications. |
| [GO-TXN-05](txn.md#go-txn-05) | TXN-05 | Detect textual structural and contract conflicts. |
| [GO-TXN-06](txn.md#go-txn-06) | TXN-06 | Build optimistic validation and rebase. |
| [GO-TXN-07](txn.md#go-txn-07) | TXN-07 | Create reconciliation tasks. |
| [GO-TXN-08](txn.md#go-txn-08) | TXN-08 | Handle contention and failures. |
| [GO-TXN-09](txn.md#go-txn-09) | TXN-09 | Validate semantic conflict fixtures. |
| [GO-VFS-01](vfs.md#go-vfs-01) | VFS-01 | Define a backend-neutral workspace API. |
| [GO-VFS-02](vfs.md#go-vfs-02) | VFS-02 | Implement the initial private workspace backend. |
| [GO-VFS-03](vfs.md#go-vfs-03) | VFS-03 | Prototype the FUSE adapter. |
| [GO-VFS-04](vfs.md#go-vfs-04) | VFS-04 | Handle real editor and compiler behavior. |
| [GO-VFS-05](vfs.md#go-vfs-05) | VFS-05 | Enforce view and path boundaries. |
| [GO-VFS-06](vfs.md#go-vfs-06) | VFS-06 | Connect writes to explicit edit commits. |
| [GO-RCV-01](rcv.md#go-rcv-01) | RCV-01 | Implement the external supervisor. |
| [GO-RCV-02](rcv.md#go-rcv-02) | RCV-02 | Specify the activation transaction. |
| [GO-RCV-03](rcv.md#go-rcv-03) | RCV-03 | Use generation fences for operation ownership. |
| [GO-RCV-04](rcv.md#go-rcv-04) | RCV-04 | Implement safe-point handoff. |
| [GO-RCV-05](rcv.md#go-rcv-05) | RCV-05 | Validate state and protocol compatibility. |
| [GO-RCV-06](rcv.md#go-rcv-06) | RCV-06 | Implement failure detection and rollback. |
| [GO-RCV-07](rcv.md#go-rcv-07) | RCV-07 | Make boot and repair idempotent. |
| [GO-RCV-08](rcv.md#go-rcv-08) | RCV-08 | Design supervisor upgrades. |
| [GO-RCV-09](rcv.md#go-rcv-09) | RCV-09 | State the recovery guarantee and limits. |
| [GO-EVO-01](evo.md#go-evo-01) | EVO-01 | Expose version-aware self inspection. |
| [GO-EVO-02](evo.md#go-evo-02) | EVO-02 | Implement failure diagnosis to edit proposals. |
| [GO-EVO-03](evo.md#go-evo-03) | EVO-03 | Run bounded parallel candidate experiments. |
| [GO-EVO-04](evo.md#go-evo-04) | EVO-04 | Separate candidate authorship from evaluation authority. |
| [GO-EVO-05](evo.md#go-evo-05) | EVO-05 | Measure regressions and improvements. |
| [GO-EVO-06](evo.md#go-evo-06) | EVO-06 | Add staged activation and stop rules. |
| [GO-EVO-07](evo.md#go-evo-07) | EVO-07 | Preserve the experiment history. |
| [GO-SEC-01](sec.md#go-sec-01) | SEC-01 | Define the threat model. |
| [GO-SEC-02](sec.md#go-sec-02) | SEC-02 | Specify capability enforcement ownership. |
| [GO-SEC-03](sec.md#go-sec-03) | SEC-03 | Design secret and network handling. |
| [GO-SEC-04](sec.md#go-sec-04) | SEC-04 | Contain candidate code and build tools. |
| [GO-SEC-05](sec.md#go-sec-05) | SEC-05 | Protect the recovery and version stores. |
| [GO-SEC-06](sec.md#go-sec-06) | SEC-06 | Apply Go ownership/race checks and native memory-safety verification. |
| [GO-SEC-07](sec.md#go-sec-07) | SEC-07 | Define runtime and supply-chain maintenance. |
| [GO-VM-01](vm.md#go-vm-01) | VM-01 | Define the sandbox backend contract. |
| [GO-VM-02](vm.md#go-vm-02) | VM-02 | Check platform prerequisites. |
| [GO-VM-03](vm.md#go-vm-03) | VM-03 | Build a Firecracker evaluation backend. |
| [GO-VM-04](vm.md#go-vm-04) | VM-04 | Build a Podman comparison backend. |
| [GO-VM-05](vm.md#go-vm-05) | VM-05 | Evaluate smol machines. |
| [GO-VM-06](vm.md#go-vm-06) | VM-06 | Choose actor placement policies. |
| [GO-VM-07](vm.md#go-vm-07) | VM-07 | Validate cleanup and snapshot assumptions. |
| [GO-WEB-01](web.md#go-web-01) | WEB-01 | Run the Go core in a Web Worker. |
| [GO-WEB-02](web.md#go-web-02) | WEB-02 | Implement browser asynchronous I/O. |
| [GO-WEB-03](web.md#go-web-03) | WEB-03 | Choose browser authentication routing. |
| [GO-WEB-04](web.md#go-web-04) | WEB-04 | Implement browser persistence and workspace views. |
| [GO-WEB-05](web.md#go-web-05) | WEB-05 | Handle worker and tab lifecycle. |
| [GO-WEB-06](web.md#go-web-06) | WEB-06 | Show actor and version state in a small UI. |
| [GO-WEB-07](web.md#go-web-07) | WEB-07 | Define the browser self-modification profile. |
| [GO-WEB-08](web.md#go-web-08) | WEB-08 | Run native/browser parity fixtures. |
| [GO-OBS-01](obs.md#go-obs-01) | OBS-01 | Define correlated structured events. |
| [GO-OBS-02](obs.md#go-obs-02) | OBS-02 | Build a runtime inspector. |
| [GO-OBS-03](obs.md#go-obs-03) | OBS-03 | Build an edit and activation timeline. |
| [GO-OBS-04](obs.md#go-obs-04) | OBS-04 | Implement bounded trace capture. |
| [GO-OBS-05](obs.md#go-obs-05) | OBS-05 | Support controlled replay. |
| [GO-OBS-06](obs.md#go-obs-06) | OBS-06 | Connect diagnostics to exact source. |
| [GO-PRF-01](prf.md#go-prf-01) | PRF-01 | Define the benchmark protocol. |
| [GO-PRF-02](prf.md#go-prf-02) | PRF-02 | Measure execution artifact size. |
| [GO-PRF-03](prf.md#go-prf-03) | PRF-03 | Measure memory by workload state. |
| [GO-PRF-04](prf.md#go-prf-04) | PRF-04 | Measure disk and version-history growth. |
| [GO-PRF-05](prf.md#go-prf-05) | PRF-05 | Measure build and startup latency. |
| [GO-PRF-06](prf.md#go-prf-06) | PRF-06 | Measure concurrency and useful throughput. |
| [GO-PRF-07](prf.md#go-prf-07) | PRF-07 | Separate runtime from model limits. |
| [GO-PRF-08](prf.md#go-prf-08) | PRF-08 | Measure edit and self-upgrade costs. |
| [GO-PRF-09](prf.md#go-prf-09) | PRF-09 | Compare backend and baseline configurations. |
| [GO-PRF-10](prf.md#go-prf-10) | PRF-10 | Set regression budgets from evidence. |
| [GO-VAL-01](val.md#go-val-01) | VAL-01 | Write the invariant checklist. |
| [GO-VAL-02](val.md#go-val-02) | VAL-02 | Test actor scheduling and cancellation. |
| [GO-VAL-03](val.md#go-val-03) | VAL-03 | Test compiler and contract analysis. |
| [GO-VAL-04](val.md#go-val-04) | VAL-04 | Test transaction serializability claims. |
| [GO-VAL-05](val.md#go-val-05) | VAL-05 | Inject persistence and activation faults. |
| [GO-VAL-06](val.md#go-val-06) | VAL-06 | Fuzz high-risk interfaces. |
| [GO-VAL-07](val.md#go-val-07) | VAL-07 | Test effect recovery with a fake external service. |
| [GO-VAL-08](val.md#go-val-08) | VAL-08 | Test the actual isolation profiles. |
| [GO-VAL-09](val.md#go-val-09) | VAL-09 | Run the end-to-end recovery and repair scenario. |
| [GO-REL-01](rel.md#go-rel-01) | REL-01 | Package distinct execution and development profiles. |
| [GO-REL-02](rel.md#go-rel-02) | REL-02 | Build a minimal operational CLI. |
| [GO-REL-03](rel.md#go-rel-03) | REL-03 | Document installation and compatibility. |
| [GO-REL-04](rel.md#go-rel-04) | REL-04 | Publish the recovery runbook. |
| [GO-REL-05](rel.md#go-rel-05) | REL-05 | Define release provenance and updates. |
| [GO-REL-06](rel.md#go-rel-06) | REL-06 | Prepare contributor and architecture documentation. |
| [GO-DEM-01](dem.md#go-dem-01) | DEM-01 | Demonstrate real browser agents. |
| [GO-DEM-02](dem.md#go-dem-02) | DEM-02 | Demonstrate small deployment and fast rebuilds. |
| [GO-DEM-03](dem.md#go-dem-03) | DEM-03 | Demonstrate high actor concurrency. |
| [GO-DEM-04](dem.md#go-dem-04) | DEM-04 | Demonstrate concurrent semantic edits. |
| [GO-DEM-05](dem.md#go-dem-05) | DEM-05 | Demonstrate failed self modification and recovery. |
| [GO-DEM-06](dem.md#go-dem-06) | DEM-06 | Demonstrate containment and version history. |
| [GO-CTX-01](ctx.md#go-ctx-01) | CTX-01 | Specify the context manifest. |
| [GO-CTX-02](ctx.md#go-ctx-02) | CTX-02 | Implement typed context items. |
| [GO-CTX-03](ctx.md#go-ctx-03) | CTX-03 | Implement budgeted assembly. |
| [GO-CTX-04](ctx.md#go-ctx-04) | CTX-04 | Version memory and summaries. |
| [GO-CTX-05](ctx.md#go-ctx-05) | CTX-05 | Enforce compaction invariants. |
| [GO-CTX-06](ctx.md#go-ctx-06) | CTX-06 | Handle invalidation during invocation. |
| [GO-CTX-07](ctx.md#go-ctx-07) | CTX-07 | Add context inspection and parity fixtures. |
| [GO-QRY-01](qry.md#go-qry-01) | QRY-01 | Specify query identities and result states. |
| [GO-QRY-02](qry.md#go-qry-02) | QRY-02 | Capture dynamic dependency receipts. |
| [GO-QRY-03](qry.md#go-qry-03) | QRY-03 | Implement predicate and membership receipts. |
| [GO-QRY-04](qry.md#go-qry-04) | QRY-04 | Implement correct incremental reuse. |
| [GO-QRY-05](qry.md#go-qry-05) | QRY-05 | Define recursive analysis behavior. |
| [GO-QRY-06](qry.md#go-qry-06) | QRY-06 | Implement bounded concurrent queries. |
| [GO-QRY-07](qry.md#go-qry-07) | QRY-07 | Integrate query receipts with commits and context. |
| [GO-IDN-01](idn.md#go-idn-01) | IDN-01 | Specify identity domains. |
| [GO-IDN-02](idn.md#go-idn-02) | IDN-02 | Specify move copy split and merge lineage. |
| [GO-IDN-03](idn.md#go-idn-03) | IDN-03 | Implement typed correspondence edges. |
| [GO-IDN-04](idn.md#go-idn-04) | IDN-04 | Bind identity to configuration. |
| [GO-IDN-05](idn.md#go-idn-05) | IDN-05 | Define canonical serialization. |
| [GO-IDN-06](idn.md#go-idn-06) | IDN-06 | Implement provider and schema lineage migration. |
| [GO-IDN-07](idn.md#go-idn-07) | IDN-07 | Validate cross-language and embedded mappings. |
| [GO-XFM-01](xfm.md#go-xfm-01) | XFM-01 | Specify transformation records. |
| [GO-XFM-02](xfm.md#go-xfm-02) | XFM-02 | Define composition and commutativity laws. |
| [GO-XFM-03](xfm.md#go-xfm-03) | XFM-03 | Define structural inversion. |
| [GO-XFM-04](xfm.md#go-xfm-04) | XFM-04 | Implement combined-candidate validation. |
| [GO-XFM-05](xfm.md#go-xfm-05) | XFM-05 | Persist reconciliation protocols. |
| [GO-XFM-06](xfm.md#go-xfm-06) | XFM-06 | Bound contention and escalation. |
| [GO-XFM-07](xfm.md#go-xfm-07) | XFM-07 | Test publication races and authority changes. |
| [GO-PLN-01](pln.md#go-pln-01) | PLN-01 | Specify goal task plan attempt and acceptance types. |
| [GO-PLN-02](pln.md#go-pln-02) | PLN-02 | Define alternatives branches and joins. |
| [GO-PLN-03](pln.md#go-pln-03) | PLN-03 | Define resource and budget inheritance. |
| [GO-PLN-04](pln.md#go-pln-04) | PLN-04 | Implement replanning semantics. |
| [GO-PLN-05](pln.md#go-pln-05) | PLN-05 | Specify evidence reuse decisions. |
| [GO-PLN-06](pln.md#go-pln-06) | PLN-06 | Implement completion and documentation gates. |
| [GO-PLN-07](pln.md#go-pln-07) | PLN-07 | Validate historical and current status projections. |
| [GO-LIV-01](liv.md#go-liv-01) | LIV-01 | Build the resource and wait model. |
| [GO-LIV-02](liv.md#go-liv-02) | LIV-02 | Specify admission and acquisition rules. |
| [GO-LIV-03](liv.md#go-liv-03) | LIV-03 | Reserve control and recovery capacity. |
| [GO-LIV-04](liv.md#go-liv-04) | LIV-04 | Implement fair work accounting. |
| [GO-LIV-05](liv.md#go-liv-05) | LIV-05 | Reclaim abandoned ownership. |
| [GO-LIV-06](liv.md#go-liv-06) | LIV-06 | Bound restart and conflict loops. |
| [GO-LIV-07](liv.md#go-liv-07) | LIV-07 | Explore combined saturation scenarios. |
| [GO-MEM-01](mem.md#go-mem-01) | MEM-01 | Specify ownership by API and object class. |
| [GO-MEM-02](mem.md#go-mem-02) | MEM-02 | Implement generation-checked handles. |
| [GO-MEM-03](mem.md#go-mem-03) | MEM-03 | Prototype compact source and tree storage. |
| [GO-MEM-04](mem.md#go-mem-04) | MEM-04 | Select concurrency and reclamation mechanisms. |
| [GO-MEM-05](mem.md#go-mem-05) | MEM-05 | Implement pin and retention accounting. |
| [GO-MEM-06](mem.md#go-mem-06) | MEM-06 | Define portable durable encoding. |
| [GO-MEM-07](mem.md#go-mem-07) | MEM-07 | Validate memory failure behavior. |
| [GO-OPS-01](ops.md#go-ops-01) | OPS-01 | Specify operation state machines. |
| [GO-OPS-02](ops.md#go-ops-02) | OPS-02 | Validate streamed model requests. |
| [GO-OPS-03](ops.md#go-ops-03) | OPS-03 | Implement retry and reconciliation policy. |
| [GO-OPS-04](ops.md#go-ops-04) | OPS-04 | Define PTY and subprocess sessions. |
| [GO-OPS-05](ops.md#go-ops-05) | OPS-05 | Manage background services and artifacts. |
| [GO-OPS-06](ops.md#go-ops-06) | OPS-06 | Fence late replies and restored operations. |
| [GO-OPS-07](ops.md#go-ops-07) | OPS-07 | Extend controlled backends and parity tests. |
| [GO-UPG-01](upg.md#go-upg-01) | UPG-01 | Specify compatible version-set manifests. |
| [GO-UPG-02](upg.md#go-upg-02) | UPG-02 | Define durable activation points. |
| [GO-UPG-03](upg.md#go-upg-03) | UPG-03 | Implement coexistence and fencing rules. |
| [GO-UPG-04](upg.md#go-upg-04) | UPG-04 | Preserve migrations and historical decoders. |
| [GO-UPG-05](upg.md#go-upg-05) | UPG-05 | Build an independent bootstrap path. |
| [GO-UPG-06](upg.md#go-upg-06) | UPG-06 | Specify and implement backup closure. |
| [GO-UPG-07](upg.md#go-upg-07) | UPG-07 | Test clean-host disaster restore. |
| [GO-HUM-01](hum.md#go-hum-01) | HUM-01 | Define authority provenance labels. |
| [GO-HUM-02](hum.md#go-hum-02) | HUM-02 | Specify policy promotion operations. |
| [GO-HUM-03](hum.md#go-hum-03) | HUM-03 | Define operator command schemas. |
| [GO-HUM-04](hum.md#go-hum-04) | HUM-04 | Resolve operator and commit races. |
| [GO-HUM-05](hum.md#go-hum-05) | HUM-05 | Implement independent emergency control. |
| [GO-HUM-06](hum.md#go-hum-06) | HUM-06 | Build reviewable decision views. |
| [GO-HUM-07](hum.md#go-hum-07) | HUM-07 | Validate confidentiality across retrieval and restore. |
| [GO-SPC-01](spc.md#go-spc-01) | SPC-01 | Write the shared invariant catalog. |
| [GO-SPC-02](spc.md#go-spc-02) | SPC-02 | Build a deterministic schedule harness. |
| [GO-SPC-03](spc.md#go-spc-03) | SPC-03 | Explore bounded protocol states. |
| [GO-SPC-04](spc.md#go-spc-04) | SPC-04 | Create a durable-boundary fault matrix. |
| [GO-SPC-05](spc.md#go-spc-05) | SPC-05 | Generate language coverage fixtures. |
| [GO-SPC-06](spc.md#go-spc-06) | SPC-06 | Test the audit scenarios end to end. |
| [GO-SPC-07](spc.md#go-spc-07) | SPC-07 | Bind benchmark and demo claims to evidence. |
| [GEX-01](go-specific.md#gex-01) | new Go task | Pin the Go compatibility baseline |
| [GEX-02](go-specific.md#gex-02) | new Go task | Audit transitive native closure |
| [GEX-03](go-specific.md#gex-03) | new Go task | Qualify major-version migrations |
| [GEX-04](go-specific.md#gex-04) | new Go task | Separate optional module graphs |
| [GEX-05](go-specific.md#gex-05) | new Go task | Generate a native-aware SBOM |
| [GEX-06](go-specific.md#gex-06) | new Go task | Make provider code generation reproducible |
| [GEX-07](go-specific.md#gex-07) | new Go task | Verify canonical bytes across runtimes |
| [GEX-08](go-specific.md#gex-08) | new Go task | Qualify SDK transport behavior |
| [GEX-09](go-specific.md#gex-09) | new Go task | Inventory every Go AST field |
| [GEX-10](go-specific.md#gex-10) | new Go task | Qualify Go module and workspace loading |
| [GEX-11](go-specific.md#gex-11) | new Go task | Specify Go semantic identity across loads |
| [GEX-12](go-specific.md#gex-12) | new Go task | Preserve Go directives and formatting |
| [GEX-13](go-specific.md#gex-13) | new Go task | Qualify Go generics and analysis SSA |
| [GEX-14](go-specific.md#gex-14) | new Go task | Design Go actor-frame generation subset |
| [GEX-15](go-specific.md#gex-15) | new Go task | Inspect current TypeScript native APIs |
| [GEX-16](go-specific.md#gex-16) | new Go task | Evaluate incremental Go loading |
| [GEX-17](go-specific.md#gex-17) | new Go task | Audit Turso loader and ABI |
| [GEX-18](go-specific.md#gex-18) | new Go task | Audit FFI pointer and callback ownership |
| [GEX-19](go-specific.md#gex-19) | new Go task | Qualify FFI cancellation and blocking |
| [GEX-20](go-specific.md#gex-20) | new Go task | Compare FFI with sidecar failure containment |
| [GEX-21](go-specific.md#gex-21) | new Go task | Build full Clang exporter coverage |
| [GEX-22](go-specific.md#gex-22) | new Go task | Build Rust helper compatibility ledger |
| [GEX-23](go-specific.md#gex-23) | new Go task | Build Python syntax/semantic correspondence |
| [GEX-24](go-specific.md#gex-24) | new Go task | Qualify embedded Babel/Markdown runtimes |
| [GEX-25](go-specific.md#gex-25) | new Go task | Measure GC cost of the rich graph |
| [GEX-26](go-specific.md#gex-26) | new Go task | Prevent slice and pool alias leaks |
| [GEX-27](go-specific.md#gex-27) | new Go task | Account for memory outside Go |
| [GEX-28](go-specific.md#gex-28) | new Go task | Bound timers and goroutine lifetimes |
| [GEX-29](go-specific.md#gex-29) | new Go task | Design explicit resource leases |
| [GEX-30](go-specific.md#gex-30) | new Go task | Benchmark actor runtime integration |
| [GEX-31](go-specific.md#gex-31) | new Go task | Check scheduler reproducibility boundaries |
| [GEX-32](go-specific.md#gex-32) | new Go task | Evaluate small-kernel verification |
| [GEX-33](go-specific.md#gex-33) | new Go task | Qualify the js/wasm module graph |
| [GEX-34](go-specific.md#gex-34) | new Go task | Specify JS callback and buffer lifetime |
| [GEX-35](go-specific.md#gex-35) | new Go task | Qualify browser database atomicity |
| [GEX-36](go-specific.md#gex-36) | new Go task | Design offline authority semantics |
| [GEX-37](go-specific.md#gex-37) | new Go task | Measure browser-local language closure |
| [GEX-38](go-specific.md#gex-38) | new Go task | Qualify TinyGo as a separate experiment |
| [GEX-39](go-specific.md#gex-39) | new Go task | Design UI-to-broker review binding |
| [GEX-40](go-specific.md#gex-40) | new Go task | Qualify desktop and terminal shells |
| [GEX-41](go-specific.md#gex-41) | new Go task | Define Go executable activation handoff |
| [GEX-42](go-specific.md#gex-42) | new Go task | Preserve independent repair compatibility |
| [GEX-43](go-specific.md#gex-43) | new Go task | Qualify update metadata and trust rotation |
| [GEX-44](go-specific.md#gex-44) | new Go task | Test cross-language protocol conformance |
| [GEX-45](go-specific.md#gex-45) | new Go task | Audit storage alternatives as named profiles |
| [GEX-46](go-specific.md#gex-46) | new Go task | Keep search indexes disposable and scoped |
| [GEX-47](go-specific.md#gex-47) | new Go task | Create package qualification evidence records |
| [GEX-48](go-specific.md#gex-48) | new Go task | Run the C-versus-Go decision gate |

<!-- revision-2-start -->

## Deeper implementation tasks

[14 implementation dossiers](../implementation/README.md) add 84 tasks (GDX-001–084), each with concrete integration work, failure cases, prerequisites and evidence gates. They refine the preceding workstreams and do not mark any implementation complete.

| ID | Task |
|---|---|
| [GDX-001](../implementation/01-storage-publication.md#gdx-001) | Enforce supported transaction options |
| [GDX-002](../implementation/01-storage-publication.md#gdx-002) | Implement idempotent publication identity |
| [GDX-003](../implementation/01-storage-publication.md#gdx-003) | Separate caller cancellation from settlement |
| [GDX-004](../implementation/01-storage-publication.md#gdx-004) | Implement checked metadata updates |
| [GDX-005](../implementation/01-storage-publication.md#gdx-005) | Close rows and raw handles correctly |
| [GDX-006](../implementation/01-storage-publication.md#gdx-006) | Specify backup versus checkpoint closure |
| [GDX-007](../implementation/02-ffi-worker-ownership.md#gdx-007) | Generate an ABI conformance manifest |
| [GDX-008](../implementation/02-ffi-worker-ownership.md#gdx-008) | Bound native callback allocation |
| [GDX-009](../implementation/02-ffi-worker-ownership.md#gdx-009) | Make native result ownership explicit |
| [GDX-010](../implementation/02-ffi-worker-ownership.md#gdx-010) | Separate native callbacks from actor turns |
| [GDX-011](../implementation/02-ffi-worker-ownership.md#gdx-011) | Implement killable native job ownership |
| [GDX-012](../implementation/02-ffi-worker-ownership.md#gdx-012) | Qualify Wasm aggregate limits |
| [GDX-013](../implementation/03-go-analysis-edit-engine.md#gdx-013) | Implement AnalysisUniverse ownership |
| [GDX-014](../implementation/03-go-analysis-edit-engine.md#gdx-014) | Build complete source/AST alignment |
| [GDX-015](../implementation/03-go-analysis-edit-engine.md#gdx-015) | Implement preimage-checked patch application |
| [GDX-016](../implementation/03-go-analysis-edit-engine.md#gdx-016) | Implement receipt-bearing rename |
| [GDX-017](../implementation/03-go-analysis-edit-engine.md#gdx-017) | Implement semantic move with directive policy |
| [GDX-018](../implementation/03-go-analysis-edit-engine.md#gdx-018) | Bound analysis universes and cache reuse |
| [GDX-019](../implementation/04-markdown-configuration.md#gdx-019) | Define a parser-field coverage ledger |
| [GDX-020](../implementation/04-markdown-configuration.md#gdx-020) | Build the Markdown differential corpus |
| [GDX-021](../implementation/04-markdown-configuration.md#gdx-021) | Implement block lineage and source patches |
| [GDX-022](../implementation/04-markdown-configuration.md#gdx-022) | Create a narrow parser-port procedure |
| [GDX-023](../implementation/04-markdown-configuration.md#gdx-023) | Implement YAML native-field preservation |
| [GDX-024](../implementation/04-markdown-configuration.md#gdx-024) | Bind documentation gates to semantic change |
| [GDX-025](../implementation/05-javascript-runtime.md#gdx-025) | Freeze the JS provider package closure |
| [GDX-026](../implementation/05-javascript-runtime.md#gdx-026) | Export native AST schemas without loss |
| [GDX-027](../implementation/05-javascript-runtime.md#gdx-027) | Implement a single-owner JS event loop |
| [GDX-028](../implementation/05-javascript-runtime.md#gdx-028) | Define embedded-runtime cancellation recovery |
| [GDX-029](../implementation/05-javascript-runtime.md#gdx-029) | Implement source-preserving JS edit evidence |
| [GDX-030](../implementation/05-javascript-runtime.md#gdx-030) | Choose the TypeScript semantic integration route |
| [GDX-031](../implementation/06-java-csharp-kotlin-swift.md#gdx-031) | Build a JDT project snapshot adapter |
| [GDX-032](../implementation/06-java-csharp-kotlin-swift.md#gdx-032) | Build a Roslyn full-fidelity exporter |
| [GDX-033](../implementation/06-java-csharp-kotlin-swift.md#gdx-033) | Build a Kotlin session-safe exporter |
| [GDX-034](../implementation/06-java-csharp-kotlin-swift.md#gdx-034) | Build a Swift syntax and semantic pair |
| [GDX-035](../implementation/06-java-csharp-kotlin-swift.md#gdx-035) | Define foreign build-environment manifests |
| [GDX-036](../implementation/06-java-csharp-kotlin-swift.md#gdx-036) | Add cross-language identity and edit fixtures |
| [GDX-037](../implementation/07-ruby-php-sql.md#gdx-037) | Build a Prism source-preserving provider |
| [GDX-038](../implementation/07-ruby-php-sql.md#gdx-038) | Model Ruby dynamic semantic evidence |
| [GDX-039](../implementation/07-ruby-php-sql.md#gdx-039) | Build a PHP syntax/edit worker |
| [GDX-040](../implementation/07-ruby-php-sql.md#gdx-040) | Add PHP environment and semantic adapter |
| [GDX-041](../implementation/07-ruby-php-sql.md#gdx-041) | Build a PostgreSQL dialect provider |
| [GDX-042](../implementation/07-ruby-php-sql.md#gdx-042) | Separate SQL edits from migration effects |
| [GDX-043](../implementation/08-query-receipt-engine.md#gdx-043) | Implement validated query result variants |
| [GDX-044](../implementation/08-query-receipt-engine.md#gdx-044) | Implement conservative scope epochs |
| [GDX-045](../implementation/08-query-receipt-engine.md#gdx-045) | Implement memo validation and backdating |
| [GDX-046](../implementation/08-query-receipt-engine.md#gdx-046) | Implement shared-query subscriber leases |
| [GDX-047](../implementation/08-query-receipt-engine.md#gdx-047) | Implement declared recursive analysis |
| [GDX-048](../implementation/08-query-receipt-engine.md#gdx-048) | Build receipt-driven selective invalidation |
| [GDX-049](../implementation/09-actor-admission.md#gdx-049) | Implement atomic actor turn acceptance |
| [GDX-050](../implementation/09-actor-admission.md#gdx-050) | Implement vector admission by phase |
| [GDX-051](../implementation/09-actor-admission.md#gdx-051) | Reserve cancellation and settlement capacity |
| [GDX-052](../implementation/09-actor-admission.md#gdx-052) | Implement fair scheduling and wait diagnostics |
| [GDX-053](../implementation/09-actor-admission.md#gdx-053) | Bound reconciliation and speculative work |
| [GDX-054](../implementation/09-actor-admission.md#gdx-054) | Validate progress across component boundaries |
| [GDX-055](../implementation/10-model-tools-schemas.md#gdx-055) | Implement bounded stream assembly |
| [GDX-056](../implementation/10-model-tools-schemas.md#gdx-056) | Implement a single retry and budget owner |
| [GDX-057](../implementation/10-model-tools-schemas.md#gdx-057) | Implement sealed schema compilation |
| [GDX-058](../implementation/10-model-tools-schemas.md#gdx-058) | Implement MCP session and cancellation fencing |
| [GDX-059](../implementation/10-model-tools-schemas.md#gdx-059) | Implement artifact and late-result destinations |
| [GDX-060](../implementation/10-model-tools-schemas.md#gdx-060) | Exercise end-to-end operation state machines |
| [GDX-061](../implementation/11-filesystems-sandboxes.md#gdx-061) | Implement revision-backed workspace projection |
| [GDX-062](../implementation/11-filesystems-sandboxes.md#gdx-062) | Define FUSE handle and filesystem edge semantics |
| [GDX-063](../implementation/11-filesystems-sandboxes.md#gdx-063) | Qualify os.Root and filesystem boundaries |
| [GDX-064](../implementation/11-filesystems-sandboxes.md#gdx-064) | Enforce mandatory Landlock rights |
| [GDX-065](../implementation/11-filesystems-sandboxes.md#gdx-065) | Specify microVM and container resource closures |
| [GDX-066](../implementation/11-filesystems-sandboxes.md#gdx-066) | Implement crash-reconciled sandbox cleanup |
| [GDX-067](../implementation/12-browser-persistence.md#gdx-067) | Define browser capability profiles |
| [GDX-068](../implementation/12-browser-persistence.md#gdx-068) | Qualify OPFS writer fencing |
| [GDX-069](../implementation/12-browser-persistence.md#gdx-069) | Implement browser storage recovery and export |
| [GDX-070](../implementation/12-browser-persistence.md#gdx-070) | Implement bounded Go/JS transfer ownership |
| [GDX-071](../implementation/12-browser-persistence.md#gdx-071) | Implement resumable remote observation |
| [GDX-072](../implementation/12-browser-persistence.md#gdx-072) | Benchmark browser lifecycle limits |
| [GDX-073](../implementation/13-build-git-upgrades.md#gdx-073) | Build a sealed Go dependency manifest |
| [GDX-074](../implementation/13-build-git-upgrades.md#gdx-074) | Implement generation-aware Git projection |
| [GDX-075](../implementation/13-build-git-upgrades.md#gdx-075) | Define multi-ref and index coordination |
| [GDX-076](../implementation/13-build-git-upgrades.md#gdx-076) | Implement version-set compatibility checks |
| [GDX-077](../implementation/13-build-git-upgrades.md#gdx-077) | Implement fenced activation and rollback selection |
| [GDX-078](../implementation/13-build-git-upgrades.md#gdx-078) | Prove clean-host restoration closure |
| [GDX-079](../implementation/14-policy-context-observability.md#gdx-079) | Implement bounded receipt-bearing policy evaluation |
| [GDX-080](../implementation/14-policy-context-observability.md#gdx-080) | Implement authority-checked policy amendments |
| [GDX-081](../implementation/14-policy-context-observability.md#gdx-081) | Implement inspectable context manifests |
| [GDX-082](../implementation/14-policy-context-observability.md#gdx-082) | Implement obligation-preserving compaction |
| [GDX-083](../implementation/14-policy-context-observability.md#gdx-083) | Implement evidence-aware replanning and docs gates |
| [GDX-084](../implementation/14-policy-context-observability.md#gdx-084) | Separate durable audit from sampled telemetry |
