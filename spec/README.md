# Sting shared contract

Three-way parity is this contract on `main` ↔ the primary implementation on `go` ↔ the parity/footprint implementation on `c`. Changes to observable behavior land here first. `main` contains design, shared specifications, vectors and research, not either implementation; Go and C sources and their build files stay on their respective branches. Synchronize shared files by path rather than merging implementation branches into `main` or source-removal commits into either implementation branch. The Go embedding adapter `spec/embed.go` belongs only to `go` and is excluded from shared-file synchronization.

| File | Fixes |
| --- | --- |
| [classify.md](classify.md) | `valid_bash`: Bash AST + command resolution → shell, model or continuation |
| [shell.md](shell.md), [sting.bash](sting.bash) | persistent bash on a PTY, command/barrier/state records, startup files, running as the user's login shell |
| [protocol.md](protocol.md) | wire encoding, actors, sessions/multiplayer, UI, hooks, models, token routing, agents, RAM sandboxes, judge, measurement |
| [config.md](config.md), [default-config.toml](default-config.toml) | TOML configuration: layers, keys, diagnostics, `sting config`, `sting toml` |
| [env.md](env.md), `keys/alpine/<arch>/` | agent environments: content-addressed store, Alpine and Nix sources, decoders, `sting env`, env-mode sandboxes (template, pool, cgroups); the pinned Alpine signing keys |
| `vectors/classify.tsv` | classifier conformance |
| `vectors/envelopes.jsonl` | byte-exact wire conformance (generated from `types/types.go`) |
| `vectors/bash/` | Bash AST corpus and Go-generated JSON ASTs the C parser must reproduce |
| `vectors/env/` | environment conformance: Nix base-32, real narinfos and NARs, real Alpine index and packages, D-Bus scope request bytes, apk version and solver suites (read from the pinned apk-tools clone) |

## Decisions

1. **Bash AST decides validity.** Go parses with `mvdan.cc/sh/v3/syntax` (pinned v3.14.1, standard library only); C ports that parser and must match its AST JSON on the corpus. A line runs as bash only when it parses and every command word resolves (keyword, builtin, alias, function, executable); the prose and question rules catch English that happens to start with a real command. Other languages get the same treatment through their own full-fidelity parsers, not a generic tree.
2. **One shell, really persistent.** User commands run in a long-lived interactive bash on a PTY; commands arrive on fd 3, completion barriers on the PTY, state on fd 4. Job control, full-screen programs, `cd` and aliases behave like a normal terminal.
3. **Linux rendering = direct TTY writes.** No TUI framework, no libghostty: raw termios, one buffer, one `write(2)` per flush, synchronized output for redraws. This works on any box and over SSH and keeps the renderer out of the RSS budget. A native GPU front end (Metal on macOS) consumes the same envelope stream later.
4. **Types in one file.** `types/types.go` declares every message; C mirrors it in `include/sting/types.h`; `vectors/envelopes.jsonl` proves they agree byte for byte.
5. **Actors with fences.** Bounded mailboxes (count and bytes), a control lane that stop/cancel always get through, incarnation numbers that reject stale completions, bounded restarts.
6. **Agents run in RAM.** Rootless user+mount namespace, tmpfs upper layer, overlayfs over the project at its real path. Writes are proposals until `/apply` dumps them to disk. Tmpfs pages stay off disk only inside a cgroup with `memory.swap.max=0` (decision 14). ZFS-in-RAM is not available on this host and is not used.
7. **No SDKs, no dependency trees.** Model adapters are HTTP/1.1 + SSE by hand. Go: standard library plus `mvdan.cc/sh/v3`. C: libc, OpenSSL loaded with `dlopen` (TLS, loaded CA certs on demand via the hashed cert directory, and the hashes and signature checks of `spec/env.md`: SHA-1, SHA-256, SHA-512, RSA PKCS#1 v1.5, Ed25519).
8. **Subscription tokens through the harness.** API keys, Sting's own OAuth store, or existing Claude Code / Codex CLI logins; `sting proxy` exposes the same routing to other tools, with per-account concurrency for throughput. OAuth details are copied from the cloned reference sources, never from memory.
9. **Completion is judged, not claimed.** An agent's `done` triggers mechanical placeholder checks plus a separate rubric model call with a strict JSON Schema (rubrify-style typed constraints); unknown counts as fail.
10. **Go style.** No `if x := f(); cond {` init statements; `go vet` plus `tools/noinlineerr` enforce it.
11. **Footprint honesty.** Measured Go floor on this host: 3.0 MB RSS for an idle hello-world, 11 MB after one TLS request (go1.26.0, `-ldflags=-s -w`). The sub-2 MB target applies to the C build; Go reports its measured numbers.
12. **Sting is a shell, bash is the engine.** Interactive sessions get the inverted terminal; every other invocation (`-c`, scripts, pipes, `ssh host cmd`) is `execve` of bash with the same arguments, and login sessions read bash's own startup files through the posix/`ENV` injection kitty and Ghostty use, so Sting can be the login shell without changing what any program sees.
13. **One TOML file, XDG locations.** Configuration is TOML 1.1 in `$XDG_CONFIG_HOME/sting/config.toml` over `$XDG_CONFIG_DIRS`, parsed by each build's own decoder proven by the official `toml-test` suite; problems are reported and skipped, never fatal, because the shell must always start.
14. **Agents run in an Alpine environment kept in RAM, stored like git.** Environments are built natively from Alpine's signed v2 repositories (apk-tools v3.0.8's solver and install semantics, proven by its own test suite) plus optional Nix binary-cache paths, stored content-addressed (SHA-256 objects, canonical manifests, env objects with parents, refs with generations, gc), materialized as hardlink farms in a tmpfs and used as the overlay lower layer of every sandbox. A per-session template process and a warm pool make a sandbox start a file-descriptor handover; a delegated systemd scope with `MemorySwapMax=0` gives one RAM budget and keeps sandbox pages out of swap. The decompressors (zstd, xz, and in C gzip and bzip2) are written natively in both builds rather than linked.

## References

`reference/<plan>/` holds the cloned packages, papers and docs each plan names: `reference/todo/` (on `main`, merged into both branches: oh-my-pi, openai/codex, claude-code, rubrify, hermes-agent, rlm, nac, ghostty, GNU bash, mvdan/sh, overlayfs/tmpfs/zram docs, judge papers), `reference/shell-config/` (on `main`: TOML 1.1 and toml-test, kitty, VS Code, opencode, alacritty, OpenSSH, tmux, XDG), `reference/ram-env/` (on `main`: Puppy woof-CE, Tiny Core, Alpine, Debian live-boot, Porteus, Linux 6.8, bubblewrap, Apptainer, fuse-overlayfs, squashfuse, user namespace and cgroup delegation docs; its README holds the findings on running agents in RAM), `reference/go-plan/` (on `go`) and `reference/c-design/` (on `c`). Only each `manifest.tsv`, `fetch.sh` and `README.md` are tracked; run `reference/<plan>/fetch.sh` to rebuild. Clones exist only in the worktree that fetched them.
