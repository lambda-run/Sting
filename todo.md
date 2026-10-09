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
- [ ] Profile Go template/init re-exec and command teardown separately; remove redundant startup work without raw-forking a live Go runtime or bypassing PID 1.
- [ ] Measure overlay concurrency on this CPU, including namespace-lock contention; select the worker count from measurements rather than assuming 64 workers are faster.
- [ ] Inject pthread-creation failure and parallel overlay failures; prove fallback stripes, error handoff and joined workers on every failure path.
- [ ] Measure warm-pool misses, refill and ref changes under concurrent agent creation; keep parked shells ready and never reuse a sandbox for the wrong environment, project, network or size.
- [ ] Reduce repeated per-agent mount-plan work where template-owned state is immutable; preserve detection of changing project mounts and disappearing HOME entries.

## Environment store and packages

- [ ] Profile RAM fit and `/env` inode walks; design incremental accounting only with cross-process changes, hardlinks, eviction and GC accounted for exactly.
- [ ] Tune materialization and object-copy workers for this machine's NUMA/cache layout; measure directory partitioning, allocations and descriptor reuse.
- [ ] Profile the warm resolve/build path; avoid repeated index and manifest parsing without weakening signature checks, TTL or input-based cache invalidation.
- [ ] Tune extraction, hashing and decompression using hardware SHA/AVX2 where supported; reduce copies and buffer churn before adding instructions.
- [ ] Tune disk group-commit and RAM write-behind batch sizing/concurrency; retain file durability before rename and failure cleanup.
- [ ] Reduce cold `nix:` resolution overhead through existing Hydra/path caches and concurrent independent work; respect the upstream rate limit and signed narinfo/NAR verification.

## Build and runtime hot paths

- [ ] Measure Go `GOAMD64=v3` and representative profile-guided builds; keep only measured wins and verify the complete contract.
- [ ] Measure C native CPU tuning, optimization and link-time optimization with gcc and clang; require zero warnings and unchanged behavior.
- [ ] Profile classifier keystroke allocations and repeated command-resolution work; retain full Bash AST semantics and live shell-state invalidation.
- [ ] Profile terminal redraws and transcript copies; reduce bytes/allocations without changing synchronized output, UTF-8 boundaries or multiplayer rendering.
- [x] Fix owner-side routed-input/PTY ordering in Go and C, including cwd after `cd`; render once before dispatch and preserve the attached terminals' FIFO stream.
- [ ] Profile actor queues and agent hot-path allocations under parallel load; preserve bounded memory, control-lane cancellation and incarnation fencing.
- [ ] Profile SSE/proxy buffering and request-log completion latency; remove unnecessary copies and wakeups without changing streaming, usage or completion-order semantics.

## Evidence

- [x] Record interleaved before/after one-shot startup distributions and their load limits in README and the RAM-environment reference; do not turn overlapping ranges into a general speedup claim.
- [ ] Record before/after distributions for cold one-shot and in-session starts, warm-pool handoff, builds, materialization and RSS on the same machine.
- [x] Exercise zero/one/many HOME overlays, nested submounts, HOME/project overlap, env/host modes, errors and concurrent teardown through the real binaries and full suites.
- [x] Run shared conformance vectors, Go checks, gcc/clang C checks and a real tmux interaction for the integrated sandbox optimization pass.

## SOTA evaluation and next profiles

- [x] State what the existing five-task Haiku benchmark does and does not establish; record canonical Terminal-Bench/SWE-bench requirements, cost/resource accounting gaps and the current submission constraints in [the harness report](bench/harnesses/REPORT.md#what-would-establish-sota).
- [x] Retain 31 interleaved before/after pairs per port/root mode and syscall counts for the metadata pass, with machine, load, raw samples, overlapping ranges and unchanged mount-count caveat.
- [ ] Give the benchmark's sanitized environment a credential-safe systemd manager path and verify the delegated cgroup profile; missing delegation must fail a run advertised as RAM/swap-bounded.
- [ ] Add full-deployment cgroup/store/proxy memory, swap and CPU accounting; keep sampled process-tree PSS labeled separately and align cold start/completion timing across harnesses.
- [ ] Preserve canonical graded state and emit auditable ATIF trajectories; validate a held-out adapter locally before funded rollouts. Project-only apply cannot represent every Terminal-Bench task.
- [ ] Pin current model/provider/reasoning, dataset digest, harness heads, attempt policy, resource/security profile and a dollar ceiling; run the complete canonical suite with independent grading, all-attempt costs and task-paired uncertainty.
- [ ] Profile completion-judge, verifier and transcript/snapshot copies without weakening acceptance or duplicating the existing pre-change check cache.
- [ ] Measure store-fit scans at bounded 10k/100k-entry trees with hardlinks and cross-process mutations; then evaluate incremental accounting against exact full scans.
- [ ] Measure materialization/NUMA placement and warm-pool bursts at 1/2/4/8 simultaneous starts, including refill, ref changes and cancellation; keep incarnation fencing and resource bounds.

