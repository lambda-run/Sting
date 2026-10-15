# Cross-harness benchmark: Sting vs Hermes, RLM, NAC

This is the todo item "Benchmark against other harnesses (Hermes, RLM, NAC) on speed and token efficiency".

Every model call from every harness went through its own fresh `sting proxy`, one per run. Tokens, request counts and model time are therefore taken from one accounting source (the proxy's `GET /v1/usage` and `GET /v1/requests`), not from each harness's own reporting.

All numbers below come from `results/2026-10-08.jsonl`, which has one line per attempted run. The tables in "Results" are the verbatim output of `python3 run.py report results/2026-10-08.jsonl`, and "Install footprint" is the verbatim output of `python3 run.py footprint`.

## Headline

Counted cells: 6 harness configurations × 5 tasks × 3 repetitions = 90. All runs used `claude-haiku-4-5` over `/v1/messages` with reasoning off.

The table below is an excerpt of the generated headline table further down:

| harness | passed | proxy tokens / passed task | wall s / passed task | median wall s | peak tree PSS MiB (median) |
|---|---|---|---|---|---|
| sting-go | 12/15 (80%) | 142,391 | 77.6 | 56.2 | 19.1 |
| sting-c | 10/15 (67%) | 152,355 | 86.3 | 51.7 | 8.9 |
| hermes | 11/15 (73%) | 124,957 | 46.5 | 29.1 | 187.2 |
| rlm | 4/15 (27%) | 735,596 | 305.4 | 45.5 | 68.3 |
| nac (orchestrator) | 10/15 (67%) | 500,216 | 181.6 | 121.2 | 126.9 |
| nac-direct | 12/15 (80%) | 145,463 | 45.5 | 28.5 | 116.8 |

### Reading the table

**Success.**
- On these five small Python tasks with Haiku 4.5, Sting Go and NAC direct passed the most cells (12/15).
- No harness passed T1: the hidden `max_len` word-boundary rule in the docstring was missed by everyone (see the per-task table).

**Tokens.**
- Hermes and NAC direct use the fewest tokens per passed task. Sting Go is about 14% above Hermes.
- Sting sends far more *uncached* input: about 18–22 k per passed task, against about 70 for Hermes and NAC direct. Its cache-read share is 67–70%, against 91–92% for those two.
- About 27% of Sting's output tokens and 8% of its input tokens are spent on its completion judge.
- NAC's default orchestrator topology costs about 3.4× NAC direct.
- RLM never hits the prompt cache (0%), because it sends non-streaming requests without `cache_control`. It also often runs out its 30-iteration budget.

**Wall time.**
- Sting is the slowest of the successful harnesses per run: median 52–56 s, against 28–29 s for Hermes and NAC direct.
- Almost all of Sting's time is model time. Its non-model time is 0.3–1.8 s per run (per-task table), and its first request goes out 0.01–0.05 s after launch, against 5.4 s for Hermes.
- The gap comes from more requests per run (judge calls plus more agent turns) and more output tokens, not from harness overhead.

**Memory.**
- Peak PSS of the whole process tree, including the agents' tool subprocesses (e.g. `python3 -m unittest`): Sting C about 9 MiB, Sting Go about 19 MiB, RLM about 68 MiB, NAC about 117–127 MiB, Hermes about 187 MiB.

**Sting's judge.**
- The judge said PASS on every Sting run. 3/15 (Go) and 5/15 (C) of those runs then failed the hidden tests: all six T1 runs, plus Sting C on T5 twice.

**Token accounting.**
- The proxy totals and each harness's own totals agree exactly wherever a harness reports them: Hermes, NAC, Sting's `agent+judge` line, and RLM's successful runs.
- No harness traffic bypassed the proxy. Hermes reported 0 auxiliary calls.

### What would establish SOTA

The five-task results above and the T5-only P7 follow-up do **not** establish state of the art. They measure older heads and one small model/task distribution. Judge v3 improved Go from 12/15 to 14/15 on this suite, but proxy tokens per pass rose from 142,391 to 411,806 and wall seconds per pass from 77.6 to 199.0. Treat success, cost, latency and containment as separate axes; an idle-RSS or sandbox-start win is not an agent-quality win.

Before funding another model run:

1. Pin every harness commit, model/provider/reasoning setting, task digest, prompt, attempt policy and dollar/token/time budget. Use paired tasks, interleaved runs and a held-out suite; publish every attempt, including retries, OOMs, timeouts and provider errors. Report task-paired uncertainty and success/cost curves, not only a winner's median.
2. Use an independent canonical verifier, hidden from the agent. Preserve complete evaluated state, patches and trajectories; project-only `/apply` is insufficient for tasks whose graded artifacts live in the sandbox root or HOME. Do not weaken the completion judge to buy speed, or add another pre-change verifier cache: that cache already exists.
3. Count all agent, judge, verifier and retry usage. Separate uncached input, cache writes, cache reads and output; apply pinned provider prices. Token totals are not dollars. Measure cold setup-to-completion separately from warm first-useful-output, final completion, tails and useful tasks per second.
4. Enforce and record the same resource/security profile. `base_env` now allowlists `XDG_RUNTIME_DIR` and `DBUS_SESSION_BUS_ADDRESS` without provider credentials. By default, Sting rows preflight the real host-root template/leaf path and require finite scope/leaf RAM limits, zero swap, group OOM and memory-controller delegation before a model call. Missing delegation fails; `--resource-profile observational` explicitly allows it and labels the row observational. Preflight time/limits and verification status are recorded separately; this calibration warms host-root setup and is not evidence of full-deployment RAM or the later ask's peak. Other harness rows remain observational. Existing 50-ms process-tree PSS excludes the proxy and does not account for unmapped tmpfs/store pages or kernel memory: retain it as a process metric, add full deployment cgroup memory/swap/CPU measurements, and record CPU placement, NUMA and host load. Merely wrapping the driver in a scope is insufficient: Sting's separately requested scope can move the template outside it. [Infrastructure alone changes agent benchmark scores](https://www.anthropic.com/engineering/infrastructure-noise).

External target: [Terminal-Bench's current submission rules](https://github.com/harbor-framework/terminal-bench/blob/main/leaderboard/SUBMIT.md) require the exact pinned dataset, default resources/timeouts, every task, at least five trials per task, error trials scored zero and auditable ATIF trajectories for rewarded trials. The current [validator](https://github.com/harbor-framework/terminal-bench/blob/main/leaderboard/src/leaderboard/ci/static_analysis.py) pins 66 tasks (at least 330 trials per configuration). Community submissions are currently closed for Terminal-Bench 4.0; only maintainer-run entries are accepted. Freeze the actual dataset and rules at run time rather than treating today's count as permanent.

For repository repair, use a full SWE-bench system evaluation and its [submission checklist](https://github.com/SWE-bench/experiments/blob/main/checklist.md): one submitted prediction per instance, no evaluator test lists or hints exposed to the agent, no solution lookup, and public logs/trajectories. A custom Sting harness is not a model-only Bash-only comparison.

No new paid model evaluation was run for the sandbox/store optimizations. [248 paired fresh-store scan samples](../../reference/ram-env/store-scan-results.json) show 100k-entry medians Go 216.58→73.72 ms and C 164.04→66.93 ms while preserving fresh cross-process accounting. Runtime ref/cancellation regressions and host/env 1/2/4/8 bursts passed; these are local runtime results, not agent-quality evidence. Next profiles include materialization/NUMA placement and judge/transcript copies. A dollar ceiling and canonical-task adapter must precede a funded leaderboard campaign.

## Method

### Tasks

The five task templates are in `tasks/T1`–`tasks/T5`. Each has:
- `repo/`, a tiny stdlib-only Python package with visible `unittest` tests in `tests/`;
- `hidden/`, extra tests that are copied in only after the run;
- `task.txt`, the task sentence.

There is no AGENTS.md anywhere.

| ID | kind | task |
|---|---|---|
| T1 | bugfix | `textkit/slug.py: slugify()` does not collapse separator runs and drops non-ASCII letters. The docstring also specifies `max_len` word-boundary truncation, which is checked only by the hidden tests. |
| T2 | feature | add `-` (stdin, also the default with no files) and `--json` to the argparse `wc.py` CLI. Tests use subprocess. |
| T3 | algorithm | implement `LRUCache` (O(1), `capacity == 0`, `len`, `in`). The hidden tests include a 10k-operation randomized comparison against an OrderedDict reference and a 200k-operation timing bound. |
| T4 | multi-file refactor | move `parse_date` from `app/util.py` to a new `app/dates.py` as `parse_iso_date`, update 3 call sites, and keep `app.parse_date`. The hidden tests check the import graph through the AST, plus behaviour. |
| T5 | debug from CI log | an INI parser mishandles inline comments and continuation lines. The failing CI output is pasted into the prompt (`tasks/T5/task.txt`). |

Before the benchmark, each task was checked against a reference solution: visible and hidden tests pass with it, and the visible tests fail on the template. The reference solutions are not kept.

### Prompt

The prompt is identical for every harness:

```
Repository at <ABS_REPO>. <task.txt> Run `python3 -m unittest -q` from the repo root until it passes. Do not modify tests/. Stop when done.
```

### Per-run wrapper (`run.py`, function `run_one`)

1. Copy the template to `.bench/runs/<date>/<harness>-<task>-r<rep>-<time>/repo`, then `git init`, commit, and tag `base`.
2. Start `sting proxy --listen 127.0.0.1:<free port>` as its own session. The proxy is outside the measured process tree. Its environment is only `HOME` and `PATH`, so it uses the machine's Claude Code subscription login.
3. Run the harness under a 900 s timeout, in a from-scratch environment (`base_env`). That environment has:
   - `PATH` with `python3` pinned to `/usr/bin/python3`, which is 3.10;
   - a per-run `HOME` and `TMPDIR`;
   - no inherited API keys or base URLs. The only credential is a placeholder key, which reaches nothing except the proxy.
4. A 50 ms sampler records:
   - the sum of `Pss` from `/proc/<pid>/smaps_rollup` over the whole tree, found by walking `/proc/<pid>/task/*/children`;
   - the root's VmRSS and VmHWM;
   - the number of processes in the tree.
5. Collect `/v1/usage` and `/v1/requests`, then stop the proxy.
   - `model_time_s` is the union of the logged request intervals.
   - `non_model_time_s` = `wall_s − model_time_s`.
   - `first_request_s` is the first request start minus harness launch.
6. Tampering check: `git diff base -- tests/` plus untracked files in `tests/`. If anything changed, `tests/` is restored from `base` before scoring. No run tampered.
7. Copy the hidden tests into `tests/` and run `python3 -m unittest -q` (120 s cap). `tests_pass` means all tests passed, visible and hidden.
8. Write one JSON line. Bulky state (the repo, HOME, harness homes, the NAC store) is deleted. Logs, capped at 4 MiB per stream, are kept along with the final diff and the request log.

### Full-deployment accounting and trajectories

Full-deployment measurements use one exclusive cgroup ancestor containing harness preparation, the native store, proxy and sandbox scopes. Its kernel `memory.peak`, swap, OOM events and `cpu.stat` are not sums of independently sampled peaks. Process-tree PSS, per-sandbox calibration and the aligned `completion_event_s` remain separately labeled; missing observations retain explicit reasons. [Retained deployment evidence](../../reference/ram-env/deployment-accounting-results.json) and [native runtime distributions](../../reference/ram-env/native-runtime-results.json) state their workload, source, package and memory-accounting boundaries. Historical result lines are not retroactively assigned these newer measurements.

Both Go and C support `sting ask --trajectory DIR` and write official ATIF-compatible trajectories with complete tool arguments, observations, visible control events and reported usage. Harbor 0.24.0 exercised each complete adjacent native package on unpaid success, provider-failure and mid-stream-cancellation fixtures. For every case, the stopped full Docker task root was retained without project Apply, an independent grader was introduced after Sting exited, the outside-project artifact and canonical HOME/TMPDIR/XDG markers were verified, and the official ATIF validator accepted the trajectory. [Exact commands, binary/helper/native-addon hashes, provenance and all outcomes](../../reference/ram-env/canonical-adapter-results.json) are retained, including earlier package evidence rather than relabeling old digests.

These are adapter, transport and graded-state checks, not paid canonical-dataset scores or model-quality results. Judge/verifier conversations unavailable to the CLI and unreported costs/usage remain explicit omissions. The complete baseline native addon is part of each uploaded package; Go and C helper executables have their own recorded hashes, with no bit-identical executable claim.

Ordering and limits:
- The run order is randomized; the seed is in each line.
- If a harness had 3 consecutive infrastructure failures (no successful model response), it was stopped.
- From the second batch on, a rate-limited account pauses the whole matrix instead (see Deviations).

### Harness configurations

All harnesses used the model `claude-haiku-4-5` over `/v1/messages` with reasoning off.

**sting-go / sting-c**
- Command: `sting ask --model anthropic/claude-haiku-4-5 --dir <repo> --apply "<prompt>"`, with `STING_ANTHROPIC_BASE_URL=<proxy>` and `STING_ANTHROPIC_API_KEY=placeholder`.
- The agent works in Sting's RAM overlay sandbox, and `--apply` writes its changes to disk when the judge passes.
- Self-reported tokens are parsed from the final `tokens: agent … ; agent+judge total …` line (go `cmd/sting/cmd_ask.go:172-173`).
- The agent never enables thinking.

**hermes**
- Command: `hermes -z "<prompt>" --provider sting -m claude-haiku-4-5 --reasoning none -t terminal,file --usage-file … --ignore-rules`, with a per-run `HERMES_HOME/config.yaml` containing:
  - a named provider `sting`: `api: <proxy root>`, `transport: anthropic_messages`, `context_length: 200000`, `discover_models: false`;
  - `agent.max_turns: 50`;
  - memory and title generation off;
  - `terminal.backend: local`;
  - `security.allow_lazy_installs: false`.
- A named provider is needed because a plain `provider: anthropic` with a loopback `base_url` is silently replaced by api.anthropic.com (hermes `hermes_cli/runtime_provider.py:344-360`).
- Self-report comes from the `--usage-file` JSON, which includes the auxiliary calls.

**rlm**
- Driver: `adapters/rlm_run.py`, which runs `RLM(backend="anthropic", environment="local", max_iterations=30, max_timeout=880, backend_kwargs={max_tokens: 8192})`.
- `rlm/clients/anthropic.py` builds `anthropic.Anthropic(api_key=…)` with no `base_url`. The SDK reads `ANTHROPIC_BASE_URL`, so that variable is set to the proxy (anthropic 0.87.0 `_client.py:234`).
- The context names the absolute repo path, because the REPL runs in a temp dir.
- Self-report comes from `usage_summary`. It is only available when `completion()` returns.

**nac (orchestrator)**
1. Start `nac-web -C <repo> -y --no-open --port <p> --store-path …` with a per-run `NAC_HOME`. `cold_start_s` runs from launch to `GET /health` 200.
2. `POST /sessions` with `{behavior: "orchestrator", backend: "anthropic-messages", model, base_url: <proxy root>, api_key_env: "ANTHROPIC_API_KEY", reasoning_effort: null, light_model: null}`.
3. `POST /sessions/{id}/runs`, then follow the SSE stream until `run_completed` / `run_failed` / `run_cancelled`.

`wall_s` covers POST /runs to the final event. `process_wall_s`, which includes server start and teardown, is also recorded. Self-report:
- tokens: `GET /sessions/{id}` → `response_timing.token_usages`;
- calls: the count of `token_usage_updated` SSE events.

**nac-direct** is the same as nac, except `behavior: "direct"` and `PUT /sessions/{id}/permissions/mode {"mode":"auto_approve"}` before the run.

## Environment

**Hardware and OS**
- AMD EPYC 7551P, 32 cores / 64 threads, 1 socket.
- 1007 GiB RAM.
- Ubuntu 22.04.4 LTS, Linux 6.8.0-138-generic.
- Shared host: other agents ran builds and stress tests at the same time. Each line records `loadavg_1m`, which ranged from 1.7 to 100.3 across the runs.

**Scoring interpreter:** `/usr/bin/python3` 3.10.12, used by the agents' test runs and by the scorer.

**Toolchains:** go 1.26.0, gcc 12.3.0, rustc 1.98.1 (for NAC), uv 0.11.21.

**Runs:** started between 2026-10-08 02:41 and 05:00 UTC, in three batches with seeds 1341085488, 513971493 and 918429568.

### Versions

| component | commit / version | binary sha256 (prefix) | notes |
|---|---|---|---|
| Sting Go (harness) | `go` @ a8d7fde | d82b04047a39 | `git archive go` + `make build`. The binary prints version `3fd3e08` because the Makefile takes the enclosing checkout's HEAD, not the archived commit. |
| Sting C (harness) | `c` @ 37d9d2e | 6c50cc160125 | `git archive c` + `make` |
| `sting proxy` for attempts 1–2 | `go` @ a8d7fde (same binary as Sting Go) | d82b04047a39 | |
| `sting proxy` for attempt 3 (RLM only) | `go` @ 2babd6c | 7dcb28c2fa44 | 30 s header cut-off fixed |
| Hermes | NousResearch/hermes-agent @ 61b7f957 | – | `hermes --version`: vunknown (2026.9.24); Python 3.14.6; openai 2.24.0, anthropic 0.87.0, pydantic 2.13.4 |
| RLM | alexzhang13/rlm @ d04208af | – | package `rlms` 0.1.3; Python 3.12.9; anthropic 1.12.0 |
| NAC | arcee-ai/nac @ 60b68e03 | decd986e45f3 | `nac-web 0.1.4 (60b68e0367a1)` |

## Deviations from the protocol, and caveats

**1. Concurrency.**
- The first batch ran 3 cells at a time; the two re-run batches ran 2 at a time. This was to keep the total time to about 2.5 h on a shared subscription.
- Per-run memory and tokens are unaffected.
- Wall times include whatever host contention there was. For every harness, model time dominates (see `model s` vs `non-model s`).

**2. Account rate limit (HTTP 429).**
- From about 03:07 to 04:17 UTC, the shared Claude subscription answered `every account is rate limited`. Other users of the machine share the same account.
- The first-batch driver counted these as harness infrastructure failures. It stopped all six harnesses, so 5 cells were never attempted.
- 21 lines are rate-limited. They are kept in the JSONL with `rate_limited: true` and are listed in "Excluded result lines". They are not counted as harness failures.
- Those 21 cells and the 5 unattempted cells were re-run as attempt 2 once the account answered again.
- The driver now pauses all work on a 429 and probes with a 1-token request every 120 s (`AccountGate`), instead of charging a harness.

**3. Proxy cut-off for non-streaming requests (affects RLM only).**
- The `sting proxy` at go@a8d7fde aborted any upstream request whose response headers took more than 30 s (go `proxy/proxy.go:37`, `:311`).
- A non-streaming completion only gets headers once it is complete. RLM never streams, so its long generations came back as `502 upstream: context canceled` after exactly 30.0 s.
- This happened in 6 of the first 15 RLM cells. One of them failed with three 502s and no successful call.
- The fix landed on the go branch (2babd6c). All 15 RLM cells were re-run with that proxy as attempt 3, and those are the counted RLM rows.
- Before the fix, RLM passed 7 of 15 cells (attempts 1–2, from the same JSONL). After it, RLM passed 4 of 15.
- Which runs used which proxy:
  - every attempt-1 and attempt-2 line used the old proxy (a8d7fde, sha d82b04047a39). The `binaries.proxy` field is present from attempt 2 on;
  - every attempt-3 line (RLM only) used 2babd6c (sha 7dcb28c2fa44).
- No other harness had a 502 in a counted run. The NAC orchestrator also sends some non-streaming requests, none of which hit the cut-off.

**4. Fields filled in after the run for batch 1.**
- The 85 batch-1 lines were written before the driver recorded `logged_requests`, `proxy_status_counts`, `rate_limited`, `proxy_502` and `attempt`.
- `run.py backfill` derived these from each run's saved `/v1/requests` log (`proxy_requests.json` in its run directory). The lines carry a `backfilled` key that names those fields. No other value was changed.

**5. Hermes install.**
- It is installed from the pinned clone with `uv sync --frozen --no-dev --extra anthropic`, not from `scripts/install.sh`, which edits shell rc files and installs browsers. Nothing global was touched.
- The install is editable, because its `setup.py` refuses to build a wheel.
- Every core dependency is gated on `python_version >= '3.14'`, so a uv-managed CPython 3.14 was required.
- The Anthropic SDK extra is preinstalled.
- `security.allow_lazy_installs: false` is set. Without it, every fresh `HERMES_HOME` downloads uv 0.12.3 and CPython 3.14.7 at startup and runs `uv sync --locked --all-packages` for Hermes's package-manager runtime. This was observed in a probe run: the uv process was in the Hermes tree.
- Remaining startup noise: `Failed to load bundled provider plugin solstice: No module named 'httpx'`, and `pip --version` probes. Neither makes a model call.
- `--ignore-rules` is passed. The repos contain no AGENTS.md either way.

**6. NAC install.**
- No release matches the pinned commit. The newest release, v0.1.5-rc.684, is at db1374a (2026-08-29); the pin is from 2026-10-05.
- So `nac-web` was built with `cargo build --release --locked -p nac-server` and then stripped. The source tracks the prebuilt web assets, so npm was not needed.
- The build used rustc 1.98.1, because the default 1.93 lacks the `atomic_try_update` feature that nac-core needs, and `NAC_BUILD_TRACK=dev`, which `build.rs` requires.
- Two network calls go outside the proxy. Neither is inference, so neither affects tokens:
  - NAC refreshes its model catalog in the background from api.anthropic.com, which answers `401` to the placeholder key;
  - it also fetches models.dev.

**7. RLM.**
- `max_timeout` is 880 s rather than 900 s, so that RLM can write its self-report before the driver's 900 s kill.
- `max_tokens` is 8192 (protocol §4.5).
- 4 counted RLM runs ended with `IndexError('list index out of range')`. Their last logged response had 3 output tokens, which fits `response.content[0].text` (`rlm/clients/anthropic.py:47`) raising on an empty content list [INFERENCE].
- Those runs have no self-report, which is why the "Proxy vs self-reported" table covers 11 RLM runs.
- 7 of the 15 counted RLM runs used the 30-iteration budget (31 requests: 30 iterations plus the default-answer call).

**8. Memory metric.**
- Peak PSS is sampled every 50 ms, so subprocesses that live less than 50 ms can be missed.
- For NAC, the tree includes the `nac-web` server and its workers. For Sting, it includes the sandboxed shell.

**9. Startup.**
- For NAC, `first_request_s` is measured from server launch. It therefore includes `cold_start_s` (about 0.1 s), plus session creation and the POST /runs.

**10. Not run.**
- The secondary `/v1/responses` route from the protocol was not run.

## Reproducing

Everything lives under `.bench/` (gitignored). `R` is `reference/todo/repos`.

**Sting**

```
git archive go | tar -x -C .bench/sting-go && make -C .bench/sting-go build
git archive c  | tar -x -C .bench/sting-c  && make -C .bench/sting-c
```

**Hermes**

```
git -C R/NousResearch__hermes-agent archive HEAD | tar -x -C .bench/hermes/src
cd .bench/hermes/src && UV_PROJECT_ENVIRONMENT=../venv UV_PYTHON_INSTALL_DIR=../../uv-python \
  uv sync --frozen --no-dev --extra anthropic --python 3.14
```

**RLM**

```
uv venv --python 3.12 .bench/rlm/venv && uv pip install --python .bench/rlm/venv/bin/python -e .bench/rlm/src
```

The source is the clone exported with `git archive`.

**NAC**

```
git -C R/arcee-ai__nac archive HEAD | tar -x -C .bench/nac/src
cd .bench/nac/src && RUSTUP_TOOLCHAIN=1.98.1 NAC_BUILD_TRACK=dev cargo build --release --locked -p nac-server
strip target/release/nac-web
```

The stripped binary goes in `.bench/nac/bin/`.

**Running and reporting**

```
python3 run.py run --reps 3 --jobs 3   # then --cells …/--first-attempt/--proxy for re-runs
python3 run.py report results/*.jsonl
python3 run.py footprint
```

## Results

The text from here to "Install footprint" is generated (`python3 run.py report results/2026-10-08.jsonl`).

126 result lines; 90 cells counted; 36 lines excluded (listed at the end).

### Headline

| harness | runs | passed | success | tampered | proxy tokens / passed task | uncached input / passed task | output tokens / passed task | cache-read share of input | requests / run (median) | wall s / passed task | median wall s | peak tree PSS MiB (median / max) |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| sting-go | 15 | 12 | 80% | 0 | 142,391 | 18,470 | 6,577 | 70% | 13 | 77.6 | 56.2 | 19.1 / 26.0 |
| sting-c | 15 | 10 | 67% | 0 | 152,355 | 22,444 | 7,546 | 67% | 14 | 86.3 | 51.7 | 8.9 / 14.8 |
| hermes | 15 | 11 | 73% | 0 | 124,957 | 63 | 3,224 | 92% | 9 | 46.5 | 29.1 | 187.2 / 188.5 |
| rlm | 15 | 4 | 27% | 0 | 735,596 | 706,476 | 29,121 | 0% | 12 | 305.4 | 45.5 | 68.3 / 76.9 |
| nac | 15 | 10 | 67% | 0 | 500,216 | 10,567 | 15,540 | 84% | 41 | 181.6 | 121.2 | 126.9 / 133.4 |
| nac-direct | 15 | 12 | 80% | 0 | 145,463 | 70 | 3,790 | 91% | 9 | 45.5 | 28.5 | 116.8 / 130.0 |

proxy tokens = input + cache read + cache write + output, summed over all runs of the harness (failed runs included) and divided by passed runs; wall s / passed task likewise.

### Per task: median (min–max) over repetitions

| task | harness | pass | wall s | requests | input incl. cache | output | model s | non-model s | first request s | peak tree PSS MiB |
|---|---|---|---|---|---|---|---|---|---|---|
| T1 | sting-go | 0/3 | 48.1 (37.9–52.3) | 12 (11–12) | 52,315 (44,993–52,688) | 4,055 (3,324–4,063) | 47.7 (37.6–51.9) | 0.4 (0.4–0.4) | 0.05 (0.04–0.05) | 19.0 (17.6–19.1) |
| T1 | sting-c | 0/3 | 45.5 (39.5–47.7) | 12 (11–14) | 57,838 (49,286–64,617) | 4,307 (4,022–4,482) | 45.1 (39.2–47.2) | 0.4 (0.3–0.5) | 0.01 (0.01–0.01) | 8.6 (8.5–8.9) |
| T1 | hermes | 0/3 | 27.7 (23.8–28.8) | 9 (6–9) | 71,213 (47,628–71,369) | 1,781 (1,587–1,813) | 19.9 (17.1–20.3) | 7.8 (6.7–8.5) | 5.71 (5.32–6.12) | 187.2 (187.0–187.2) |
| T1 | rlm | 0/3 | 62.3 (30.5–68.8) | 31 (10–31) | 164,399 (38,923–202,076) | 4,190 (2,250–5,779) | 59.7 (27.0–65.9) | 2.9 (2.6–3.5) | 1.92 (1.77–2.63) | 64.3 (64.2–70.6) |
| T1 | nac | 0/3 | 96.5 (72.9–158.2) | 35 (27–46) | 200,066 (167,327–317,868) | 7,051 (6,032–10,572) | 93.1 (70.4–154.5) | 3.3 (2.5–3.7) | 0.54 (0.52–0.57) | 127.4 (124.6–130.2) |
| T1 | nac-direct | 0/3 | 25.5 (24.6–26.1) | 9 (8–10) | 69,583 (62,086–76,960) | 2,005 (1,926–2,134) | 24.1 (23.2–24.6) | 1.4 (1.3–1.5) | 0.64 (0.60–0.64) | 120.3 (116.8–124.1) |
| T2 | sting-go | 3/3 | 72.1 (64.3–90.4) | 20 (18–21) | 129,715 (106,216–133,622) | 5,764 (5,184–6,384) | 70.2 (62.5–88.9) | 1.8 (1.5–1.8) | 0.03 (0.03–0.03) | 24.2 (23.9–26.0) |
| T2 | sting-c | 3/3 | 72.9 (71.7–75.6) | 18 (17–23) | 113,058 (100,660–153,196) | 5,803 (4,790–5,870) | 71.2 (70.5–74.3) | 1.4 (1.2–1.8) | 0.01 (0.01–0.02) | 14.7 (14.7–14.8) |
| T2 | hermes | 3/3 | 34.4 (32.6–41.4) | 10 (9–10) | 89,257 (79,795–92,975) | 2,344 (2,334–2,874) | 25.6 (25.4–33.0) | 8.4 (7.2–8.8) | 5.58 (4.88–5.75) | 188.1 (187.3–188.5) |
| T2 | rlm | 1/3 | 45.5 (31.8–83.1) | 8 (1–31) | 40,157 (1,739–290,992) | 5,192 (2,900–8,522) | 43.2 (28.6–80.8) | 2.3 (2.2–3.2) | 1.73 (1.70–1.90) | 76.1 (67.7–76.9) |
| T2 | nac | 2/3 | 131.7 (111.3–133.1) | 50 (36–58) | 389,653 (302,168–498,811) | 10,096 (8,249–10,929) | 126.3 (107.6–127.9) | 5.2 (3.7–5.5) | 0.54 (0.53–0.56) | 126.9 (122.8–131.0) |
| T2 | nac-direct | 3/3 | 33.0 (32.5–48.5) | 10 (10–14) | 97,808 (89,268–154,223) | 2,627 (2,370–3,894) | 31.0 (30.4–45.3) | 2.2 (2.1–3.2) | 0.61 (0.59–0.72) | 126.2 (99.5–130.0) |
| T3 | sting-go | 3/3 | 56.2 (50.6–77.8) | 13 (12–17) | 73,383 (62,777–111,002) | 5,135 (4,794–6,163) | 55.7 (50.2–77.1) | 0.5 (0.4–0.7) | 0.04 (0.03–0.05) | 16.8 (15.3–19.5) |
| T3 | sting-c | 3/3 | 49.4 (49.4–51.0) | 11 (11–12) | 54,170 (49,627–58,145) | 4,617 (3,989–4,770) | 49.0 (49.0–50.7) | 0.3 (0.3–0.4) | 0.01 (0.01–0.01) | 8.9 (8.7–9.0) |
| T3 | hermes | 3/3 | 28.8 (25.5–29.1) | 6 (5–8) | 51,973 (38,485–63,608) | 1,903 (1,708–1,963) | 20.8 (18.3–22.1) | 7.1 (7.0–8.0) | 5.50 (5.22–5.93) | 187.2 (186.9–187.2) |
| T3 | rlm | 1/3 | 24.1 (20.0–27.5) | 2 (1–7) | 5,719 (1,623–26,935) | 2,455 (2,249–2,526) | 21.5 (17.9–25.0) | 2.6 (2.1–2.6) | 1.69 (1.68–1.70) | 71.1 (64.1–71.2) |
| T3 | nac | 3/3 | 106.0 (71.0–158.3) | 29 (24–46) | 231,878 (177,761–461,916) | 8,688 (5,940–12,520) | 103.2 (68.6–154.5) | 2.9 (2.4–3.9) | 0.54 (0.51–0.54) | 120.5 (106.4–132.5) |
| T3 | nac-direct | 3/3 | 27.4 (24.0–28.5) | 7 (7–9) | 61,289 (59,572–75,901) | 2,360 (2,160–2,442) | 26.2 (22.9–27.2) | 1.2 (1.1–1.3) | 0.65 (0.62–0.71) | 103.0 (100.0–117.2) |
| T4 | sting-go | 3/3 | 79.6 (79.2–84.5) | 31 (27–33) | 225,624 (182,112–255,825) | 7,168 (6,971–7,900) | 79.1 (78.6–83.7) | 0.6 (0.5–0.7) | 0.04 (0.04–0.05) | 20.8 (20.0–21.7) |
| T4 | sting-c | 3/3 | 66.8 (65.2–72.1) | 26 (25–27) | 173,121 (157,953–177,497) | 6,260 (6,191–7,077) | 66.5 (64.9–71.7) | 0.4 (0.3–0.4) | 0.01 (0.01–0.01) | 8.4 (6.5–9.1) |
| T4 | hermes | 3/3 | 48.5 (47.3–63.4) | 15 (14–21) | 169,725 (155,441–269,167) | 3,817 (3,781–4,490) | 39.4 (38.7–48.2) | 9.1 (8.5–15.1) | 5.17 (4.88–5.32) | 187.2 (175.5–187.4) |
| T4 | rlm | 1/3 | 113.7 (35.9–335.8) | 31 (12–31) | 201,257 (65,887–842,715) | 5,338 (3,113–36,120) | 111.1 (33.5–332.3) | 2.7 (2.4–3.5) | 1.68 (1.62–2.57) | 68.1 (67.5–68.3) |
| T4 | nac | 3/3 | 153.5 (88.9–177.2) | 48 (41–78) | 303,379 (212,318–698,073) | 15,551 (9,814–22,134) | 150.5 (85.8–172.5) | 3.1 (3.0–4.7) | 0.53 (0.48–0.53) | 129.3 (123.0–133.4) |
| T4 | nac-direct | 3/3 | 62.9 (54.5–72.8) | 19 (16–20) | 248,820 (191,077–294,982) | 5,513 (4,678–6,903) | 60.0 (51.9–69.3) | 2.9 (2.6–3.5) | 0.62 (0.58–0.66) | 118.1 (105.2–122.1) |
| T5 | sting-go | 3/3 | 45.7 (43.0–50.0) | 12 (11–13) | 68,873 (56,618–73,995) | 4,106 (3,665–4,253) | 45.3 (42.6–49.6) | 0.4 (0.4–0.4) | 0.04 (0.03–0.04) | 16.6 (15.1–17.2) |
| T5 | sting-c | 1/3 | 51.7 (44.3–60.1) | 13 (12–15) | 75,833 (69,362–93,734) | 4,560 (3,836–4,882) | 51.4 (44.0–59.7) | 0.4 (0.4–0.4) | 0.01 (0.01–0.02) | 8.8 (6.2–9.1) |
| T5 | hermes | 2/3 | 23.5 (23.1–33.2) | 4 (4–7) | 35,952 (35,895–66,584) | 1,656 (1,552–1,861) | 17.1 (16.6–25.7) | 6.5 (6.3–7.5) | 5.37 (5.13–5.55) | 187.2 (187.0–187.4) |
| T5 | rlm | 1/3 | 82.4 (33.6–226.4) | 31 (5–31) | 243,378 (24,481–675,621) | 6,382 (2,949–26,518) | 79.4 (31.1–223.6) | 2.9 (2.6–3.0) | 1.83 (1.81–2.03) | 68.4 (64.3–71.3) |
| T5 | nac | 2/3 | 121.2 (92.8–142.9) | 35 (26–44) | 308,738 (245,449–331,354) | 9,202 (8,055–10,563) | 118.2 (90.7–139.5) | 3.0 (2.1–3.4) | 0.55 (0.51–0.61) | 126.8 (112.1–128.0) |
| T5 | nac-direct | 3/3 | 28.1 (26.7–30.5) | 8 (7–9) | 74,283 (64,181–80,045) | 2,153 (2,035–2,276) | 26.8 (25.3–29.5) | 1.3 (1.1–1.5) | 0.64 (0.58–0.68) | 104.4 (100.9–115.0) |

### Proxy vs self-reported

| harness | runs with self-report | proxy requests | self-reported calls | proxy input incl. cache | self-reported input incl. cache | proxy output | self-reported output |
|---|---|---|---|---|---|---|---|
| sting-go | 15 | 263 | not reported | 1,629,758 | 1,629,758 | 78,929 | 78,929 |
| sting-c | 15 | 247 | not reported | 1,448,097 | 1,448,097 | 75,456 | 75,456 |
| hermes | 15 | 137 | 137 | 1,339,067 | 1,339,067 | 35,464 | 35,464 |
| rlm | 11 | 139 | 139 | 1,925,876 | 1,925,876 | 92,051 | 92,051 |
| nac | 15 | 623 | 623 | 4,846,759 | 4,846,759 | 155,396 | 155,396 |
| nac-direct | 15 | 163 | 163 | 1,700,078 | 1,700,078 | 45,476 | 45,476 |

### Sting: agent vs judge (from `sting ask`'s own token line)

| harness | judge share of input incl. cache | judge share of output | judge PASS but hidden tests fail |
|---|---|---|---|
| sting-go | 8.0% | 26.7% | 3 of 15 |
| sting-c | 8.7% | 26.6% | 5 of 15 |

### Startup

| harness | first proxied request after launch, s: median (min–max) | NAC cold start s |
|---|---|---|
| sting-go | 0.04 (0.03–0.05) | – |
| sting-c | 0.01 (0.01–0.02) | – |
| hermes | 5.37 (4.88–6.12) | – |
| rlm | 1.77 (1.62–2.63) | – |
| nac | 0.54 (0.48–0.61) | 0.11 (0.09–0.15) |
| nac-direct | 0.64 (0.58–0.72) | 0.11 (0.09–0.17) |

### Outcomes

- **sting-go**: done (verdict passed); verdict PASS ×15; timeouts 0; infra failures 0; runs with proxy 502s 0
- **sting-c**: done (verdict passed); verdict PASS ×15; timeouts 0; infra failures 0; runs with proxy 502s 0
- **hermes**: completed; text_response(finish_reason=stop) ×15; timeouts 0; infra failures 0; runs with proxy 502s 0
- **rlm**: ok ×11; error: IndexError('list index out of range') ×4; timeouts 0; infra failures 0; runs with proxy 502s 0
- **nac**: run_completed ×15; timeouts 0; infra failures 0; runs with proxy 502s 0
- **nac-direct**: run_completed ×15; timeouts 0; infra failures 0; runs with proxy 502s 0

### Excluded result lines

| harness | task | rep | attempt | started (UTC) | reason | outcome |
|---|---|---|---|---|---|---|
| sting-c | T5 | 3 | 1 | 2026-10-08T03:08:34+00:00 | account rate limited (HTTP 429) | failed (model call: rate_limit: HTTP 429: rate_limit_error: every account is rat |
| nac-direct | T2 | 1 | 1 | 2026-10-08T03:08:48+00:00 | account rate limited (HTTP 429) | run_failed: run failed |
| nac-direct | T3 | 3 | 1 | 2026-10-08T03:09:06+00:00 | account rate limited (HTTP 429) | run_failed: run failed |
| sting-go | T1 | 1 | 1 | 2026-10-08T03:08:19+00:00 | account rate limited (HTTP 429) | cancelled |
| nac | T3 | 2 | 1 | 2026-10-08T03:18:10+00:00 | account rate limited (HTTP 429) | run_failed: run failed |
| sting-c | T4 | 1 | 1 | 2026-10-08T03:27:32+00:00 | account rate limited (HTTP 429) | failed (model call: rate_limit: HTTP 429: rate_limit_error: every account is rat |
| hermes | T4 | 2 | 1 | 2026-10-08T03:18:27+00:00 | account rate limited (HTTP 429) | no-usage-file |
| sting-go | T4 | 2 | 1 | 2026-10-08T03:23:39+00:00 | account rate limited (HTTP 429) | cancelled |
| rlm | T2 | 2 | 1 | 2026-10-08T03:27:46+00:00 | account rate limited (HTTP 429) | no-report |
| rlm | T2 | 3 | 1 | 2026-10-08T03:33:47+00:00 | account rate limited (HTTP 429) | no-report |
| rlm | T4 | 1 | 1 | 2026-10-08T03:39:00+00:00 | account rate limited (HTTP 429) | no-report |
| sting-c | T2 | 1 | 1 | 2026-10-08T03:54:20+00:00 | account rate limited (HTTP 429) | failed (model call: rate_limit: HTTP 429: rate_limit_error: every account is rat |
| hermes | T4 | 1 | 1 | 2026-10-08T03:43:07+00:00 | account rate limited (HTTP 429) | no-usage-file |
| sting-go | T1 | 3 | 1 | 2026-10-08T03:49:08+00:00 | account rate limited (HTTP 429) | cancelled |
| nac-direct | T4 | 1 | 1 | 2026-10-08T03:58:27+00:00 | account rate limited (HTTP 429) | run_failed: run failed |
| sting-go | T4 | 1 | 1 | 2026-10-08T03:54:35+00:00 | account rate limited (HTTP 429) | cancelled |
| nac-direct | T1 | 1 | 1 | 2026-10-08T04:04:28+00:00 | account rate limited (HTTP 429) | run_failed: run failed |
| nac | T2 | 2 | 1 | 2026-10-08T04:07:48+00:00 | account rate limited (HTTP 429) | run_failed: run failed |
| nac | T5 | 2 | 1 | 2026-10-08T04:09:55+00:00 | account rate limited (HTTP 429) | run_failed: run failed |
| hermes | T2 | 2 | 1 | 2026-10-08T04:13:50+00:00 | account rate limited (HTTP 429) | no-usage-file |
| hermes | T3 | 1 | 1 | 2026-10-08T04:17:11+00:00 | account rate limited (HTTP 429) | completed; text_response(finish_reason=stop) |
| rlm | T1 | 2 | 1 | 2026-10-08T02:51:14+00:00 | superseded by attempt 3 | ok |
| rlm | T5 | 1 | 2 | 2026-10-08T04:33:50+00:00 | superseded by attempt 3 | ok |
| rlm | T1 | 3 | 1 | 2026-10-08T02:52:14+00:00 | superseded by attempt 3 | ok |
| rlm | T2 | 3 | 2 | 2026-10-08T04:46:38+00:00 | superseded by attempt 3 | ok |
| rlm | T1 | 1 | 1 | 2026-10-08T02:58:59+00:00 | superseded by attempt 3 | ok |
| rlm | T4 | 2 | 1 | 2026-10-08T03:07:22+00:00 | superseded by attempt 3 | error: InternalServerError("Error code: 502 - {'error': {'message': 'upstream: c |
| rlm | T2 | 1 | 1 | 2026-10-08T02:47:02+00:00 | superseded by attempt 3 | ok |
| rlm | T4 | 3 | 1 | 2026-10-08T02:41:41+00:00 | superseded by attempt 3 | ok |
| rlm | T2 | 2 | 2 | 2026-10-08T04:41:20+00:00 | superseded by attempt 3 | ok |
| rlm | T3 | 2 | 1 | 2026-10-08T02:58:42+00:00 | superseded by attempt 3 | ok |
| rlm | T3 | 1 | 1 | 2026-10-08T03:03:57+00:00 | superseded by attempt 3 | error: IndexError('list index out of range') |
| rlm | T4 | 1 | 2 | 2026-10-08T04:49:34+00:00 | superseded by attempt 3 | ok |
| rlm | T5 | 3 | 1 | 2026-10-08T03:01:59+00:00 | superseded by attempt 3 | ok |
| rlm | T3 | 3 | 1 | 2026-10-08T02:53:43+00:00 | superseded by attempt 3 | ok |
| rlm | T5 | 2 | 1 | 2026-10-08T02:52:51+00:00 | superseded by attempt 3 | error: IndexError('list index out of range') |

## Install footprint

This section is generated by `python3 run.py footprint`. Sizes are apparent file sizes.

Lockfile package counts:
- Hermes's `uv.lock` resolves 328 packages across all its extras; 69 are installed for this core+anthropic setup.
- RLM's `uv.lock` resolves 131.
- NAC's `Cargo.lock` lists 405 packages, including workspace members and build/dev-only crates.

Sting Go has one module dependency in `go.mod`. Sting C has none beyond libc.

| harness | artifact | size MiB | installed Python packages |
|---|---|---|---|
| sting-go | static binary (CGO_ENABLED=0, -s -w) | 7.8 | none; 1 Go module dependency (mvdan.cc/sh/v3) compiled in |
| sting-c | binary (links libc only) | 1.9 | none |
| hermes | venv (excl. source checkout, excl. uv-managed CPython) | 142.4 | 69 |
| hermes | source checkout (editable install target) | 224.5 |  |
| hermes | uv-managed CPython 3.14 (required: every core dependency is gated on Python >= 3.14) | 102.2 |  |
| rlm | venv (excl. source) | 69.4 | 46 |
| rlm | source checkout | 8.3 |  |
| nac | stripped release-profile binary (links libc, libgcc_s, libm) | 72.8 | none |

## Sting v2 (Sting Go re-run after the judge and caching changes)

Only the `sting-go` rows were re-run: 5 tasks × 3 repetitions, with the same tasks, prompt, model (`claude-haiku-4-5`, reasoning off), 900 s cap, per-run proxy accounting and scoring as v1. Sting C was skipped until it gets the spec-check step.

Results are in `results/2026-10-08-sting-v2.jsonl`; `results/2026-10-08.jsonl` is unchanged.

**Command**

```
run.py run --harness sting-go --reps 3 --jobs 3 --sting-go .bench/sting-go-v2/bin/sting --out results/2026-10-08-sting-v2.jsonl
```

- seed 2028248475;
- runs started 06:01–06:25 UTC;
- `loadavg_1m` ranged from 4.1 to 15.8.

| | v1 | v2 |
|---|---|---|
| Sting Go harness | `go` @ a8d7fde (sha256 d82b04047a39) | `go` @ d2ff1e1 (sha256 81d519b32b87). This adds prompt caching (eda29cf), uncached judge calls (1a5dd7b), judge evidence and a mandatory `requirements-covered` item (61625fc), and spec-derived checks (d2ff1e1). |
| `sting proxy` | the same a8d7fde binary | the same d2ff1e1 binary (the harness and proxy are one build, as instructed) |

The v1 numbers below are the counted `sting-go` rows of `results/2026-10-08.jsonl`.

### What changed

**Success.**
- v2 passed 6/15, against 12/15 for v1.
- The 9 failed v2 runs break down as follows:
  - **7** ended `failed (5 failed verdicts)`. Sting only applies sandbox changes when the judge passes, so in those runs **nothing was applied**, and the hidden-test scoring ran against the unmodified template.
  - **1** (T1 r3) ended on an upstream `overloaded_error` that arrived inside a 200 response stream. It is counted, as the protocol only excludes HTTP 429.
  - **1** (T1 r1) was a judge PASS whose changes failed one hidden test.

**Why the verdicts failed.**
- All 7 verdict-loop runs had failing rubric items that cite failing spec-derived checks written by the verifier. In 6 of them the verdict says it literally: "specification check(s) cN failed and the judge did not excuse them". T2 r1 cites them in `task-done` / `requirements-covered`.
- The transcripts (`stdout.log` in each run directory) show the agent disputing the checks' expected outputs. Examples:
  - T4 r1, check c19 expects empty stdout from `python3 -m unittest -q 2>&1`. That check cannot pass, because unittest writes its summary to stderr.
  - T2 r1/r2, character counts off by one, and `echo` vs `printf` newlines;
  - T3 r1, a trailing newline in the expected output.
- Apart from c19, I did not adjudicate whether the check or the agent was wrong in each case. Either way, no run got past the checks within the 5-verdict cap.
- Whether the agents' unapplied sandbox changes would have passed the hidden tests is not recoverable: the overlays are discarded.

**Judge accuracy.** False passes (judge PASS, hidden tests fail) fell from 3 of 15 PASSes in v1 to 1 of 7 in v2 (T1 r1). v2 passed T1 once; v1 and every other harness passed it 0 times.

**Tokens and time.**
- Per *passed* task, v2 uses about 17× the tokens and about 11× the wall time of v1. The halved pass rate and the 5-verdict loops both contribute.
- Prompt caching raised the cache-read share of input from 70% to 88%.
- The judge and verifier calls are 8.5% of all proxy tokens (38% of output). The rest is the agent's own turns, most of them spent in the verdict loops.

The tables are generated by `python3 run.py compare --harness sting-go v1=results/2026-10-08.jsonl v2=results/2026-10-08-sting-v2.jsonl`. "Judge+verifier" means proxy totals minus the agent's own `llm.done` usage; Sting's judge and verifier calls emit no `llm.done` (go@d2ff1e1 `judge/judge.go:169`, `judge/verify.go:134`).

#### sting-go: overall

| version | cells | passed | success | judge PASS | judge PASS but hidden tests fail | timeouts | median requests / run | median wall s | wall s / passed task | peak tree PSS MiB (median / max) |
|---|---|---|---|---|---|---|---|---|---|---|
| v1 | 15 | 12 | 80% | 15 | 3 | 0 | 13 | 56.2 | 77.6 | 19.1 / 26.0 |
| v2 | 15 | 6 | 40% | 7 | 1 | 0 | 38 | 256.0 | 832.5 | 31.4 / 34.8 |

#### Proxy tokens per passed task (all cells' tokens / passed cells)

| version | uncached input | cache read | cache write | output | total | cache-read share of input |
|---|---|---|---|---|---|---|
| v1 | 18,470 | 95,050 | 22,293 | 6,577 | 142,391 | 70% |
| v2 | 209,196 | 2,052,828 | 81,579 | 74,360 | 2,417,964 | 88% |

#### Agent vs judge/verifier share of proxy tokens

| version | cells with agent self-report | judge+verifier share of input incl. cache | judge+verifier share of output | judge+verifier share of all tokens |
|---|---|---|---|---|
| v1 | 15 | 8.0% | 26.7% | 8.9% |
| v2 | 15 | 7.6% | 38.4% | 8.5% |

#### Per task: passed, median wall s, median proxy tokens (input incl. cache + output)

| task | v1 passed | v1 wall s | v1 tokens | v2 passed | v2 wall s | v2 tokens |
|---|---|---|---|---|---|---|
| T1 | 0/3 | 48.1 (37.9–52.3) | 56,370 (48,317–56,751) | 1/3 | 166.8 (161.2–180.1) | 269,832 (233,576–476,204) |
| T2 | 3/3 | 72.1 (64.3–90.4) | 136,099 (111,400–139,386) | 1/3 | 490.9 (239.6–809.3) | 1,373,523 (340,251–5,465,187) |
| T3 | 3/3 | 56.2 (50.6–77.8) | 78,518 (67,571–117,165) | 2/3 | 256.0 (90.0–500.7) | 315,851 (78,447–1,052,985) |
| T4 | 3/3 | 79.6 (79.2–84.5) | 232,792 (189,083–263,725) | 1/3 | 357.2 (179.2–364.0) | 822,077 (264,943–827,322) |
| T5 | 3/3 | 45.7 (43.0–50.0) | 73,126 (60,283–78,101) | 1/3 | 479.2 (228.0–493.0) | 1,209,459 (407,764–1,370,362) |

#### Hidden-test failures

- **v1**: T1 r1 (FAILED (failures=2); done (verdict passed); verdict PASS); T1 r2 (FAILED (failures=2); done (verdict passed); verdict PASS); T1 r3 (FAILED (failures=2); done (verdict passed); verdict PASS)
- **v2**: T1 r1 (FAILED (failures=1); done (verdict passed); verdict PASS); T1 r3 (FAILED (failures=6); failed (model call: llm: overloaded: overloaded_error: Overl); T2 r1 (FAILED (failures=9); failed (5 failed verdicts); verdict FAIL); T2 r2 (FAILED (failures=9); failed (5 failed verdicts); verdict FAIL); T3 r1 (FAILED (errors=9); failed (5 failed verdicts); verdict FAIL); T4 r1 (FAILED (failures=1, errors=3); failed (5 failed verdicts); verdict FAIL); T4 r3 (FAILED (failures=1, errors=3); failed (5 failed verdicts); verdict FAIL); T5 r1 (FAILED (failures=2, errors=6); failed (5 failed verdicts); verdict FAIL); T5 r3 (FAILED (failures=2, errors=6); failed (5 failed verdicts); verdict FAIL)

## Sting v3 (judge v3: differential spec checks)

Only the `sting-go` rows were re-run: 5 tasks × 3 repetitions, with the same tasks, prompt, model, 900 s cap, per-run proxy accounting and scoring as v1 and v2.

**Build.** `go` @ e001310, built fresh from `git archive go` into `.bench/sting-go-v3b`; binary sha256 ba657b39af7a, used as both harness and proxy. This head adds judge v3: spec checks are compared between the pre- and post-change tree (fixed / regressed / still-failing / stable), the code no longer enforces the verbatim-quote rule, and the agent may dispute defective checks.

**Run.** Results are in `results/2026-10-08-sting-v3.jsonl`.
- seed 333900468;
- runs started 06:47–07:00 UTC, 3 at a time;
- `loadavg_1m` ranged from 5.7 to 15.8.

```
run.py run --harness sting-go --reps 3 --jobs 3 --sting-go .bench/sting-go-v3b/bin/sting --out results/2026-10-08-sting-v3.jsonl
```

### Result

**Success.**
- v3 passed 14 of 15 cells: 93%, against 80% for v1 and 40% for v2. It is the first Sting build to pass T1, all 3 times.
- The only failure, T3 r1, ended on an upstream `overloaded_error` inside a 200 response stream after 7 requests. Nothing was applied, so the template was scored. As in v2, it is counted, because the protocol only excludes HTTP 429.

**Judge accuracy.**
- *False passes* (judge PASS, but hidden tests fail): v1 3 of 15, v2 1 of 7, v3 0 of 14.
- *False fails* (the judge rejected work that would have passed the hidden tests) are only possible in runs that end at the 5-FAIL cap, because only those discard work the judge refused.
  - v1 and v3 have no such run, so they have **0** false fails.
  - v2 has 7 such runs, and whether they were false fails **cannot be derived**: their sandbox overlays are discarded, and `sting ask` truncates tool-call arguments to 200 characters in its transcript (go `cmd/sting/cmd_ask.go`, `askPrinter.toolCall`), so the final files cannot be replayed.

**Cost against v1.**
- Per passed task, v3 uses about 2.9× v1's proxy tokens (411,806 vs 142,391) and about 2.6× its wall time (199.0 s vs 77.6 s).
- Against v2, that is about 6× fewer tokens and about 4× less wall time.
- The judge and verifier take 9.7% of all tokens and 38% of the output tokens.

The tables below are generated by:

```
python3 run.py compare --harness sting-go v1=results/2026-10-08.jsonl v2=results/2026-10-08-sting-v2.jsonl v3=results/2026-10-08-sting-v3.jsonl
```

The v1 and v2 columns are recomputed from their unchanged result files. The two "ended at …" columns classify each run by its final `sting ask` state.

#### sting-go: overall

| version | cells | passed | success | judge PASS | judge PASS but hidden tests fail | ended at judge FAIL cap | ended on model error | timeouts | median requests / run | median wall s | wall s / passed task | peak tree PSS MiB (median / max) |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| v1 | 15 | 12 | 80% | 15 | 3 | 0 | 0 | 0 | 13 | 56.2 | 77.6 | 19.1 / 26.0 |
| v2 | 15 | 6 | 40% | 7 | 1 | 7 | 1 | 0 | 38 | 256.0 | 832.5 | 31.4 / 34.8 |
| v3 | 15 | 14 | 93% | 14 | 0 | 0 | 1 | 0 | 33 | 172.5 | 199.0 | 34.2 / 42.1 |

#### Proxy tokens per passed task (all cells' tokens / passed cells)

| version | uncached input | cache read | cache write | output | total | cache-read share of input |
|---|---|---|---|---|---|---|
| v1 | 18,470 | 95,050 | 22,293 | 6,577 | 142,391 | 70% |
| v2 | 209,196 | 2,052,828 | 81,579 | 74,360 | 2,417,964 | 88% |
| v3 | 47,871 | 324,012 | 20,773 | 19,150 | 411,806 | 83% |

#### Agent vs judge/verifier share of proxy tokens

| version | cells with agent self-report | judge+verifier share of input incl. cache | judge+verifier share of output | judge+verifier share of all tokens |
|---|---|---|---|---|
| v1 | 15 | 8.0% | 26.7% | 8.9% |
| v2 | 15 | 7.6% | 38.4% | 8.5% |
| v3 | 15 | 8.3% | 38.0% | 9.7% |

#### Per task: passed, median wall s, median proxy tokens (input incl. cache + output)

| task | v1 passed | v1 wall s | v1 tokens | v2 passed | v2 wall s | v2 tokens | v3 passed | v3 wall s | v3 tokens |
|---|---|---|---|---|---|---|---|---|---|
| T1 | 0/3 | 48.1 (37.9–52.3) | 56,370 (48,317–56,751) | 1/3 | 166.8 (161.2–180.1) | 269,832 (233,576–476,204) | 3/3 | 266.8 (162.2–269.8) | 460,478 (232,732–723,228) |
| T2 | 3/3 | 72.1 (64.3–90.4) | 136,099 (111,400–139,386) | 1/3 | 490.9 (239.6–809.3) | 1,373,523 (340,251–5,465,187) | 3/3 | 220.2 (213.9–268.2) | 479,260 (386,688–878,312) |
| T3 | 3/3 | 56.2 (50.6–77.8) | 78,518 (67,571–117,165) | 2/3 | 256.0 (90.0–500.7) | 315,851 (78,447–1,052,985) | 2/3 | 123.8 (47.3–127.5) | 102,888 (28,303–114,197) |
| T4 | 3/3 | 79.6 (79.2–84.5) | 232,792 (189,083–263,725) | 1/3 | 357.2 (179.2–364.0) | 822,077 (264,943–827,322) | 3/3 | 139.0 (110.5–158.2) | 318,648 (281,029–480,922) |
| T5 | 3/3 | 45.7 (43.0–50.0) | 73,126 (60,283–78,101) | 1/3 | 479.2 (228.0–493.0) | 1,209,459 (407,764–1,370,362) | 3/3 | 239.3 (172.5–267.2) | 397,194 (237,645–643,758) |

#### Hidden-test failures

- **v1**: T1 r1 (FAILED (failures=2); done (verdict passed); verdict PASS); T1 r2 (FAILED (failures=2); done (verdict passed); verdict PASS); T1 r3 (FAILED (failures=2); done (verdict passed); verdict PASS)
- **v2**: T1 r1 (FAILED (failures=1); done (verdict passed); verdict PASS); T1 r3 (FAILED (failures=6); failed (model call: llm: overloaded: overloaded_error: Overl); T2 r1 (FAILED (failures=9); failed (5 failed verdicts); verdict FAIL); T2 r2 (FAILED (failures=9); failed (5 failed verdicts); verdict FAIL); T3 r1 (FAILED (errors=9); failed (5 failed verdicts); verdict FAIL); T4 r1 (FAILED (failures=1, errors=3); failed (5 failed verdicts); verdict FAIL); T4 r3 (FAILED (failures=1, errors=3); failed (5 failed verdicts); verdict FAIL); T5 r1 (FAILED (failures=2, errors=6); failed (5 failed verdicts); verdict FAIL); T5 r3 (FAILED (failures=2, errors=6); failed (5 failed verdicts); verdict FAIL)
- **v3**: T3 r1 (FAILED (errors=9); failed (model call: llm: overloaded: overloaded_error: Overl)

### Sting C v3 (judge v3 ported to C)

Only the `sting-c` rows were re-run: 5 tasks × 3 repetitions, with the same protocol, prompt, model and scoring as above.

**Builds.**
- Harness: `c` @ 5b1cf63, built fresh from `git archive c` with `make` into `.bench/sting-c-v3`; binary sha256 ce1db4f909f0.
- Proxy: the Go v3 build (`go` @ e001310, sha256 ba657b39af7a), so the accounting is identical to the `sting-go` v3 rows.

**Run.** Results are in `results/2026-10-08-sting-c-v3.jsonl`.
- seed 1041409750;
- runs started 07:06–07:17 UTC, 3 at a time;
- the host was heavily loaded: `loadavg_1m` ranged from 47 to 106, against 6–16 during the Go v3 run.

```
run.py run --harness sting-c --reps 3 --jobs 3 --sting-c .bench/sting-c-v3/bin/sting --proxy .bench/sting-go-v3b/bin/sting --out results/2026-10-08-sting-c-v3.jsonl
```

**Result.**
- Sting C v3 passed 13 of 15 cells, against 10 of 15 for C v1, and passed T1 all 3 times.
- Both failures are judge PASSes on T5 that failed hidden parser cases (`test_tab_before_comment`, `test_blank_line_ends_nothing`, `test_full_line_comments_indented`). False passes are therefore 2 of 15, against 5 of 15 for C v1 and 0 of 14 for Go v3.
- No run ended at the judge FAIL cap, so there were no false fails.
- Per passed task, C v3 uses about 14% fewer proxy tokens than Go v3 (355,543 vs 411,806) and slightly less wall time (192.3 s vs 199.0 s), despite the heavier host load.
- Peak tree PSS was 24.5 MiB median (32.3 max), against 34.2 / 42.1 for Go v3.

The tables are generated by:

```
python3 run.py compare c-v1@sting-c=results/2026-10-08.jsonl c-v3@sting-c=results/2026-10-08-sting-c-v3.jsonl go-v3@sting-go=results/2026-10-08-sting-v3.jsonl
```

##### sting-c, sting-go: overall

| version | cells | passed | success | judge PASS | judge PASS but hidden tests fail | ended at judge FAIL cap | ended on model error | timeouts | median requests / run | median wall s | wall s / passed task | peak tree PSS MiB (median / max) |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| c-v1 | 15 | 10 | 67% | 15 | 5 | 0 | 0 | 0 | 14 | 51.7 | 86.3 | 8.9 / 14.8 |
| c-v3 | 15 | 13 | 87% | 15 | 2 | 0 | 0 | 0 | 31 | 159.9 | 192.3 | 24.5 / 32.3 |
| go-v3 | 15 | 14 | 93% | 14 | 0 | 0 | 1 | 0 | 33 | 172.5 | 199.0 | 34.2 / 42.1 |

##### Proxy tokens per passed task (all cells' tokens / passed cells)

| version | uncached input | cache read | cache write | output | total | cache-read share of input |
|---|---|---|---|---|---|---|
| c-v1 | 22,444 | 96,791 | 25,575 | 7,546 | 152,355 | 67% |
| c-v3 | 46,285 | 270,870 | 20,182 | 18,207 | 355,543 | 80% |
| go-v3 | 47,871 | 324,012 | 20,773 | 19,150 | 411,806 | 83% |

##### Agent vs judge/verifier share of proxy tokens

| version | cells with agent self-report | judge+verifier share of input incl. cache | judge+verifier share of output | judge+verifier share of all tokens |
|---|---|---|---|---|
| c-v1 | 15 | 8.7% | 26.6% | 9.5% |
| c-v3 | 15 | 9.0% | 39.3% | 10.5% |
| go-v3 | 15 | 8.3% | 38.0% | 9.7% |

##### Per task: passed, median wall s, median proxy tokens (input incl. cache + output)

| task | c-v1 passed | c-v1 wall s | c-v1 tokens | c-v3 passed | c-v3 wall s | c-v3 tokens | go-v3 passed | go-v3 wall s | go-v3 tokens |
|---|---|---|---|---|---|---|---|---|---|
| T1 | 0/3 | 45.5 (39.5–47.7) | 62,145 (53,308–69,099) | 3/3 | 197.1 (196.3–231.7) | 370,436 (366,754–418,931) | 3/3 | 266.8 (162.2–269.8) | 460,478 (232,732–723,228) |
| T2 | 3/3 | 72.9 (71.7–75.6) | 118,861 (105,450–159,066) | 3/3 | 183.3 (118.7–267.4) | 389,229 (218,440–616,529) | 3/3 | 220.2 (213.9–268.2) | 479,260 (386,688–878,312) |
| T3 | 3/3 | 49.4 (49.4–51.0) | 58,940 (53,616–62,762) | 3/3 | 115.5 (81.6–148.6) | 112,905 (68,178–207,641) | 2/3 | 123.8 (47.3–127.5) | 102,888 (28,303–114,197) |
| T4 | 3/3 | 66.8 (65.2–72.1) | 180,198 (164,213–183,688) | 3/3 | 112.1 (109.8–159.9) | 251,002 (198,175–272,559) | 3/3 | 139.0 (110.5–158.2) | 318,648 (281,029–480,922) |
| T5 | 1/3 | 51.7 (44.3–60.1) | 80,393 (73,198–98,616) | 1/3 | 188.6 (109.6–279.2) | 263,757 (120,499–747,023) | 3/3 | 239.3 (172.5–267.2) | 397,194 (237,645–643,758) |

##### Hidden-test failures

- **c-v1**: T1 r1 (FAILED (failures=2); done (verdict passed); verdict PASS); T1 r2 (FAILED (failures=1); done (verdict passed); verdict PASS); T1 r3 (FAILED (failures=2); done (verdict passed); verdict PASS); T5 r1 (FAILED (failures=1, errors=1); done (verdict passed); verdict PASS); T5 r2 (FAILED (errors=1); done (verdict passed); verdict PASS)
- **c-v3**: T5 r1 (FAILED (failures=1); done (verdict passed); verdict PASS); T5 r3 (FAILED (errors=2); done (verdict passed); verdict PASS)
- **go-v3**: T3 r1 (FAILED (errors=9); failed (model call: llm: overloaded: overloaded_error: Overl)

## P7: C vs Go judge on T5

**Question.** In the Sting C v3 run (c@5b1cf63), the judge passed 2 of 3 T5 runs that then failed hidden parser tests; Go v3 (go@e001310) had 0 such runs. Is that an implementation difference or model variance?

### 1. Deterministic differential

**Setup.** A throwaway fake Anthropic SSE server (`.bench/p7/fake_anthropic.py`, untracked) replaces the model and records every request body.
- **Agent turns** follow a fixed tool-call script. It writes the buggy `cfg.py` that C v3 T5 r1 applied (taken from that run's saved `final.diff`), in which a tab before `;` is not treated as a comment.
- **The verifier** (`spec_checks`) gets 7 fixed checks: one regressed, two still-failing (including the tab-comment case the buggy code fails), one invalid, two fixed and one stable. They include non-ASCII text, quotes, tabs and stderr output.
- **The rubric judge** (`verdict`) answers pass.
- Both binaries run `sting ask` on a fresh copy of the T5 repo at the same path with the same prompt. `.bench/p7/differential.py` then diffs every recorded request. The only normalization is unittest's elapsed time.

**Scenarios.**
1. write, then bash, then done.
2. As 1, plus `read` with offset/limit, a bash run with more than 2 KiB of multi-byte output and stderr that exits 1, and a rubric FAIL on the first `done`. The agent then makes an `edit`, re-runs the tests and passes on the second `done`.
3. Edge inputs: the task padded with a space and tabs, `bash` running `exit 7`, `read` of a missing file, and an `edit` whose `old` text does not match.

| builds | scenario 1 | scenario 2 | scenario 3 |
|---|---|---|---|
| go@e001310 vs c@5b1cf63 (the v3 builds behind the result in question) | 5 of 5 requests identical | 11 of 11 identical | not run |
| go@7cddbdf vs c@be5712b (heads used below) | 5 of 5 identical | 11 of 11 identical | 3 divergences (below) |

In scenarios 1 and 2, both judges receive byte-identical inputs: the agent requests, the verifier request (pre-change text, surface, prompt layout), and the rubric request (rendered checks with pre/post runs and classes, claim, commands after the last edit, changes, diff, post-change content, transcript, truncation). This holds for both build pairs. No judge-input difference explains the C false passes.

**Scenario 3 divergences.** These change what the verifier and judge see. None of them occurs in the two C v3 T5 false-pass transcripts.

| # | input | Go | C | fix |
|---|---|---|---|---|
| D1 | task `" \t<task>\t"` | `strings.TrimSpace` on both ends (go `cmd/sting/cmd_ask.go:52`) | trims only trailing `' '`/`'\n'`, so `" \tRepository at …"` and `"… Stop when done.\t"` reach the agent, the verifier and the judge (c `src/agent.c:3664`) | C: trim both ends using Go's `unicode.IsSpace` set. CSpecCheck agreed but was out of request budget; handed to Main for a fresh C agent. **Pending.** |
| D2 | bash `echo before; exit 7` | `before\n\n[shell error: shell: exited]` (go `agent/tools.go:185`). The shell was also left dead. | `before\n\n[shell exited with status 7; restarted]` (c `src/agent.c:2286`) | Go adopts the C text and now restarts the shell. GoAgents made the change, covered by `TestShellExitRestartsAndErrorTexts`; uncommitted in worktrees/go at the time of writing. |
| D3 | `read` of a missing file | `openat missing.py: no such file or directory` (os.Root op name) | `open missing.py: No such file or directory` (c `src/agent.c:1896-1898`, `strerror`) | Canonical form `open missing.py: no such file or directory`. Go maps `openat` to `open` (done by GoAgents, uncommitted). C lowercases the `strerror` text (**pending**, same hand-off as D1). |

### 2. Rates with the real model

**Setup.**
- T5 only, 6 runs each, with the same protocol as the benchmark.
- Builds: Go head go@7cddbdf (sha256 1e94c689b59c) and C head c@be5712b (sha256 6fca1272b8b9). Both are newer than the v3 builds; the change in between that the judge can see is that ignored sandbox changes (`__pycache__`, git-ignored files) are no longer listed.
- The proxy is the Go head build.
- Seed 960238580; runs started 11:03–11:16 UTC; 3 at a time; `loadavg_1m` 27–40.
- Results: `results/2026-10-08-p7.jsonl`.

**Result.** All 12 runs passed the hidden tests, so there were **0 false passes** for either implementation (Go 0/6, C 0/6).

Counting the v3 runs too, T5 false passes stand at C 2/9 and Go 0/9. A two-sided Fisher exact test gives p ≈ 0.47, so this is consistent with model variance and not with an implementation difference.

The request logs of the two v3 false-pass runs hold only token counts, not bodies. Whether the verifier wrote a tab-comment check in those runs therefore cannot be recovered.

**Conclusion.** No implementation difference in what the C and Go judges receive explains the C v3 false passes. The deterministic differential finds identical inputs for every normal flow, and the real-model rerun shows 0/6 false passes for both. The three edge-case divergences above (D1–D3) are real and are being fixed, but they do not occur in T5 runs.

The following tables are generated by `python3 run.py compare go-head@sting-go=results/2026-10-08-p7.jsonl c-head@sting-c=results/2026-10-08-p7.jsonl`:

#### sting-c, sting-go: overall

| version | cells | passed | success | judge PASS | judge PASS but hidden tests fail | ended at judge FAIL cap | ended on model error | timeouts | median requests / run | median wall s | wall s / passed task | peak tree PSS MiB (median / max) |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| go-head | 6 | 6 | 100% | 6 | 0 | 0 | 0 | 0 | 28 | 216.1 | 251.3 | 42.2 / 49.6 |
| c-head | 6 | 6 | 100% | 6 | 0 | 0 | 0 | 0 | 19 | 155.1 | 157.4 | 25.4 / 31.3 |

#### Proxy tokens per passed task (all cells' tokens / passed cells)

| version | uncached input | cache read | cache write | output | total | cache-read share of input |
|---|---|---|---|---|---|---|
| go-head | 44,738 | 469,884 | 29,118 | 25,435 | 569,174 | 86% |
| c-head | 30,097 | 170,744 | 16,798 | 15,565 | 233,205 | 78% |

#### Agent vs judge/verifier share of proxy tokens

| version | cells with agent self-report | judge+verifier share of input incl. cache | judge+verifier share of output | judge+verifier share of all tokens |
|---|---|---|---|---|
| go-head | 6 | 6.5% | 29.4% | 7.5% |
| c-head | 6 | 10.0% | 42.1% | 12.2% |

#### Per task: passed, median wall s, median proxy tokens (input incl. cache + output)

| task | go-head passed | go-head wall s | go-head tokens | c-head passed | c-head wall s | c-head tokens |
|---|---|---|---|---|---|---|
| T1 | 0/0 | – | – | 0/0 | – | – |
| T2 | 0/0 | – | – | 0/0 | – | – |
| T3 | 0/0 | – | – | 0/0 | – | – |
| T4 | 0/0 | – | – | 0/0 | – | – |
| T5 | 6/6 | 216.1 (160.4–477.1) | 402,734 (214,232–1,581,581) | 6/6 | 155.1 (98.4–221.6) | 190,376 (98,362–456,341) |

#### Hidden-test failures

- **go-head**: none
- **c-head**: none
