# Sting reference library (main branch, scope: `todo.md`)

Local, pinned copies of every external project, spec, doc page and paper that
`todo.md` names or directly implies. Only `manifest.tsv`, `fetch.sh` and this
README are tracked by git; everything else under `reference/todo/` is ignored.

## Layout

| Path | Content |
|---|---|
| `repos/<owner>__<repo>/` | shallow (`--depth 1`) git checkouts, detached at the pinned commit |
| `papers/<ID>-<slug>.pdf` + `.txt` | arXiv PDFs and `pdftotext -layout` text |
| `docs/<host>/<slug>.{html,md,rst,json}` | web docs/specs; `.html` pages also have a pandoc `gfm` `.md` |
| `manifest.tsv` | one row per reference: `id kind name canonical_url local_path pinned mentioned_in status note`; `local_path` is relative to this directory |
| `fetch.sh` | rebuilds the library from `manifest.tsv` |

`pinned` is the commit SHA for repos and `sha256:` of the stored file for papers/docs.

## Refresh

```sh
./reference/todo/fetch.sh          # fetch everything missing; existing paths are skipped (idempotent)
JOBS=4 ./reference/todo/fetch.sh   # less parallelism (default 8)
./reference/todo/fetch.sh --pin    # print current id<TAB>pin for everything on disk
```

Repos are re-fetched at the pinned SHA (`git fetch --depth 1 origin <sha>`; verified
for GitHub and git.savannah.gnu.org). To move to newer upstream, delete the local
path, blank the `pinned` cell, rerun, then write the `--pin` output back into the manifest.
Note hints `src=<url>` (download URL differs from canonical), `ref=`, `sparse=` are
read by `fetch.sh`.

## Coverage

77 manifest rows, about 2.0 GB on disk (repos 1.9 GB, papers 95 MB, docs 7.4 MB).

| kind | ok | not-found |
|---|---|---|
| repo | 24 | 1 (X01 MetalX) |
| paper | 24 | 0 |
| doc | 24 | 0 |
| spec | 4 | 0 |

Sparse/partial checkouts: **none**. No repo came near the 800 MB threshold. The largest
shallow checkouts are pydantic-ai 417 MB, hermes-agent 331 MB, oh-my-pi 291 MB, ghostty 142 MB,
codex 133 MB. All repos are complete trees at depth 1, so they have no history.

## Failures, ambiguities, substitutions

- **X01 "TMC's MetalX": not-found.** Searches: web (`MetalX TMC Metal Swift`,
  `"metalx" github swift`, `metalx travis cline`), `gh search repos MetalX` (hits: CADIndie/MetalXR,
  elcritch/metalx [Nim], alisamaiee/MetalXSwiftUI, a trading bot), `gh` code search `metalx user:tmc`
  (0 hits), and the full `tmc/apple` tree (6945 paths, none named metalx). "TMC" in web search
  resolves only to the mining company "TMC the metals company". Two candidates are cloned and
  labelled CANDIDATE in the manifest: **R11 `tmc/apple`** (Travis Cline, GitHub `tmc`: Go bindings
  for Apple frameworks incl. `metal/`, `metalkit/`, `x/swiftui`; most plausible) and
  **R12 `elcritch/metalx`** (Nim "macos metal bindings"; exact name, unrelated author). The user
  needs to confirm which project is meant.
- **NAC → `arcee-ai/nac` (R08).** This is an inference, not a confirmed match. It is the only
  agent-harness project named "nac" in a GitHub repo search sorted by stars; the other results were
  Nacos and network-access-control tools. Its README describes "an open-source agent harness for
  longer, ambitious tasks", which fits the todo's list of harnesses to benchmark against.
- **Hermes → `NousResearch/hermes-agent` (R06).** Nous Research's agent harness, not the Hermes LLMs.
- **Pydantic:** both `pydantic/pydantic` (R09) and `pydantic/pydantic-ai` (R10) are cloned because
  "Pydantic-style dependency hell" could refer to either.
- **pi-mono:** `badlogic/pi-mono` now redirects to `earendil-works/pi`. The clone URL is kept as named
  in the oh-my-pi README.
- **GNU Bash:** the GitHub mirror `bminor/bash` returns 404, so the repo is cloned from the official
  `git.savannah.gnu.org/git/bash.git`.
- **Kernel docs (D01–D03):** git.kernel.org sends scripted clients an anti-bot (Anubis) challenge
  page, so the `.rst` files are downloaded from Linus's official GitHub mirror `torvalds/linux`
  master (`src=` hint).
- **OpenAI/Anthropic docs:** `platform.openai.com` redirects to `developers.openai.com`, and the old
  `api-reference/responses-streaming` URL returns 403. Both vendors publish official `.md` renditions,
  and those are stored instead of JS-rendered HTML.
- **Apple Metal docs (D28):** the HTML page is JS-rendered, so the DocC JSON content source is stored.
- **ZFS-in-RAM:** OpenZFS has no dedicated "pool on RAM" guide. zpoolconcepts(7) calls file vdevs
  "strongly discouraged ... primarily for experimental purposes". The recipe has to be assembled from
  D05/D06 (vdevs on `/dev/zram*` or tmpfs files), D03 (zram), D02 (tmpfs) and D04 (`/dev/shm`).
