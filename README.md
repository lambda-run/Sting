# Sting

**Fix a failing test without leaving your Bash prompt.**

Type a command and Bash runs it. Type a request and a coding agent works on a scratch copy of your project. Sting checks the fix against the original code, and you choose which files to bring back.

**[▶ Watch the demo · 24s MP4](docs/media/terminal.mp4?raw=1)** · [Try it on Linux](#try-it-on-linux) · [Explore the sample project](bench/harnesses/tasks/T5/repo)

[![A test run reports three errors. The prompt changes from Bash to the agent, the judge checks the fix, and the developer applies cfg.py and reruns all five tests.](docs/media/terminal.gif)](docs/media/terminal.mp4?raw=1)

*Scripted walkthrough of the [parser task](bench/harnesses/tasks/T5/task.txt). The before-and-after test results are real. The agent exchange and judge verdict are illustrative.*

## One prompt, from failure to fix

| What you type | What happens |
| --- | --- |
| `python3 -m unittest -q` | A green `$` means Bash will run the command. Your directory, aliases and shell variables stay with you. |
| `Fix cfg.py using the rules in its docstring.` | A purple `?` means the agent will take the request. It can edit files and run tests in its own working copy. |
| `/diff` | See which paths the agent changed. Sting’s judge also runs checks against the original and revised code. |
| `/apply main cfg.py` | Copy just `cfg.py` from the main agent into your project. Rerun the tests in your shell. |

You see the route **before you press Enter**. Start a line with `$ ` to force Bash, or press **Alt+Enter** to send it to the agent. Commands you send to Bash act directly on your machine.

## Try it on Linux

The default build uses Go 1.26, Make, Bash and Bun 1.4.0. Agent sandboxes use Linux user namespaces and a systemd user session. See the [environment guide](spec/env.md) for how the working copies are built.

```sh
git clone https://github.com/lambda-run/Sting.git
cd Sting
make build
./bin/sting login claude
./bin/sting
```

Already have `ANTHROPIC_API_KEY` set? Skip the login step. For ChatGPT or Codex, run `./bin/sting login codex` and start with `./bin/sting --model openai/gpt-5.5`. You can also use `OPENAI_API_KEY` with an OpenAI model.

## Try competing fixes or pick up a session elsewhere

- **Try three fixes in parallel.** Run `/spawn 3 Fix the parser without changing its public API`. Each agent gets its own working copy. Use `/agents` to find the runs and `/diff` with an agent name to inspect the changed paths.
- **Pick up the same session over SSH.** Start `sting --session demo`, then run `sting attach demo` from a second terminal on the same host under the same user account. Both terminals share the shell, transcript and agents.
- **Use the terminal in a browser.** The [browser build](browser-linux/) boots Linux and Bash under WebAssembly and runs the native Go and C executables inside the guest.

<details>
<summary><strong>Commands, sign-in and installation</strong></summary>

The root install ships coexisting `sting-go` and `sting-c`, the Go `sting` default, and one complete shared `sting-auth` package with `pi_natives.linux-x64-baseline.node` and `sting-auth.provenance.json`. Pinned Bun 1.4.0 builds the helper with embedded runtime and ESM bytecode; the complete unchanged native addon stays adjacent instead of being copied out of a giant embedded payload at startup. Installed users need neither Bun nor a separate oh-my-pi installation. Use `make install`: copying only an executable is not a complete package.

`sting providers` lists the pinned registry's provider and login capabilities. Use `sting login [provider]`, `sting accounts`, `sting usage`, `sting check` and `sting logout provider`; `claude`, `codex` and `chatgpt` remain supported provider aliases. Credential refresh, account selection, usage and trusted Claude-Code/Codex imports use the actual [oh-my-pi credential-engine contract](spec/protocol.md#7-credentials-and-token-routing). Native environment-key overrides keep their direct fast path.

### Handy commands

| Type this | What it does |
| --- | --- |
| `/help` | Show every command and key |
| `/diff` | Show what the agent changed |
| `/apply` | Copy the agent's changes into your project |
| `/stop` | Stop what the agent is doing (its changes are kept) |
| `/spawn 3 <task>` | Have 3 agents try the same task side by side |
| `/agents` | See your agents and what each is doing |
| `/model provider/model` | Pick which AI model new tasks use |
| Ctrl-C | Clear the line, stop the agent, or interrupt a command |
| Ctrl-D | Quit (on an empty line) |

</details>

<details>
<summary><strong>How routing, scratch copies and shared sessions work</strong></summary>

![When you press Enter, Sting checks whether the line is a real shell command. If it is, it runs in your shell like any terminal. If not, an AI agent does it in a safe copy of your project.](docs/img/what-happens.svg)

![The agent edits and runs code in a scratch copy held in memory. A judge checks that the work really works and sends it back if not. You look at the changes with /diff and copy them into your project with /apply.](docs/img/safe-changes.svg)

![You start Sting with a session name; your other terminals, including ssh logins as the same user, join with sting attach and share one shell and its agents.](docs/img/share-session.svg)

The diagrams are in [docs/img/](docs/img/). Open any `.excalidraw` file at [excalidraw.com](https://excalidraw.com) to edit it.

</details>

## For developers

[Protocol](spec/protocol.md) · [Input routing](spec/classify.md) · [Implementation guide](docs/implementations.md) · [Benchmark report](bench/harnesses/REPORT.md)

<details>
<summary><strong>Go and C implementations, shell behavior and configuration</strong></summary>

## Implementations

Both implementations live on `main` and use one shared contract. Use short-lived
feature branches for changes to either implementation or the specification.

```text
impl/go/    Go implementation, module, tests and build tools
impl/c/     C17 implementation, headers, tests and build tools
spec/       Shared specification, conformance vectors and embedded assets
authengine/ Shared complete provider/auth helper source and pinned package
browser-linux/ Browser terminal, real Linux VM and integration consumers
docs/       Shared documentation and diagrams
reference/  Research manifests and fetched reference material
bench/      Shared benchmark harnesses and recorded results
```

`spec` is a small Go module so the Go implementation can embed the canonical
shell bootstrap, configuration defaults and signing keys directly. Its local
module replacement points at `../../spec`; no generated asset copies or
implementation branches need synchronization. The C build reads the same files.

Both implementations follow [spec/](spec/README.md) and are checked against the same conformance vectors: [classify.tsv](spec/vectors/classify.tsv) (82 routing cases), [envelopes.jsonl](spec/vectors/envelopes.jsonl) (byte-exact wire format) and [bash/core.jsonl](spec/vectors/bash/core.jsonl) (Bash ASTs; the C parser port reproduces mvdan's AST JSON byte for byte on all 303 core and 2700 corpus inputs).

## What works

- **Inverted terminal.** Bash-AST classifier ([spec/classify.md](spec/classify.md)): lines that parse and whose commands all resolve run in a long-lived interactive bash on a PTY (job control, full-screen programs, `cd`, aliases, functions and `$?` persist); prose, questions, contractions and unresolved words go to the agent; open constructs continue on `> `. Live route indicator while typing, `$ ` forces the shell, Alt-Enter forces the agent.
- **Your shell.** `sting` can be the login shell (`chsh`), `$SHELL`, tmux's `default-shell` or a terminal's command ([spec/shell.md](spec/shell.md)): on an interactive terminal it starts the inverted terminal, reading the startup files bash would (`/etc/profile` and `~/.bash_profile` for a login shell, `~/.bashrc` otherwise, `--norc`, `--noprofile`, `--rcfile`; `~/.bash_logout` on exit); everything else (`-c`, scripts, `ssh host cmd`, `scp`, no terminal) is handed to bash unchanged. If the terminal cannot start, it says why and runs bash.
- **Rendering.** Direct TTY writes, no TUI framework: one `write(2)` per flush (≤ 8 ms or 16 KiB), synchronized output, Unicode 14 cell widths, explicit row breaks. The status line shows session, model, agents, the token burn rate (only while a call is active), token totals, sandbox change count and cwd; when the terminal is too narrow it drops whole segments in a fixed order instead of cutting text.
- **Agents.** Tool loop (`bash`, `read`, `write`, `edit`, `done`) with native Anthropic Messages/OpenAI Responses adapters and the pinned oh-my-pi provider transports. API keys and registered provider login flows use one packaged credential engine shared by both ports. `/spawn N task` runs agents in parallel.
- **RAM sandboxes.** Rootless user + mount + PID namespaces. By default (`sandbox.root = "env"`) every sandbox's root is an Alpine environment kept in RAM ([spec/env.md](spec/env.md)): an overlay of the session's identity layer and a content-addressed tree, with the agent's writes in its tmpfs, `apk add` working inside, only the project (at its real path) and `env.host_paths` coming from the host, and no host `$HOME`, runtime dir or environment variables; `/commit AGENT` turns an agent's root changes into a new environment, `/env` shows the environment, pool, store and memory. With `sandbox.root = "host"` the host root stays visible read-only and `$HOME`, `/tmp`, `/var/tmp`, `/dev/shm` writes stay in RAM. Either way the project is an overlay with a tmpfs upper layer; sandboxes are cloned from one template process per session (`sting __env-template`, its init `sting __sandbox-init`), `sandbox.pool` of them wait parked with the agent shell running, each gets its own cgroup leaf under a systemd user scope (`memory.max`, no swap); no capabilities, `no_new_privs`, optional `--no-net`. `/diff` lists changes, `/apply` dumps them to disk. Changes the project ignores (`git check-ignore`) and tool caches (`__pycache__`, `.pytest_cache`, …) are listed dimmed but not applied or judged unless named explicitly.
- **Completion is judged, not claimed.** `done` triggers: a mechanical placeholder scan of the added lines; a verifier model call that writes checks from the task and the original docstrings only, which the harness runs against the code before and after the change in throwaway sandboxes (fixed / regressed / still-failing / stable); and a separate rubric call whose criteria are compiled into a strict JSON Schema (typed constraints) and that sees the changed files, the diff, the post-edit commands and the check results. Unknown counts as fail; five failed verdicts (`judge.max_failures`) stop the agent.
- **Actors and multiplayer.** Bounded mailboxes (count and bytes), a control lane that stop/cancel always get through, incarnation fencing, bounded restarts. `sting serve` / `sting attach` share one session over a Unix socket; peers from other uids or user namespaces are refused. Every terminal shows the same transcript, including each line another member types as `<principal> <dir> $ <command>`; a second terminal of the same user gets its own principal (`human:you#2`), and attached terminals take the model and the shell's aliases/functions from the session.
- **Hooks.** Ten hotkey slots (F1–F10, Alt-1..Alt-0), each a stack of `builtin:`, `shell:` or `llm:` actions, plus event hooks such as `shell.fail`, set in the `[hooks]` table of the configuration.
- **Configuration.** TOML 1.1 ([spec/config.md](spec/config.md)), parsed by Sting's own decoder (passes the official `toml-test` suite): built-in defaults ([default-config.toml](spec/default-config.toml)), `$XDG_CONFIG_DIRS/sting/config.toml`, `~/.config/sting/config.toml`, `STING_MODEL`/`STING_*_BASE_URL`, `--set KEY=VALUE`, then command-line flags. Model, agent limits, judge, sandbox, provider endpoints, proxy, history and hooks; problems are reported per key (`file:line:col: error: …`) and never stop the shell. `sting config show` prints every effective value with its source, `sting config check` validates, `sting config init` writes the documented template.
- **Token routing.** `sting proxy` serves `/v1/messages` and `/v1/responses` with subscription credentials injected, round-robin across accounts, per-request usage log.

</details>

<details>
<summary><strong>Build options and the browser Linux runtime</strong></summary>

## Run

```sh
make build-go && ./bin/sting-go    # Go (also available as ./bin/sting)
make build-c && ./bin/sting-c      # C
make build-all                    # both, without switching branches
```

Subcommands: `classify`, `ast`, `ask` (headless agent task), `llm` (one model turn), `proxy`, `providers`, `login [provider]`, `logout`, `accounts`, `usage`, `check`, `serve`, `attach`, `sandbox`, `bench`, `config path|show|check|init`, `toml` (TOML → tagged JSON), `env build|ls|show|diff|run|shell|commit|rollback|gc|verify` (environments), `shell` (always the terminal), `help`, `version`. Global options `--config FILE` and `--set KEY=VALUE` go before the subcommand or the terminal options (`--session NAME`, `--model M`, `--no-sandbox`, `--no-net`, `-l`/`--login`, `-i`, `--noprofile`, `--norc`, `--rcfile FILE`). Native executables require Linux user namespaces and overlayfs.

### Browser Linux

The [browser runtime sources](browser-linux/) boot a real Linux kernel, systemd user manager and Bash under QEMU compiled to WebAssembly. `sting-go` and `sting-c` inside the guest are native Linux executables, not JavaScript substitutes for the harness or its tools.

From this repository root, with Bun 1.4.0, Go, make, Node/npm, Docker BuildKit and network access:

```sh
bun browser-linux/build.mjs
bun browser-linux/check-artifacts.mjs
bun browser-linux/serve.mjs
```

Open `http://127.0.0.1:8788/`. The loopback server supplies the COOP/COEP isolation required by shared WebAssembly memory. Generated SDK checkouts, binaries and browser assets stay under `browser-linux/.deps/` and `browser-linux/public/`; the runtime/source/image pins and patch checksum are in `browser-linux/runtime.lock.json`. The complete packaged AuthEngine and its baseline native addon accompany both executables.

Public artifacts use a frozen version prefix for coherent scripts/workers and separate content-addressed payload URLs for cross-build cache reuse. Keep `public/.asset-store` when refreshing producer outputs: it preserves bytes behind old immutable URLs. Current pointers, authentication/session APIs and WebSocket upgrades remain uncached. Browser cache heuristics still apply; immutable headers do not guarantee that a large data package is stored.

- **Terminal and tools:** real Bash, native ELF compilation, Linux namespaces, cgroup memory limits and the two harnesses' sandbox copy-up/Apply paths. The guest TTY receives xterm's actual geometry before Bash starts, so native status lines and wrapping use the displayed terminal dimensions. `sting-browser-smoke` exercises these inside the VM, including the exhaustive MMU, REP and executable-cache consumers, an actual OOM kill and a separate swap control.
- **Networking:** the explicitly selected authenticated host relay carries general guest TCP/UDP traffic. Browser Fetch is a different transport with Fetch/CORS restrictions; it is not a replacement for arbitrary sockets.
- **Persistence:** Freeze + save commits the frozen ext4 disk atomically to OPFS, including the mutable guest root overlay, then thaws the guest. Restore starts a new runtime against that committed disk; it does not restore user RAM/CPU state. Save is gated by the observed idle top-level shell, and the running VM can make further unsaved changes.
- **Startup:** builds may include an immutable native-preboot checkpoint, taken before runtime bindings, networking, the writable disk or user processes. `?startup=cold` fetches only the base package and forces a complete Linux boot; `?startup=resume` also loads the separately packaged checkpoint. Consumed checkpoint storage is released after incoming migration. Every start consumes fresh platform entropy and RTC time, gets a fresh runtime UUID/capability, and keeps the committed OS machine-id distinct from transient runtime identity. Preboot reuses kernel boot layout: it is not fresh per-launch KASLR or a tenant-isolation reset.
- **Credentials:** guest-owned AuthEngine/storage is the default. The complete helper and unchanged native addon are installed as metadata-known, read-only native files; their bodies load on first consumer open rather than before Bash readiness. Explicit host mode uses native Go/C WebSocket clients for lifecycle and provider/account commands, avoiding guest Bun transport startup while preserving guest-owned operation. Each VM gets a fresh relay-bound capability, revoked at stop/disconnect; browser-facing metadata is redacted and private credential-resolution routes stay inaccessible. Guest root can inspect its own store; use the real environment sandbox and no-network mode for untrusted tools, not general relay access as a tenant-isolation claim.

The runtime uses host-backed time, real platform-crypto entropy through virtio-rng, and normal HPET/ACPI discovery. Native preboot and Wasm expose the same real virtual-nanosecond TSC unit, so saved Linux clock calibration remains valid. KASLR, APIC and the clocksource watchdog remain enabled. The executable-cache regression consumer changes only the second page of a spanning instruction; both physical pages must participate in TB invalidation. These runtime checks are separate from paid model-quality evaluations.

Execution backends are explicit build profiles in `runtime.lock.json`: `asyncExecution: "jspi"` pairs with `nativeLongjmp: true` and requires browser `WebAssembly.Suspending`/`WebAssembly.promising`; `"asyncify"` pairs with `false` on the pinned SDK. There is no silent runtime backend fallback. The selected `generated-qapi-os-no-lto` policy requires the whole QEMU/dependency `-O3 -flto` baseline, applying `-Os -fno-lto` only to generated QAPI C units; hot interpreter/TCG/helpers and final linking keep their normal optimization. Multiple guest CPUs require matching `guestCpuCount` and `tcg.thread: "multi"`. `check-artifacts.mjs` verifies executable argument data, immutable resource/source bindings and the complete produced package.

The guest's OpenSSL curl flavor uses the full Debian hashed CA directory for lazy issuer lookup instead of parsing the entire bundle after opening a connection. It is built from the authenticated, independently checksummed Debian security source package with its existing protocol/features and security patches; only that default configure option changes. The complete PEM bundle remains installed, explicit CA-file overrides still work, and peer/hostname verification remains enabled. Source, configure and package provenance is retained at `/usr/local/lib/sting-browser/curl-build/` in the guest.

For isolated verification without reading a real user's credential files, run `bash browser-linux/probe-server.sh` in one terminal, then `bun browser-linux/proof.mjs` in another. Set `CHROMIUM` to a JSPI-capable executable; the measured host uses `/usr/bin/google-chrome-stable` (149), while its system Chromium 133 cannot run this backend. Keep an isolated observer's `TMPDIR` short enough for Chromium's Unix socket paths. The proof uses echo-resistant commands in the same interactive Bash and structured completion/exit assertions, not terminal wording or command echoes. Normal source builds rebuild the complete default auth helper; explicit prebuilt candidates retain their independently checked package pins. A native-only refresh cannot upgrade an old emulator/package ABI: first perform a complete build (or `--prebuilt FILE --rebuild-runtime`).

`STING_BROWSER_PROOF_OUTPUT` selects a fresh owned evidence directory instead of overwriting a retained `.deps/proof` run. Existing proof files need not be chmodded or deleted to run a new observation.

The selected default is `dlmalloc`, one guest CPU, JSPI/native Wasm longjmp, whole-build LTO, WasmFS and independently rebound native preboot. It favors measured sequential tool/I/O execution; the separately verified two-CPU profile has lower observed resume latency. [Repeated cold/resume medians and complete-runtime measurements](reference/ram-env/README.md#repeated-boot-measurements-and-selected-default), source/artifact pins and diagnostic limits are retained in [the browser evidence](reference/ram-env/browser-linux-results.json). These unpaid protocol checks are not paid model-quality or human-provider authorization results.

The [follow-on optimization evidence](reference/ram-env/README.md#follow-on-wasm-linux-optimization-candidates) distinguishes demonstrated cache-transfer/compiled-size savings from unproven boot/CPU gains. JIT promotion stays at `1500`; lower thresholds increased compilation/cache churn. Required Linux services and dynamic restored-root preparation remain enabled.

</details>

<details>
<summary><strong>Measurements, benchmark comparisons and limitations</strong></summary>

## Measured on this host

Earlier `sting bench` runs (not rerun by this sandbox-only optimization pass; same workloads in both builds; 64-CPU Linux 6.8, go1.26.0 `-ldflags '-s -w'`, gcc 12.3 `-O2`):

| Measurement | Go | C |
| --- | ---: | ---: |
| idle RSS (bench process) | 7.8 MB | 2.0 MB |
| classify, real `$PATH` | 17–19 µs | 4.0 µs |
| Bash parse throughput | 7.9 MB/s | 26–29 MB/s |
| actor ping-pong | 220 k msg/s | 430 k msg/s |
| SSE stream (local fixture) | 0.76 M tok/s | 4.3 M tok/s |
| peak RSS over the bench | 22.8 MB | 5.8 MB |

One-shot sandbox start, before/after the first optimization pass: `sting --set sandbox.root=MODE sandbox -- /bin/true` from `/tmp/sbx`, 11 interleaved runs per build/mode/revision, alternating before/after order. This is whole-CLI wall time, including config, the store check, systemd scope request, setup and teardown. Original sources: Go `e7256b7`, C `525e339`.

| Build / root mode | Before median | After median | Change |
| --- | ---: | ---: | ---: |
| Go / env | 174.02 ms | 172.05 ms | −1.1% |
| Go / host | 847.60 ms | 824.86 ms | −2.7% |
| C / env | 120.89 ms | 134.76 ms | +11.5% |
| C / host | 751.71 ms | 701.75 ms | −6.6% |

The shared host was heavily loaded (one-minute load 149 → 153); every before/after range overlaps. These are observations, not a general speedup claim. C mounts disjoint HOME overlays with four workers; Go avoids parsing allocations, redundant stat/open work and empty/single-plan workers. The original C trace made 890 `mount` calls around this HOME's then-current 37 FUSE mounts. Full ranges, paired deltas and verification are in [reference/ram-env/README.md](reference/ram-env/README.md#sandbox-optimization-pass).

The second pass removes per-overlay metadata work without weakening containment: flat HOME upper/work directories, exact-mode mkdir under a helper-only zero umask restored before commands, and target creation only when the first mount reports `ENOENT`. Go `c5b90a8` and C `28813e8` are the baselines. On 31 interleaved pairs per port/mode at load 67.2 → 67.5, host medians were Go 460.77 → 446.68 ms and C 416.92 → 402.96 ms (median paired changes −2.6% and −2.5%). Both traces removed 833 mkdirs, 837 chmod calls and 834 target stats; mount count did not fall (841 → 842, including one failed first attempt for the hidden `/tmp` project). Ranges still overlap, and env medians were effectively unchanged. [Raw samples, kernel constraints and verification](reference/ram-env/README.md#sandbox-metadata-pass).

The fresh-store scan pass keeps exact full scans rather than a stale incremental total: 32 inode shards, a frozen object phase for lock-free tree hardlink lookup, and allocation-free Go fstatat names. On 31 paired 100k-entry scans per port, medians fell Go 216.58→73.72 ms and C 164.04→66.93 ms; both match independent allocated-inode sums through external replacement, truncation and unlink. Refill fixes fence env/tree incarnations, preserve pending Go demand and avoid cloning cancelled queued C requests. [Measurements and consumer verification](reference/ram-env/README.md#fresh-store-scans-and-refill-lifecycle) are separate from [complete-package, deployment and unpaid canonical-adapter verification](reference/ram-env/README.md#complete-packages-deployment-and-canonical-verification). No new paid model-quality result is implied.

Earlier session measurements: a sandbox taken from the warm pool, with its shell already running, is ready in 83–157 µs (C) and about 100 µs (Go); a cold sandbox from the session's template takes 9.5 ms (C) and 23 ms (Go) in env mode. A warm `sting env build` of the default world (73 Alpine packages) takes 11–25 ms (Go) and 1.4 ms (C); a cold one about 1.7 s from the network into RAM, and 2.1 s with `env.store = "disk"`.

Interactive `sting` idle RSS after settling: Go 9.4 MB; C 1.5 MB (it releases unused code pages after 2 s idle; glibc alone is 1.5 MB). A live TLS model call raises the peak (Go 17.4 MB, C 8.3 MB with OpenSSL loaded). The sub-2 MB target is met by the idle C terminal only.

## Against other harnesses

[bench/harnesses/REPORT.md](bench/harnesses/REPORT.md): 5 small Python tasks × 3 runs, `claude-haiku-4-5` for every harness, every model call through a fresh `sting proxy` (one token ledger), success = visible and hidden tests passing on disk afterwards.

These results are not SOTA evidence. The [evaluation standard and next targets](bench/harnesses/REPORT.md#what-would-establish-sota) require canonical held-out tasks, auditable trajectories, all-attempt cost accounting, matched enforced resources and paired uncertainty. No new paid model evaluation was run for the sandbox optimization.

| Harness | Passed | Proxy tokens / passed task | Wall s / passed task | Peak tree PSS (median) |
| --- | ---: | ---: | ---: | ---: |
| Sting Go, judge v3 | 14/15 | 411,806 | 199.0 | 34.2 MiB |
| Sting C, judge v3 | 13/15 | 355,543 | 192.3 | 24.5 MiB |
| Sting Go, judge v1 | 12/15 | 142,391 | 77.6 | 19.1 MiB |
| NAC (direct) | 12/15 | 145,463 | 45.5 | 116.8 MiB |
| Hermes | 11/15 | 124,957 | 46.5 | 187.2 MiB |
| Sting C, judge v1 | 10/15 | 152,355 | 86.3 | 8.9 MiB |
| NAC (orchestrator) | 10/15 | 500,216 | 181.6 | 126.9 MiB |
| RLM | 4/15 | 735,596 | 305.4 | 68.3 MiB |

Judge v1 passed 3 (Go) and 5 (C) runs that failed the hidden tests; v3's differential spec checks cut that to 0 and 2 at roughly 2.5–3× the tokens. An intermediate v2 gate that could not discard defective checks fell to 6/15 and stays in the report as a negative result. Wall times include a shared, heavily loaded host.

## Not done yet

macOS/Metal front end, ZFS-in-RAM backend (not needed: environments are content-addressed trees on tmpfs, see [reference/ram-env/README.md](reference/ram-env/README.md)), and the full-fidelity language layer for languages other than Bash described in the prior designs. "TMC's MetalX" from todo.md could not be identified (candidates in [reference/todo/README.md](reference/todo/README.md)); "NAC" is taken to be `arcee-ai/nac`.

</details>

<details>
<summary><strong>Development checks and conformance tests</strong></summary>

## Development checks

Go requires Go 1.26; C requires a C17 compiler and OpenSSL development headers.
Both require Linux, Make and Bash; source builds of the shared auth package also require pinned Bun 1.4.0. Run from the repository root:

```sh
make test-go       # Go unit and integration tests
make test-c        # C unit and integration tests
make test-auth     # isolated complete-engine and remote lifecycle checks
make conformance  # shared vectors plus direct binary parity checks
make check        # Go formatting/vet/style, both suites, auth lifecycle, conformance
```

For focused Go commands, use `cd impl/go` before `go test ./...`. The original Go
module/import path is unchanged. `make -C impl/c test` runs C tests with paths to
shared fixtures resolved from that directory. Namespace, cgroup and optional
reference-suite tests may skip when their host prerequisites are absent; inspect
the reported reasons. The CI workflow runs both implementations on every PR.
See [the migration notes](docs/implementations.md) for source revisions and scope.

The `unified_layout_integration` cohort in [the canonical evidence](reference/ram-env/canonical-adapter-results.json) records the root checks, complete root/focused installs and six fresh official Harbor success/failure/cancellation cases. All six passed independent full-root grading and official ATIF validation. Earlier standalone-layout cohorts remain separately labeled.

</details>
