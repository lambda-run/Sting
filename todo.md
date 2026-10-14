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
- [x] Measure C native CPU tuning, optimization and link-time optimization with gcc and clang; require zero warnings and unchanged behavior. All six variants built with the full warning set; clang `-O3 -flto=thin` was 7–35% faster across three interleaved runs but fails `test_nix` from `-O1` up (see the smap divergence in the RAM-env README), so nothing is retained: default gcc `-O2` stays, and the only kept code change is an equivalent bound in `rfc3339_now` covered by the green gcc suite.
- [x] Profile classifier keystroke allocations and repeated command-resolution work; retain full Bash AST semantics and live shell-state invalidation. PATH-lookup cache key no longer concatenates PATH+cwd per validate; concurrent relative-PATH invalidation regression added; benchmarked 372.9k→332.7k B/op on the vector suite with identical verdicts.
- [x] Profile terminal redraws and transcript copies; reduce bytes/allocations without changing synchronized output, UTF-8 boundaries or multiplayer rendering. Unchanged shown editors are no longer re-rendered on settle (idle frame 57→0 B Go, C prompt/style strings reused); two real tmux-found bugs fixed: partial UTF-8 no longer truncated by escape timers (Pending→EscPending) and rapid attached submissions no longer concatenate (bounded hold/replay around RouteMore). Both surfaces pass byte-split UTF-8, wide/combining/VS16/ZWJ, synchronized frames and routed FIFO order.
- [x] Profile actor queues and agent hot-path allocations under parallel load; preserve bounded memory, control-lane cancellation and incarnation fencing. Bounded newest-first transcript materialization and clip-free numbered evidence in both ports: Go 39.8ms/36.8MB→0.53ms/267kB per evidence render, C 7.4ms/1.55GB→1.9ms/2.6MB, with byte-identical outputs and all mailbox/control/stale semantics unchanged.
- [x] Profile SSE/proxy buffering and request-log completion latency; remove unnecessary copies or wakeups without changing streaming, usage or completion-order semantics. Complete SSE usage lines are borrowed without a staging copy (Go 1016→888 B, 26→25 allocs per request); C skips JSON arena parsing only for non-collecting events without literal usage/backslash: 543→132ms CPU and 1,573,760→896 allocations per 128×4096 events, terminal usage 10/73/4 and escaped keys intact; real proxy runs verified exact bytes, completion order and cancellation.

## Evidence

- [x] Record interleaved before/after one-shot startup distributions and their load limits in README and the RAM-environment reference; do not turn overlapping ranges into a general speedup claim.
- [ ] Record before/after distributions for cold one-shot and in-session starts, warm-pool handoff, builds, materialization and RSS on the same machine.
- [x] Exercise zero/one/many HOME overlays, nested submounts, HOME/project overlap, env/host modes, errors and concurrent teardown through the real binaries and full suites.
- [x] Run shared conformance vectors, Go checks, gcc/clang C checks and a real tmux interaction for the integrated sandbox optimization pass.

## SOTA evaluation and next profiles

