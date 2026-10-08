# Sting

An agent harness that kills slop. Sting is an inverted terminal: every line you type goes to a coding agent, unless it is valid Bash, in which case it runs directly in your real, persistent shell.

```
if (valid_bash(line)) { run(line); return }   # decided from a full Bash AST + command resolution
llm(line)                                      # agent in a RAM sandbox, completion proven to a judge
```

## Branches

| Branch | Contents |
| --- | --- |
| `main` | Vision ([todo.md](todo.md)), the shared contract ([spec/](spec/README.md)), the prior designs ([c-agent-harness-design/](c-agent-harness-design/README.md), [go-agent-harness-plan/](go-agent-harness-plan/README.md)), reference manifests |
| `go` | Primary implementation (Go 1.26, standard library + `mvdan.cc/sh/v3`) |
| `c` | Parity implementation (C17, libc; OpenSSL loaded with `dlopen` only for TLS) |

Both implementations follow [spec/](spec/README.md) and are checked against the same conformance vectors: [classify.tsv](spec/vectors/classify.tsv) (82 routing cases), [envelopes.jsonl](spec/vectors/envelopes.jsonl) (byte-exact wire format) and [bash/core.jsonl](spec/vectors/bash/core.jsonl) (Bash ASTs; the C parser port reproduces mvdan's AST JSON byte for byte on all 303 core and 2700 corpus inputs).

## What works

- **Inverted terminal.** Bash-AST classifier ([spec/classify.md](spec/classify.md)): lines that parse and whose commands all resolve run in a long-lived interactive bash on a PTY (job control, full-screen programs, `cd`, aliases, functions and `$?` persist); prose, questions, contractions and unresolved words go to the agent; open constructs continue on `> `. Live route indicator while typing, `$ ` forces the shell, Alt-Enter forces the agent.
- **Rendering.** Direct TTY writes, no TUI framework: one `write(2)` per flush (≤ 8 ms or 16 KiB), synchronized output, Unicode 14 cell widths, explicit row breaks, status line with agents and live token burn rate.
- **Agents.** Tool loop (`bash`, `read`, `write`, `edit`, `done`) over Anthropic Messages, OpenAI Responses and the ChatGPT/Codex backend, using API keys or existing Claude/Codex subscription logins. `/spawn N task` runs agents in parallel.
- **RAM sandboxes.** Rootless user + mount + PID namespaces; the project is an overlay with a tmpfs upper layer at its real path; `$HOME`, `/tmp`, `/var/tmp`, `/dev/shm` writes stay in RAM; the rest is read-only; no capabilities, `no_new_privs`, hidden runtime dir, optional `--no-net`. `/diff` lists changes, `/apply` dumps them to disk.
- **Completion is judged, not claimed.** `done` triggers a mechanical placeholder scan of the added lines plus a separate model call whose rubric criteria are compiled into a strict JSON Schema (typed constraints); unknown counts as fail; five failed verdicts stop the agent.
- **Actors and multiplayer.** Bounded mailboxes (count and bytes), a control lane that stop/cancel always get through, incarnation fencing, bounded restarts. `sting serve` / `sting attach` share one session over a Unix socket; peers from other uids or user namespaces are refused.
- **Hooks.** Ten hotkey slots (F1–F10, Alt-1..Alt-0), each a stack of `builtin:`, `shell:` or `llm:` actions, plus event hooks such as `shell.fail`.
- **Token routing.** `sting proxy` serves `/v1/messages` and `/v1/responses` with subscription credentials injected, round-robin across accounts, per-request usage log.

## Run

```sh
git checkout go && make build && ./bin/sting      # Go
git checkout c  && make && ./bin/sting            # C
```

Subcommands: `classify`, `ast`, `ask` (headless agent task), `llm` (one model turn), `proxy`, `login claude|codex`, `serve`, `attach`, `sandbox`, `bench`. Linux only for now (user namespaces, overlayfs).

## Measured on this host

`sting bench` (same workloads in both builds; 64-CPU Linux 6.8, go1.26.0 `-ldflags '-s -w'`, gcc 12.3 `-O2`):

| Measurement | Go | C |
| --- | ---: | ---: |
| idle RSS (bench process) | 7.8 MB | 2.0 MB |
| classify, real `$PATH` | 17–19 µs | 4.0 µs |
| Bash parse throughput | 7.9 MB/s | 26–29 MB/s |
| actor ping-pong | 220 k msg/s | 430 k msg/s |
| SSE stream (local fixture) | 0.76 M tok/s | 4.3 M tok/s |
| peak RSS over the bench | 22.8 MB | 5.8 MB |

Interactive `sting` idle RSS: Go 9.2 MB; C 1.4 MB after it releases unused code pages (2.2 MB before that; glibc alone is 1.5 MB). Live TLS model calls raise both (Go ~17 MB peak, C ~8 MB with OpenSSL loaded). The sub-2 MB target is met by the idle C terminal only.

## Not done yet

macOS/Metal front end, Wasm/browser build, ZFS-in-RAM backend, cross-harness benchmark results against Hermes, RLM and NAC (in progress), and the full-fidelity language layer for languages other than Bash described in the prior designs.
