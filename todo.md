# Project Vision: “Sting”

- Agent harness named “Sting” (Lord of the Rings sword, kills slop instead of Orcs)
- Core design principles: elegance, simplicity, low resource footprint
- Target: a sexy, trustworthy harness deployable on any box or VM

# Architecture Decisions

- Primary language: Go (open-source friendly, fast compile, easier than Rust)
- C as a secondary target: auto-generated from Go for feature parity and benchmarking OR just implement the best one/both at the same time in diff worktrees/branches
- macOS-first: leverage Metal/Swift libraries (TMC’s MetalX) for native rendering/(i don't have mac so can do linux for now until i set up my macos vm on another desktop OR will buy a M5 later)
- No libghosty or external terminal dependency; render Metal directly/for linux look at current plan and think of how to render the fastest too similar to for mac
- Keep RSS under 2 MB (C implementation already hitting ~1 MB in benchmarks) (again remember one branch/worktree one for C and one for golang)
- OverlayFS for ephemeral agent sandboxing: agents run in RAM, dump to disk if needed
  - ZFS-in-RAM + OverlayFS setup, similar to how ram can be a folder (/dev/shm etc) and how puppy linux etc, look it up
- No Hermes/Pydantic-style dependency hell
- No inline if err statements

# Key Feature: Inverted Terminal

- Default assumption: all input is text to an LLM
- Exception: if input is valid Bash, execute it directly, no LLM needed, based on formula: if(valid_bash(cmd)) { run(cmd) return}
llm(cmd)
- Eliminates the current friction of switching between terminal, SSH, and Codex/Claude
- Could be compiled to Wasm and run as a browser terminal or implemented as a custom shell

# Modules and Design Patterns

- Consolidated types/structs file for all messages: makes debugging trivial (just read the type file)
- Hook system with hotkeys (~10-stack) baked into the UI
- Actor message system for orchestration with straight-pipe rendering
- Multiplayer support: agents and humans in the same session

# Proxy, Tokens, and Benchmarking

- Proxy layer to route Claude/Codex tokens through the harness, similar to how oh-my-pi support it, clone it as reference here, etc
- Token burn rate is a real problem: hitting ~1-2 billion tokens/hour in prior experiments so we maximize this
- Goal: demonstrate hyperparallelization, run a trillion tokens in one day on legit projects with tests
- Classifier to evaluate agent decision quality and information flowing into agents, need to use typed semantic constrained prompts as judge, similar to secemp9/rubrify and other papers on arxiv
- Benchmark against other harnesses (Hermes, RLM, NAC) on speed and token efficiency

- Harness is built around understanding that agents and models are inherently lazy and reward hacking, the goal is to maximize agents and token usage and constrain and self debug and self reinfenforce everything so it can be self injected and self controlled into full completeness, no lazyness or placeholders

# Branch ownership and three-way parity

- [x] Keep `main` as the shared design, specifications, vectors, research, diagrams and backlog; preserve the newer onboarding and architecture format.
- [x] Keep the Go implementation, Go build files and Go-only test fixtures on `go` only.
- [x] Keep the C implementation, C build files and C-only test fixtures on `c` only.
- [x] Synchronize shared files by path, never by merging an implementation branch into `main` or merging source-removal commits into either implementation branch. `spec/embed.go` belongs only to `go`.
- [x] Check both executables against `main`'s contract and shared vectors, then compare their observable outputs. Three-way parity is contract ↔ Go ↔ C, not a third implementation.

# Aggressive optimization backlog

Target the owner's current machine: AMD EPYC 7551P, 32 cores / 64 threads, four NUMA nodes, AVX2 and SHA instructions, Linux 6.8. Optimize measured costs, not hypothetical portability. Keep namespace containment, capability dropping, PID-1 reaping, cgroup RAM/swap limits, credential isolation, durable publication and byte-exact parity.

## Sandbox startup

- [x] Restore bounded concurrent C host-home overlay mounting: four workers including the caller, joined before running commands, with isolated worker errors and a zero/one-directory fast path.
- [x] Remove avoidable Go mountinfo parsing allocations, redundant stat/open work and worker startup for empty or single-directory plans.
- [x] Probe a detached HOME lower view on Linux 6.8: nonrecursive cloning/binding and OverlayFS lower cloning reject locked children; recursive cloning/moving does not permit child detachment. Record the kernel constraint without bypassing hidden-mount protection.
- [x] Remove per-HOME-overlay metadata work in Go and C: flat upper/work directories, exact-mode mkdir under a restored init-only umask, and mount-first target creation. Verify ordinary/sticky/setuid/setgid modes and restrictive inherited umasks.
- [ ] Reduce host mount count only with an independently safe lower representation; the detached-clone shortcut is kernel-blocked. Preserve nested read-only submounts, hidden mounted paths, HOME/project overlap and host-write isolation.
- [x] Profile Go template/init re-exec and command teardown separately; remove redundant startup work without raw-forking a live Go runtime or bypassing PID 1. Real public-API one-shot/template/sandbox reuse probes separate each phase; host mount setup and destruction dominate. No safe redundant owned operation established; retain re-exec, PID 1 and teardown.
- [ ] Measure overlay concurrency on this CPU, including namespace-lock contention; select the worker count from measurements rather than assuming 64 workers are faster.
- [x] Inject pthread-creation failure and parallel overlay failures; prove fallback stripes, error handoff and joined workers on every failure path. All 22 real private-namespace cases passed, including individual/combined creation failure, caller/worker mount errors, simultaneous distinct errors, joined workers, no late mounts and unchanged host bytes.
- [x] Measure warm-pool misses, refill and ref changes under concurrent agent creation; keep parked shells ready and never reuse a sandbox for the wrong environment, project, network or size. Go fences the captured tree against ref changes and retains pending refill demand; C fences observed incarnations and reclaims cancelled queued work without cloning it. Real host/env 1/2/4/8 bursts and ref/cancellation transitions passed.
- [x] Reduce repeated per-agent mount-plan work where template-owned state is immutable; preserve detection of changing project mounts and disappearing HOME entries. The immutable template namespace keeps one private host view and each init still walks its own HOME/plan against the live mount table; no per-agent work was found to be safely removable without losing live-change detection, and disappearing HOME entries remain skipped by open failure. Adaptive worker limits (4/8/16 by plan size) replace the fixed four from paired runs.

## Environment store and packages

- [x] Profile RAM fit and `/env` inode walks; design incremental accounting only with cross-process changes, hardlinks, eviction and GC accounted for exactly. Retain fresh scans, shard inode accounting and freeze the completed object phase for lock-free tree-hardlink lookups; reject persistent totals without a cross-process mutation/GC journal.
- [x] Tune materialization and object-copy workers for this machine's NUMA/cache layout; measure directory partitioning, allocations and descriptor reuse. Exact one/eight-worker farms on the real 33-package closure keep eight workers unpinned; streaming writers now reuse pooled buffers, Farm partitions one exact child array, and C writers grow a bounded head lazily. Retained [raw pipeline profiles](reference/ram-env/runtime-profile-results.json).
- [x] Profile the warm resolve/build path; avoid repeated index and manifest parsing without weakening signature checks, TTL or input-based cache invalidation. Same-call env reuse in Go/C finish and Hydra validated-answer reuse; signed selections, build id and zero warm requests unchanged before/after.
- [x] Tune extraction, hashing and decompression using hardware SHA/AVX2 where supported; reduce copies and buffer churn before adding instructions. Copies/buffer churn reduced first; Go SHA-NI use observed in CPU samples (blockSHANI); no custom dispatch added, AVX2/C EVP runtime path unobserved.
- [x] Tune disk group-commit and RAM write-behind batch sizing/concurrency; retain file durability before rename and failure cleanup. Batch/group-commit policy retained absent a distinct measured win; durability-before-rename and failure cleanup now covered by real fd/blocked-shard regressions in both ports.
- [x] Reduce cold `nix:` resolution overhead through existing Hydra/path caches and concurrent independent work; respect the upstream rate limit and signed narinfo/NAR verification. Duplicate successful Hydra JSON parsing removed in both ports; concurrency, caps and queue unchanged.

## Build and runtime hot paths

- [x] Measure Go `GOAMD64=v3` and representative profile-guided builds; keep only measured wins and verify the complete contract. Base/v3/bench-trained PGO built and interleaved on `sting bench`: classify 16.5–19.9 µs, actor 194–213k msgs/s, stream 677–1049k tokens/s with overlapping spreads across repeats; no win outside single-run variance, so the default build stays and PGO's bench-trained stream figure is not retained.
- [x] Verify optimized gcc/clang builds and retain only measured wins. The root-key/tombstone collision is fixed without allocation; all 30 C programs pass under gcc `-O2`, gcc `-O3 -flto=2` and clang `-O3 -flto=thin`, with added canonical optional-field cases passing each encoder. Thirty-one interleaved rounds retain full conditions, binary hashes, load and raw distributions. Parser/actor gains hold in every pair; classifier/SSE spread remains explicit. Retain the documented ThinLTO optimized build without imposing a new compiler on the portable default. [Root cause](reference/ram-env/map-tombstone-results.json), [measured selection](reference/ram-env/compiler-optimization-results.json).
- [x] Profile classifier keystroke allocations and repeated command-resolution work; retain full Bash AST semantics and live shell-state invalidation. PATH-lookup cache key no longer concatenates PATH+cwd per validate; concurrent relative-PATH invalidation regression added; benchmarked 372.9k→332.7k B/op on the vector suite with identical verdicts.
- [x] Profile terminal redraws and transcript copies; reduce bytes/allocations without changing synchronized output, UTF-8 boundaries or multiplayer rendering. Unchanged shown editors are no longer re-rendered on settle (idle frame 57→0 B Go, C prompt/style strings reused); two real tmux-found bugs fixed: partial UTF-8 no longer truncated by escape timers (Pending→EscPending) and rapid attached submissions no longer concatenate (bounded hold/replay around RouteMore). Both surfaces pass byte-split UTF-8, wide/combining/VS16/ZWJ, synchronized frames and routed FIFO order.
- [x] Profile actor queues and agent hot-path allocations under parallel load; preserve bounded memory, control-lane cancellation and incarnation fencing. Bounded newest-first transcript materialization and clip-free numbered evidence in both ports: Go 39.8ms/36.8MB→0.53ms/267kB per evidence render, C 74.13ms/1.55GB→1.91ms/2.55MB per ten renders, with byte-identical outputs and all mailbox/control/stale semantics unchanged.
- [x] Profile SSE/proxy buffering and request-log completion latency; remove unnecessary copies or wakeups without changing streaming, usage or completion-order semantics. Complete SSE usage lines are borrowed without a staging copy (Go 1016→888 B, 26→25 allocs per request); C skips JSON arena parsing only for non-collecting events without literal usage/backslash: 543→132ms CPU and 1,573,760→896 allocations per 128×4096 events, terminal usage 10/73/4 and escaped keys intact; real proxy runs verified exact bytes, completion order and cancellation.

## Evidence

- [x] Record interleaved before/after one-shot startup distributions and their load limits in README and the RAM-environment reference; do not turn overlapping ranges into a general speedup claim.
- [x] Record before/after distributions for cold one-shot and in-session starts, warm-pool handoff, builds, materialization and RSS on the same machine. The final-pass matrix retains 1,416 actual process observations, including 31 paired cohorts per port/root for full CLI and genuinely reused templates, real parked-shell handoffs, fresh/warm signed local-repository builds, identical eight-worker materialization and settled kernel RSS/VmHWM with tree PSS separately labeled. All ranges overlap; no universal speedup or full-deployment/auth/browser RSS substitution. [Complete raw evidence and boundaries](reference/ram-env/native-runtime-results.json).
- [x] Exercise zero/one/many HOME overlays, nested submounts, HOME/project overlap, env/host modes, errors and concurrent teardown through the real binaries and full suites.
- [x] Run shared conformance vectors, Go checks, gcc/clang C checks and a real tmux interaction for the integrated sandbox optimization pass.

## SOTA evaluation and next profiles

- [x] State what the existing five-task Haiku benchmark does and does not establish; record canonical Terminal-Bench/SWE-bench requirements, cost/resource accounting gaps and the current submission constraints in [the harness report](bench/harnesses/REPORT.md#what-would-establish-sota).
- [x] Retain 31 interleaved before/after pairs per port/root mode and syscall counts for the metadata pass, with machine, load, raw samples, overlapping ranges and unchanged mount-count caveat.
- [x] Give the benchmark's sanitized environment a credential-safe systemd manager path and verify the delegated cgroup profile; missing delegation must fail a run advertised as RAM/swap-bounded. Both real binaries passed finite scope/leaf RAM, zero swap, OOM-group and memory-delegation checks; removing manager routing failed before model execution. Full-deployment accounting remains separate.
- [x] Complete full-deployment cgroup/store/proxy memory, swap and CPU accounting. Real Go/C resource scenarios pass beneath a single exclusive ancestor including parent/store/proxy and sequential sandbox allocations; kernel aggregate peak, CPU and zero-swap counters are retained and limits/ancestry monitored continuously. Missing native delegation rejects before proxy/model launch. Twelve boundary/security regressions pass. [Actual runtime evidence and host delegation prerequisite](reference/ram-env/deployment-accounting-results.json).
- [x] Complete Go/C ATIF parity and preserve complete canonical graded state. Both native distributions passed unpaid success, provider-failure and mid-stream-cancellation cases inside retained real Harbor task containers. Independent post-exit verifiers checked exact binary artifacts outside the project and canonical HOME/tmp/XDG state; every official ATIF validation passed. No project-only `--apply` grading or paid-model quality claim. [Pinned distributions, image and actual outcomes](reference/ram-env/canonical-adapter-results.json).
- [ ] Pin current model/provider/reasoning, dataset digest, harness heads, attempt policy, resource/security profile and a dollar ceiling; run the complete canonical suite with independent grading, all-attempt costs and task-paired uncertainty. **Blocked on spending authorization.** Local unpaid prerequisites exist: delegated resource preflight, per-run proxy token/request accounting, rate-limit pausing, randomized order and tamper checks. Canonical Terminal-Bench 2.0 runs through Harbor (`harbor run -t <dataset/task> -a <agent>`, trajectories ATIF-v1.7) require paid model calls; no dollar ceiling is authorized in this session, so the suite has not been run and no agent-quality number is claimed.
- [x] Profile completion-judge, verifier and transcript/snapshot copies without weakening acceptance or duplicating the existing pre-change check cache. Verifier cached-snapshot and judge-schema phases profiled (Go verifier 54.6 µs/112 kB, C cached snapshot 135 µs/997 kB — no avoidable copy found); transcript and numbered-evidence rendering optimized with byte-identical outputs, and the pre-change check cache untouched.
- [x] Measure store-fit scans at bounded 10k/100k-entry trees with hardlinks and cross-process mutations; then evaluate incremental accounting against exact full scans. Retain [248 timed samples and independent allocated-inode/mutation checks](reference/ram-env/store-scan-results.json); 100k medians fell Go 216.58→73.72 ms and C 164.04→66.93 ms without a persistent cache.
- [x] Measure materialization/NUMA placement and warm-pool bursts at 1/2/4/8 simultaneous starts, including refill, ref changes and cancellation; keep incarnation fencing and resource bounds. Both ports measured the same real Python closure with exact one/eight-worker variants and node-local/spread/unrestricted affinity; retain eight workers and no hard pin. Real runtime bursts/ref/cancellation evidence is retained separately from synthetic overlay timing.


## oh-my-pi auth/login parity (native and unpaid browser protocols accepted)

Reference: can1357/oh-my-pi @ dc37184de9de44a219ddbcb3bf693b1f428d2d45 (R01). Use its actual pinned credential engine, registry, provider-specific/custom login hooks, durable refresh leases, selection/affinity/rotation, usage/health, and authenticated gateway through a packaged `sting-auth` helper shared by the Go/C frontends. The helper must be built/shipped, not an instruction to install omp manually or a hand-copied partial provider registry.

- [x] Package the full real auth engine and enumerate every actual provider/login capability; exercise isolated helper processes and authenticated gateway streaming. Installed Go/C packages ship the runtime/bytecode executable, unchanged adjacent native addon and schema-2 provenance; private IPC, terminal/replay/quota, lifecycle and cross-process gateway probes pass. The pinned inventory has 94 entries; the isolated lifecycle fixture adds one custom provider (95 total), not 95 completed human grants. Shared account concurrency and opaque replay pass. [Installed distribution evidence](reference/ram-env/canonical-adapter-results.json).
- [x] Wire provider-generic native Go/C CLI, model/config routing and terminal login/logout/accounts/usage/check; preserve ordinary env-key behavior and source identities. Both real CLIs pass isolated lifecycle/model-call scenarios; ordinary Go suite and all C programs pass. Native env overrides do not spawn the helper. Persistent private stdio resolution passes fresh-state, bounded-frame, queue, cancellation, EOF/SIGTERM and refresh-secret-redaction probes.
- [x] Preserve trusted foreign Claude-Code/Codex credential import and conditional atomic write-back after rotation, including unrelated fields/modes and newer foreign writers. Real engine refresh/import/CAS probes pass, including external source changes and logout/login visibility to a reused native resolver.
- [x] Complete device/custom flows, grant/organization metadata, `.env` overrides, durable cross-process refresh coordination, quota/affinity and broker behavior through the reference engine. The complete pinned implementation is bundled rather than reconstructed in either native port. Twelve independent processes pass refresh coordination; usage TTL, forced rejected-token refresh, deterministic A-429-to-B failover, durable quota blocking and truthful selected-account headers pass. Interactive real-provider grants and paid inference were not performed by these isolated probes.
- [x] Verify browser/guest authentication and Origin/capability boundaries without leaking refresh tokens into static assets, account listings or logs. Both native ports completed the real registered PKCE and device flows with isolated fake grants; device cancellation stopped polling, redacted SQLite accounts survived a browser restart, and explicitly selected host mode rejected bad capabilities while preserving the host's complete 94-entry provider inventory. These are not human-provider authorizations or paid inference.

## Browser Linux on WebAssembly (accepted in real Chromium with unpaid fixtures)

Correction: absence of direct Linux syscalls in browser APIs does **not** prevent Linux from running inside a WebAssembly VM. The earlier blanket impossibility claims were wrong. The selected runtime is a pinned Linux kernel inside a browser emulator with real Bash/ELF tools, namespaces, overlayfs, `/proc` and cgroups; browser-native APIs provide terminal, worker control, persistent storage and network transport around that guest.

- [x] Boot the actual guest in Chromium with both native Sting binaries and systemd/cgroup delegation; verify Bash, executable tools and real sandbox copy-up/isolation.
- [x] Exercise agent tool streaming, Diff/Apply/commit, cancellation and enforced guest/browser memory bounds. Both native ports passed real read/write/edit/Bash calls, independent project/root/HOME checks after process exit, and foreground partial-stream Ctrl-C cancellation. Cancelled writes stayed in each sandbox's Diff and never reached the outer project.
- [x] Persist guest state across browser reload, verify recovery/error handling and selected browser/relay networking. Both committed agent roots/HOMEs/projects survived reload; the complete ext4 root and fake-grant SQLite stores were retained, not just project Apply. Quota failure preserved the previous image and thawed the guest. Real relay HTTP/2 and Fetch/CORS HTTPS passed; after saving Fetch mode and restoring relay mode, the prior generated CA was rejected and the base trust bundle stayed byte-identical.
- [x] Measure boot, command and streaming paths before choosing snapshots, JIT/runtime tuning or concurrency changes. The accepted release profile uses real host-backed time, platform entropy, normal HPET/ACPI discovery and bounded retained JIT instances. Cold boot measured 162.018 s; a committed-ext4 restore measured 158.280 s. Boot remains multi-minute; these are not instantaneous-start claims. Browser networking/CORS, storage durability and host-versus-guest isolation remain separate acceptance checks.
- [x] Finish the CDP-guided boot fix and verify actual guest readiness. Multi-FD poll, single-vCPU PAUSE, POPCNT, high-address MMU, REP and executable-cache consumers passed in the actual guest, including second-page-only instruction mutation after fixing the inherited physical-page index error. No boot-timeout or APIC-verification bypass was used.

## Unified main integration

- [x] Integrate the completed Go/C runtime and authentication changes into `impl/go` and `impl/c`; preserve the canonical root `spec` module, Go default, named binaries, typed stream assertions and C behavior-vector-only dispatch.
- [x] Use one shared root AuthEngine producer for root and focused builds/installs. Source browser builds consume both unified implementations and hash the shared specification; no sibling-worktree layout is required.
- [x] Preserve pinned fixture fallback and serialized conformance. Root `make check`, both optimized compiler store/type consumers, all four installed auth frontends, six fresh official Harbor full-state/ATIF cases and the complete normal-source unified Chromium replay passed. Current replay: 176.730 s cold-boot observation, 397.672 s runtime consumers, no browser errors. Paid canonical model evaluations remain unauthorized.


## Hyper-aggressive Wasm Linux optimization pass

Implement and measure every candidate against the real Linux runtime. Retain only verified wins; preserve bounded memory, kernel isolation, real clocks/entropy, TLS, cancellation, complete credential ownership and full-state persistence. No paid provider calls are authorized.

- [x] Compare emulator allocators (`emmalloc`, `dlmalloc`, `mimalloc`) on actual boot, native tools and helper execution; retain the fastest bounded-memory configuration. All three passed complete Linux/security/persistence consumers. Selected `dlmalloc` from three additional fresh cold boots per allocator and the full-smoke results; shared-host variance prevents a universal speedup claim, and its slower old Bun-transport metadata measurements remain a separate recorded cohort.
- [x] Apply consistent optimization and whole-build LTO to QEMU and its dependencies; measure startup and steady execution separately. Full real-Linux/security/persistence proofs passed for matched one-CPU and two-CPU LTO/non-LTO JSPI cohorts, plus the complete optimized native ABI/coroutine consumers. The candidate is the explicit QEMU/dependency `-O3 -flto` bundle versus QEMU `-O3`/dependency `-O2`, not an isolated LTO-only claim. One-CPU full-smoke and identical-I/O observations favored LTO; thirty interleaved cold/resume starts did not establish an LTO boot win. Selected the verified one-CPU LTO profile for sequential tool work, not a universal speedup.
- [x] Enable and verify multiple guest CPUs with multithreaded TCG, including shared-code invalidation, atomics, memory ordering and resource bounds. Complete two-vCPU JSPI Linux proof passed within the unchanged 600-second smoke observer, including 65,536 increments, 128 split locks, 2,048 ordering rounds, 262,144 shared-code calls and SIGTERM cancellation, exhaustive MMU/REP/SMC probes, both native Apply paths, actual OOM/swap controls and four full runtime/persistence/network restarts. Faster bootstrap does not imply faster sequential work; retain one-CPU and two-CPU measurements separately.
- [x] Audit Asyncify instrumentation and remove only proven-unnecessary work, preserving indirect calls, coroutine suspension and cancellation. Captured actual pinned-compiler `ASYNCIFY_ADVISE` output: coroutine, sleep, file/socket polling and I/O callback chains genuinely suspend. Retained `ASYNCIFY_IGNORE_INDIRECT=0` without speculative `ONLY`/`REMOVE` lists; the JSPI candidate removes the transform rather than narrowing a required suspension graph. Native Wasm EH/longjmp with Asyncify on SDK 4.0.10 was rejected after the real compiler failure.
- [x] Implement a real JSPI-compatible coroutine and I/O backend; compare complete runtime behavior and performance against Asyncify. Complete Linux proofs passed for all five current profiles; matched real-Chromium consumers passed in both modes for native file/poll behavior, i64/struct/varargs/closure/longjmp suspension, >2 GiB addresses, 14 coroutine cases and joined pthread results. Worker-local MessageChannel yielding also passed pending-work and volatile C-stack checks in main plus two pthreads, preserving the fixed dispatch budget and real positive timers. Retained the independently measured Asyncify and JSPI cohorts.
- [x] Implement native-preboot-to-browser migration with fresh runtime identity, entropy, clock/device rebinding and credential boundaries; distinguish resume from cold boot. The complete one-CPU JSPI Linux proof passed four real starts: fresh runtime UUIDs and kernel random output, host-window clock checks, stable persisted machine-id, complete credentials/networking and root/HOME/project reload. Native/Wasm TSC units are normalized to real virtual nanoseconds; no watchdog bypass. The immutable preboot image still clones kernel boot layout, so it is not fresh per-launch KASLR or a tenant-isolation reset.
- [x] Migrate filesystem, PTY, socket, polling and disk integration to working WasmFS; preserve actual tools, networking and atomic OPFS save/reload. Complete one-/two-CPU Linux/security/persistence consumers and three integrity-checked 8 MiB guest file-I/O samples per profile passed; these are RAM-backed ext4/warm-page-cache timings, not OPFS-commit or physical-storage throughput. Both execution modes passed real native append/access-mode, no-follow/ENOENT, high-address FFI and coroutine consumers. Source-bound full proofs, raw samples and the measured workload source are retained.
- [x] Implement native Go/C host-auth bridge clients, avoiding emulated Bun transport startup while retaining the complete host credential engine and guest-owned mode. Actual native protocol/signal/TLS boundary consumers, full 94-provider equality, isolated fake device/PKCE flows with no helper executable, and normal 95-provider helper-owned refresh/model lifecycles passed. All five complete browser cohorts measured actual native CLI transport. The earlier official Harbor helper pins remain separate from the final browser SDK/helper pins.
- [x] Exercise individual and combined candidates in real Chromium and both native harnesses; retain source/artifact-bound measurements and all correctness/security consumers. Five complete current-profile Linux proofs, thirty interleaved fresh-context cold/resume starts, actual root-UI native Go/C/identity/CPU/clock commands and the six independently graded official native Harbor cases passed. Historical allocator/helper cohorts are not relabeled; root UI diagnostic limits are retained explicitly. The selected root's core artifacts match its measured profile.
- [ ] Update every affected caller, test, document and backlog result; remove rejected scaffolding and publish the completed changes without rewriting user history.