- [x] State what the existing five-task Haiku benchmark does and does not establish; record canonical Terminal-Bench/SWE-bench requirements, cost/resource accounting gaps and the current submission constraints in [the harness report](bench/harnesses/REPORT.md#what-would-establish-sota).
- [x] Retain 31 interleaved before/after pairs per port/root mode and syscall counts for the metadata pass, with machine, load, raw samples, overlapping ranges and unchanged mount-count caveat.
- [x] Give the benchmark's sanitized environment a credential-safe systemd manager path and verify the delegated cgroup profile; missing delegation must fail a run advertised as RAM/swap-bounded. Both real binaries passed finite scope/leaf RAM, zero swap, OOM-group and memory-delegation checks; removing manager routing failed before model execution. Full-deployment accounting remains separate.
- [x] Add full-deployment cgroup/store/proxy memory, swap and CPU accounting; keep sampled process-tree PSS labeled separately and align cold start/completion timing across harnesses. run.py now records scope/leaf cgroup memory/swap/OOM/CPU for every `sting-*.scope`, samples the proxy tree with the same 50 ms sampler, and adds a per-harness `completion_event_s` with null-reasons. Proven on a real sandbox run (scope 4.57 MiB, leaves 3.40 MiB peak, swap 0, CPU 146 ms; PSS 14.7 MiB labeled apart); `run.py report` still parses all existing results.
- [x] Preserve canonical graded state and emit auditable ATIF trajectories; validate a held-out adapter locally before funded rollouts. Go `sting ask --trajectory DIR` writes ATIF-v1.7 with full-fidelity tool arguments; unpaid fake-server validation passed (exit 0, clean repo, byte-identical transcript/requests with and without the flag, validator: 0 errors). Harbor is not installed, so trajectory load-path validation and the C-port writer remain open; canonical graded-state preservation is by passive recording + clean-repo check.
- [ ] Pin current model/provider/reasoning, dataset digest, harness heads, attempt policy, resource/security profile and a dollar ceiling; run the complete canonical suite with independent grading, all-attempt costs and task-paired uncertainty. **Blocked on spending authorization.** Local unpaid prerequisites exist: delegated resource preflight, per-run proxy token/request accounting, rate-limit pausing, randomized order and tamper checks. Canonical Terminal-Bench 2.0 runs through Harbor (`harbor run -t <dataset/task> -a <agent>`, trajectories ATIF-v1.7) require paid model calls; no dollar ceiling is authorized in this session, so the suite has not been run and no agent-quality number is claimed.
- [x] Profile completion-judge, verifier and transcript/snapshot copies without weakening acceptance or duplicating the existing pre-change check cache. Verifier cached-snapshot and judge-schema phases profiled (Go verifier 54.6 µs/112 kB, C cached snapshot 135 µs/997 kB — no avoidable copy found); transcript and numbered-evidence rendering optimized with byte-identical outputs, and the pre-change check cache untouched.
- [x] Measure store-fit scans at bounded 10k/100k-entry trees with hardlinks and cross-process mutations; then evaluate incremental accounting against exact full scans. Retain [248 timed samples and independent allocated-inode/mutation checks](reference/ram-env/store-scan-results.json); 100k medians fell Go 216.58→73.72 ms and C 164.04→66.93 ms without a persistent cache.
- [x] Measure materialization/NUMA placement and warm-pool bursts at 1/2/4/8 simultaneous starts, including refill, ref changes and cancellation; keep incarnation fencing and resource bounds. Both ports measured the same real Python closure with exact one/eight-worker variants and node-local/spread/unrestricted affinity; retain eight workers and no hard pin. Real runtime bursts/ref/cancellation evidence is retained separately from synthetic overlay timing.


## oh-my-pi auth/login parity (studied; implementation not started)

Reference pinned: can1357/oh-my-pi @ dc37184d as R01 (reference/todo/repos). Both ports already match omp on the core: Anthropic Claude Pro/Max PKCE login (:54545 loopback, paste fallback, oauth-2025-04-20 refresh headers), Codex/ChatGPT subscription login with chatgpt_account_id, lazy refresh preserving foreign fields, multi-account auth.json with round-robin + 429 backoff, plus a Sting-only strength omp lacks — reuse of existing Claude Code and Codex CLI credential stores. Ranked gaps (full evidence matrix: `.bench/auth-parity/auth-parity.json`):

1. `sting logout <provider> [--all|account]` + in-session `/logout` (omp logout.ts:104-142) — ~100 lines/port, one spec sentence.
2. 60 s refresh skew in `Expired()`/`st_cred_expired` (omp refresh.ts:29-47) — one line per port; today a request can race a token expiring mid-flight.
3. Anthropic organization capture + `api/claude_cli/bootstrap` identity fallback (omp anthropic.ts:15-112) — prerequisite for Team/Max multi-org routing; ~80 lines/port.
4. `authorized_at` stamp + 30-day Anthropic re-login warning (grant TTL observed in production; rotation does not extend it — anthropic-constants.ts:9-13).
5. `GET /v1/credentials/check` per-account probe on the proxy (omp auth-gateway server.ts:19-21) — ~60 lines.
6. `.env` file tier for API keys before env vars (omp env-api-key.ts:54-58) + two spec/config.md rows.
7. Deferred: RFC 8628 device-code flow, provider breadth beyond the spec's two (93 more omp rules would break spec §7's cited-constants contract), durable SQLite refresh leases (cross-process only), ranked/affinity selection + provider usage fetch, remote auth broker.

Known risk recorded: single-use refresh tokens + per-process single-flight means `sting proxy` and a concurrent `sting login`/shell can rotate-invalidate each other; omp's durable leases are the proven fix but require a store-format change.

## Browser/WASM feasibility (studied; implementation not started)

Full evidence: `.bench/wasm-browser/wasm-feasibility.json` (17 components, 10 proven impossibilities, 4 architectures). Summary: Sting's brain is portable — actor, classify, term/ui, llm, judge, config and codec are syscall-free; the Store keeps its content-addressed design over an in-memory tier + OPFS with single-writer atomic ops replacing syncfs/renameat2/flock; env builds run the existing `scripts=false` path; agents execute in per-agent WASI containers with a wasm busybox shell and the /commit walk replayed over the container FS. Proven impossible in a pure browser: user/mount/pid namespaces, overlayfs+xattrs/whiteouts, cgroups/pidfds/OOM accounting, ptrace, /proc introspection, listening sockets (proxy, OAuth loopback) and true parallelism (Go wasm is single-threaded; 8-worker pipelines serialize). Fastest MVP order: compile the Go subset GOOS=js, h1-over-fetch (Anthropic's dangerous-direct-browser-access header already sent), xterm.js host.Terminal, Store-over-OPFS worker, WASI spawner with prebuilt tree manifests as static assets, then Diff/Apply + /commit over the container FS. Full fidelity (real /bin/bash, apk scripts/triggers, network, cgroup budgets) requires the bridge architecture: browser UI + local or remote real sandbox (Harbor ASP shape) or full-system emulation (container2wasm/CheerpX) at a large speed cost.