- **Not fetched:** these names are too generic to have a single canonical reference: Go, C, Swift,
  SSH, Apple M5, Lord of the Rings. Go WebAssembly and Apple Metal are covered by D24 and D28.

## References per `todo.md` bullet

| todo.md | Bullet | References |
|---|---|---|
| 3–5 | Sting harness, elegance, any box/VM | (general) R01 oh-my-pi, R02 pi-mono as prior-art harnesses |
| 9 | Go primary | R20 mvdan/sh, R11 tmc/apple (Go), D24 |
| 10 | C secondary target / parity | R19 GNU Bash (C), R21 tree-sitter-bash (C parser), R13 ghostty (libghostty C API) |
| 11 | macOS-first Metal/Swift, "TMC's MetalX" | X01 (not-found), R11 tmc/apple, R12 elcritch/metalx, D28 Apple Metal docs |
| 12 | No libghostty; render directly (Metal/Linux) | R13 ghostty (src/renderer Metal/OpenGL, include/ghostty.h), R14 ghostling, D27 libghostty blog, D28 |
| 13 | RSS < 2 MB | (no external reference named) |
| 14 | OverlayFS ephemeral sandbox in RAM | D01 overlayfs.rst, R15 fuse-overlayfs, D02 tmpfs.rst |
| 15 | ZFS-in-RAM + OverlayFS, /dev/shm, Puppy Linux | R16 openzfs/zfs, R17 openzfs-docs, D05 zpoolconcepts(7), D06 zpool-create(8), D07 OpenZFS FAQ, D03 zram, D02 tmpfs, D04 shm_overview(7), D08 PuppySave, D09 HowPuppyWorks, D10 PupMode, D11 woof-CE site, R18 woof-CE (initrd-progs/0initrd/init) |
| 16 | No Hermes/Pydantic dependency hell | R06 hermes-agent, R09 pydantic, R10 pydantic-ai |
| 17 | No inline `if err` | (style rule; no external reference) |
| 21–23 | Inverted terminal: `valid_bash(cmd)` else LLM | R19 GNU Bash (parse.y), D12 POSIX XCU ch.2 (2.10 Shell Grammar), D13 Bash manual, R20 mvdan/sh (syntax/), R21 tree-sitter-bash |
| 24 | Replace terminal/SSH/Codex/Claude switching | R22 openai/codex, R23 anthropics/claude-code |
| 25 | Wasm browser terminal / custom shell | D24 Go wiki WebAssembly, R24 xterm.js, R20 mvdan/sh (interp/ for a custom shell) |
| 29–32 | Types file, hooks/hotkeys, actor messages, multiplayer | (no named project) prior art in R01 oh-my-pi, R02 pi-mono, R08 nac (orchestrator/threads) |
| 36 | Proxy routing Claude/Codex tokens like oh-my-pi | R01 oh-my-pi (packages/ai/src/auth, auth-gateway, auth-broker, providers/anthropic*.ts), R02 pi-mono, R22 codex (codex-rs/login: ChatGPT OAuth), D17 Anthropic streaming, D18 Messages API ref, D21 OpenAI streaming guide, D22 Responses streaming events, D23 Responses create |
| 37–38 | Token burn rate, trillion tokens/day hyperparallelism | P17 SGLang (throughput), P01 RLM |
| 39 | Typed semantic constrained prompts as judge (rubrify, arXiv) | R03 rubrify, R04 harn, R05 gepa, P22 GEPA; judges P02 MT-Bench, P03 Prometheus, P04 Prometheus 2, P05 G-Eval, P06 FLASK, P11/P12 surveys, P13 position bias; rubrics/checklists P07 CheckEval, P08 TICK, P09 Rubrics as Rewards, P10 HealthBench; constrained decoding P14 Outlines, P15 GCD, P16 XGrammar, P17 SGLang, P18 JSONSchemaBench, P19 format-restriction caveat; vendor docs D14 Claude structured outputs, D15/D16 Claude tool use, D19 OpenAI structured outputs, D20 function calling |
| 40 | Benchmark vs Hermes, RLM, NAC | R06 hermes-agent, R07 alexzhang13/rlm, P01 RLM paper, D25 RLM blog, R08 arcee-ai/nac, D26 nac blog |
| 42 | Lazy/reward-hacking agents; self-debug, self-reinforce, completeness | P23 ImpossibleBench, P24 emergent misalignment from reward hacking, P09 Rubrics as Rewards, P20 Self-Debug, P21 Reflexion |

## Why these papers

Each pick is either a primary method paper or a widely cited baseline for its topic. The manifest
`note` column has the reason for each one.

- LLM-as-judge foundations: P02 (bias taxonomy), P05 (form-filling with probability weighting),
  P13 (position-bias fix).
- Rubric-conditioned judging: P03/P04 (rubric in the prompt), P06 (skill rubrics), P10
  (per-example rubric grading at scale).
- Checklists as constraints: P07, P08. Rubric to reward: P09.
- Constrained/structured decoding: P14, P15, P16, P17, plus P18 as a benchmark and P19 as the
  counter-evidence on format restrictions.
- Surveys: P11, P12. Reward hacking and self-correction: P20, P21, P23, P24.
- Dependencies of rubrify: P22 (GEPA).
