# Sting protocol and runtime contract (normative)

Message shapes live in exactly one place: `impl/go/types/types.go`, mirrored by `impl/c/include/sting/types.h`. This file fixes their encoding and the behavior around them. Where it is silent, the implementation must choose the conservative option and record the choice in its README.

## 1. Wire encoding

JSON Lines: one `Envelope` per line, `\n`-terminated, at most 4 MiB per line (rejected before parsing).

- Fields appear in declaration order. Fields tagged `omitempty` are omitted when zero (`""`, `0`, `false`, empty or null slice); all others are always present (empty slices encode as `null` when nil).
- Strings: escape `"` and `\`; escape `\b \f \n \r \t`; other bytes below 0x20 as `\u00XX` with lowercase hex; U+2028 and U+2029 as `\u2028` / `\u2029`; invalid UTF-8 bytes become U+FFFD; nothing else is escaped (no HTML escaping, `<>&` stay literal, non-ASCII stays UTF-8).
- `[]byte` fields are standard base64 with padding.
- `ToolCall.args` is embedded compact JSON (no whitespace outside strings).
- Integers in decimal; the wire carries no floats.
- Decoders reject unknown envelope fields, unknown body fields and unknown kinds.

Conformance: decoding then re-encoding every line of `spec/vectors/envelopes.jsonl` must reproduce it byte for byte, in both implementations.

## 2. Actors

An actor has a name, an incarnation counter, a bounded mailbox and a control lane.

- **Mailbox** bounds both count (default 1024) and bytes (default 1 MiB, payload sizes as encoded). A send that does not fit fails immediately with a full error; it never blocks the sender. `PTYOutput`, `Delta` and `TokenRate` may be coalesced (concatenated / replaced) by the runtime when full; commands are never dropped silently.
- **Control lane**: `Control` envelopes go to a separate small queue processed before the mailbox. It always accepts (a full control lane replaces the oldest entry of the same action/target). Stop and cancel must work while every worker is busy.
- **Incarnation fencing**: when an actor restarts its incarnation increments. Envelopes addressed to an older incarnation are rejected (`error{code:"stale"}` back to the sender) and never delivered; replies to a superseded operation are logged, never applied.
- **Supervision**: a crashing actor (panic / handler error) restarts at most 3 times in 10 s, then stays failed and emits `agent.state{failed}` or `error`.
- **Ordering**: per sender-recipient pair FIFO. No global order is promised.
- **Unsupported kinds**: an envelope whose kind the receiving actor does not handle is answered to its sender with `error{code:"unsupported"}` (`cause` = the envelope's id); it is never dropped silently. `error` envelopes are never answered with errors.
- **Operations**: an operation (`Envelope.Op`) moves through `received → accepted → running → completed | rejected | cancelled | unknown` (`op.state`). A timeout yields `unknown`, never `rejected` or `completed`.

Straight-pipe rendering: model deltas and PTY output reach the terminal through exactly one writer (the UI) with no intermediate re-layout. The UI flushes its output buffer with one `write(2)` per flush, at most every 8 ms or when 16 KiB are buffered, and immediately when the producer goes idle.

## 3. Sessions and multiplayer

`sting serve` hosts a session on a Unix socket (`$XDG_RUNTIME_DIR/sting/<session>.sock`, falling back to `/tmp/sting-<uid>/<session>.sock`; directory 0700). `sting attach [session]` and agents connect to it. The plain `sting` command runs the same session in-process with the local terminal as its first client.

- Handshake: the client sends `hello{principal, client, version}`; the server replies `welcome{session, cwd, members, principal}` and broadcasts `member{joined:true}`. Over the Unix socket the kernel-authenticated peer uid must equal the session owner's uid; a mismatched uid is refused. Linux uses `SO_PEERCRED`; the in-progress Darwin port uses local peer credentials/audit tokens as described below. `hello.token` is required only for transports other than the owner's Unix socket.
- Principals: `human:<name>` or `agent:<name>`, unique within the session. When a hello asks for a principal that is already present (the local terminal counts as present), the server assigns the first free `<principal>#N` (N = 2, 3, …) and reports it in `welcome.principal`. The server stamps `Envelope.Principal` from the authenticated connection; client-supplied values are overwritten.
- Every member may submit `input`, `agent.ask`, `agent.spawn`, `sandbox.*` and `control`. Only the session owner's terminal gets PTY passthrough for interactive programs; other members receive the same `pty.out` stream.
- The server broadcasts every event to every member through a per-member bounded queue (default 4096 envelopes). A member whose queue overflows is disconnected with `error{code:"slow_consumer"}`; it never slows the session.
- The session host publishes `session.state{model, cwd, path, functions, aliases}` at startup, whenever the default model or the interactive shell's cwd, `$PATH`, functions or aliases change (compared field by field), and again whenever a member joins, so a new member has it right after its `member{joined}`. Attached terminals use it for the status bar's model and cwd and as the classifier environment of their route indicator, so their indicator agrees with the session's own classification.

Darwin session transport (native port in progress): C reads `LOCAL_PEERTOKEN`
and uses the system audit-token accessors; pure-Go reads the opaque token plus
version-checked `LOCAL_PEERCRED` and `LOCAL_PEERPID`. The UID/PID come from the
connection's kernel credentials, never a hello field or a subsequent PID
lookup. Missing/malformed credentials and disconnected sockets fail closed.
This authenticates local same-owner session clients; it is **not** a substitute
for Linux's user-namespace containment check. Darwin has no such namespace.
A Darwin sandbox backend must independently prevent access to the host session
socket and other host services/processes before it can claim the containment
guarantees of section 9. That backend is not implemented by the session port.
- Every terminal (the local one and every attached one) shows the same transcript: shell output, agent streams, verdicts, joins and leaves, and every line another member submits. The host publishes each submitted line as a `route` envelope stamped with the submitter's principal and the line's operation id; meta-command lines are published too, as `route{text, route:"none", reason:"meta"}`. A terminal skips `route` envelopes stamped with its own principal (its editor already shows them) and renders every other one as one line `<principal> <cwd basename> <indicator> <text>`: the principal dim, then the prompt part in the indicator's color (`$` shell, `?` llm, `…` more, `/` meta). The `changes` answering a `/diff` carry that line's operation id, and every terminal that saw the line renders them.

## 4. The inverted terminal (UI)

- **Edit mode**: Sting's own line editor. Emacs keys (Ctrl-A/E/B/F/K/U/W/Y/L, Alt-B/F/D), arrows, Home/End, Delete, history (Up/Down, Ctrl-R incremental search), bracketed paste, multi-line buffer for `more`. Enter submits for classification; Alt-Enter submits with `Force: llm`; Ctrl-C clears the line; Ctrl-D on an empty line quits.
- **Prompt**: `<cwd basename> <indicator> ` where the indicator shows the route the current buffer would take as you type (`$` shell, `?` llm, `…` more), recomputed on each keystroke.
- **Passthrough mode**: while a shell command runs (`spec/shell.md`).
- **Stream mode**: while the foreground agent streams. Text deltas are written as they arrive; thinking deltas are dim; each tool call prints one dim line `⏺ name args…` and its result one line `⎿ status, N lines`. Ctrl-C cancels the agent's current operation (`control{cancel}`). Typing during a stream queues the line.
- **Status line**: the last terminal row, redrawn with synchronized output (`CSI ? 2026 h … CSI ? 2026 l`). Segments, in display order: `sting <session>`, model, agents and their states, token burn rate, `Σ` token totals, `Δ` sandbox change count, cwd basename. The burn rate shows only while `tokens.active_calls > 0`; with no active call the segment is omitted. When the segments do not fit in `cols − 1` cells, whole segments are dropped in this order until they fit: cwd, model, `Σ` totals, burn rate, `Δ` changes, agents; a single remaining segment that still does not fit is cut and ends with `…`. A segment is never cut in the middle otherwise.
- **Meta-commands** (exact first word, never classified): `/help`, `/quit`, `/agents`, `/spawn N task…`, `/stop [agent]`, `/diff [agent]`, `/apply [agent] [paths…]`, `/judge [agent]`, `/model provider/model`, `/login [provider]`, `/logout provider [--all|--account ID]`, `/accounts`, `/usage`, `/check`, `/hook push SLOT action`, `/hook pop SLOT`, `/hook list`, `/env` (environment, pool, store residency and memory; `spec/env.md` section 9), `/commit AGENT [NAME]` (the agent's root changes become a new environment).

## 5. Hooks and hotkeys

Ten slots. Slot n (1–10) is bound to F n and to Alt-n (Alt-0 = slot 10). Each slot is a stack; pressing the key fires the top action. `/hook push` and `/hook pop` change a stack and emit `hook.stack`; firing emits `hook.fire`.

Actions: `builtin:<name>` (`help diff apply judge agents stop spawn last-output`), `shell:<command>` (run as if typed, forced shell), `llm:<prompt>` (ask the default agent; `{last}` expands to the last command and its output, capped at 8 KiB).

Event hooks run in addition to slots: `shell.fail` (non-zero `shell.done`), `shell.done`, `llm.done`, `agent.done`, `agent.failed`.

Config: the `[hooks]` table of the configuration (`spec/config.md`): `f1`…`f10` set the slot stacks and `hooks.on.<event>` the event hooks, each a single action or an array listed bottom to top. The defaults are in `spec/default-config.toml`: F1 help, F2 diff, F3 apply, F4 judge, F5 agents, F6 `llm:` explain the last command (`{last}`), F10 stop. An invalid action is reported like any other configuration error and its slot keeps the value of the layer below.

## 6. Models

One normalized stream per model call: `llm.delta*`, `llm.tool*`, then exactly one of `llm.done` or `error`. Native Anthropic/OpenAI adapters speak HTTP/1.1 + SSE directly. Other provider transports use the shipped, pinned auth engine gateway, which runs the reference provider implementation and translates its stream without inventing usage or dropping failures.

- **Anthropic** Messages API and **OpenAI** Responses API have native streaming adapters. Model ids are `<provider>/<model>`, with both parts non-empty. Provider names, models, supported login kinds and custom transports come from the pinned oh-my-pi registry; other providers are not rejected merely because they are not Anthropic/OpenAI.
- **Tool-call gating**: argument fragments accumulate inside the adapter (bounded at 1 MiB per call); a `llm.tool` envelope is produced only after the provider marks that content block / output item complete and the arguments parse as a JSON object. Fragments are never executable and never shown as calls.
- **Retries**: the agent loop is the single owner of generic inference retries; native adapters and the packaged provider implementations do not independently resend transient network/5xx failures. Connect failures before any byte was sent may be retried (max 3, exponential backoff from 500 ms); HTTP 429/529/5xx before streaming started may be retried honoring `retry-after`; anything after the response started streaming is reported as `error{retryable:false}` with the partial turn recorded. Credential refresh/eligible account rotation, transport negotiation and provider-specific semantic/protocol repairs retain their reference safety and replay guards. Those recoveries can dispatch more than one upstream request and must not be described as one physical attempt.
- **Usage**: the provider-reported usage is copied into `llm.done.usage`; nothing is estimated in its place.
- **Dispatch accounting**: `llm.done` and `error` may carry `upstream_attempts:{generation,transport,control,failed}` when the backend reports actual dispatch counts. `failed` can overlap the other classes; summing all four is not a request total. Absence means unreported, not zero or one; reported zero stays distinct from absence. Counts do not estimate tokens, money, judge/verifier calls or retries outside that event. Recorders preserve the supplied object and its scope, never manufacture aggregate totals.

## 7. Credentials and token routing

The native executables ship the complete `sting-auth` package: an executable with pinned Bun runtime and ESM bytecode, adjacent `pi_natives.linux-x64-baseline.node`, and schema-2 `sting-auth.provenance.json`. It uses the actual oh-my-pi credential engine, registry, custom OAuth hooks, authenticated gateway and unchanged full native addon. The addon is resolved only beside the real helper executable, including when the helper is reached through a symlink; neither user-cache fallback nor an embedded-addon extraction path is used. Provenance pins the executable, native source/shipped bytes, runtime, ISA and source patches. Both Go and C installers and canonical adapters must copy and verify the whole package. An unavailable component is an explicit packaging error, never a fabricated successful login.

`sting providers` lists real provider capabilities. `sting login [provider]` uses the provider's registered API-key, PKCE, device-code or custom flow; `claude`, `codex` and `chatgpt` retain their documented provider aliases. `sting accounts`, `sting usage`, `sting check` and `sting logout <provider> [--all|--account ID]` expose account identity, quota/health and removal without displaying refresh tokens. The interactive terminal routes the corresponding commands through the same implementation.

Runtime overrides and the pinned engine's credential cascade, `.env` sources, durable account store, provider identity, selection/affinity/rotation, rate-limit blocks, usage-cache rules and cross-process refresh leases are used rather than parallel hand-copied provider logic. Existing `STING_ANTHROPIC_API_KEY` / `ANTHROPIC_API_KEY` and `STING_OPENAI_API_KEY` / `OPENAI_API_KEY` overrides remain supported. Trusted legacy import preserves Sting's existing accounts and Claude Code/Codex subscription sources; subsequent refresh synchronizes the originating foreign store conditionally and atomically, retaining unrelated fields and mode and never overwriting a newer source value.

Native stored-credential resolution uses a persistent child `sting-auth resolve-server --stdio` over same-UID private pipes/socket descriptors; it is not an HTTP service. Requests are serialized, bounded NDJSON with uint32 correlation ids and a 1 MiB frame limit including newline. Cancellation, EOF and child exit clean up owned work and refresh leases. Each resolution revalidates current credential state; environment-key overrides keep their native fast path. Neither public proxy routes nor the browser/guest bridge may expose `resolve`, `resolve-server` or future credential-export RPCs.
Native owners must not send JS-safe integers outside the uint32 schema. The C
owner discards/reaps its helper before incrementing beyond UINT32_MAX and
starts a new private transport. A broken resolver pipe must return an error without
terminating the frontend or replacing caller signal dispositions. Darwin C
uses F_SETNOSIGPIPE on the owned write description (XNU pipe SIGPIPE is process-
directed); a thread mask alone is not protection for other unblocked threads.
Existing caller masks and pending signals remain caller-owned. Linux C retains
its generated-SIGPIPE thread-mask fence. Environment changes require serialized
mutation and restart, not reuse of an old credential selection.
The C owner uses one monotonic 120-second budget for queue waiting and transport
I/O, not a fresh timeout after lock acquisition. Queued deferred cancellation or
expiry owns no helper state and must not unlock/discard an active exchange.
Cancellation remains disabled only across acquiring ownership and registering
its cleanup; callers that disable cancellation retain that choice. The portable
queue gate retries trylock after sleeps of at most 10 ms rather than blocking in
a cancellation-disabled mutex wait.

With explicit `STING_AUTH_BRIDGE_URL` (`ws://` or `wss://` public `/auth/terminal`) and `STING_AUTH_BRIDGE_TOKEN`, both native frontends send the allowlisted provider/account/login/logout/usage/check command protocol directly to the host PTY service. They do not execute a guest Bun/helper process for this transport, replace the complete credential engine, or gain access to private resolver RPCs. The native clients preserve terminal geometry, streaming output, TLS peer/hostname verification, cancellation and terminal restoration; malformed or oversized frames fail rather than being silently truncated.

The browser management grant is not the guest grant. Each launch mints a fresh VM capability which remains unusable until its matching relay is bound; pending grants expire and stop, disconnect or launch cleanup revokes owned auth/proxy work. This is a lifecycle boundary for a trusted network-capable guest, not adversarial tenant isolation.

The C public terminal bridge is a single-threaded CLI owner, before workers. It
owns an exclusive portable INT/TERM/HUP/WINCH source, preserves caller actions
and masks on return, and acquires guarded raw mode before sending host `start`.
DNS/connect/TLS/upgrade share a five-second budget. DNS uses an owned waitable
native child; default SIGCHLD without NOCLDWAIT and no competing reaper are
required, rather than risking PID reuse during cancellation. stdout uses the
bounded protected writer and drains each output before accepting exit status;
cancellation/expiry closes the connection, restores modes/flags/signals and
reaps the DNS child. Mode restoration does not write screen-reset escapes.


Subscription requests reproduce the pinned reference client's endpoints, ids, scopes, headers, prompt shaping and transport. Constants and imported implementation provenance cite the reference checkout and commit, not memory. Tokens refresh with the reference safety window and absolute-grant metadata, with single-use rotations fenced across Sting processes. Account listing, gateway capabilities and browser assets must never expose refresh tokens. Browser routing uses an authenticated same-origin bridge or the guest's own credential service; no unrestricted credential-injecting CORS proxy is exposed.

Public credential/health JSON and streaming error responses preserve meaningful failures while redacting known refresh grants captured before and after the operation. Refresh-error diagnostics must not bypass the safe account projection. Browser health work requires its bearer capability; an absent Origin is not authorization by itself.

Agent shell environments remove `STING_ANTHROPIC_API_KEY`, `ANTHROPIC_API_KEY`, `STING_OPENAI_API_KEY`, `OPENAI_API_KEY`, `STING_AUTH_BRIDGE_TOKEN` and `STING_AUTH_GATEWAY_TOKEN`, including host-root and no-sandbox execution. This is not a general secret or network isolation mechanism: browser Origin checks do not authenticate arbitrary native clients, and the network-capable guest root is a trusted credential owner. Use env-root filesystem isolation and the real no-network boundary when untrusted tools must not reach host credential files/services; host-root and no-sandbox modes deliberately retain host visibility. Do not describe general guest relay access as adversarial tenant isolation.

OAuth manual-code input uses the flow-specific cancellation signal even without `--headless`, so an HTTP callback winning closes the outstanding reader. `--headless` suppresses automatic authorization-URL opening; it does not select a Chromium launch mode. Browser-session cookie capture requires a real Chromium executable and a usable graphical session or an explicitly configured headless launcher where the helper runs. It uses a fresh private profile, not cookies from the harness tab. Startup, CDP opening/requests and polling share a five-minute lifetime; cancellation, disconnect, malformed replies and child exit settle owned work, terminate the private child and remove its profile.

`sting proxy [--listen 127.0.0.1:8787]` exposes the same routing to other programs: `POST /v1/messages` (Anthropic-compatible) and `POST /v1/responses` (OpenAI-compatible) forward with injected credentials, streaming bodies through unbuffered; `GET /v1/usage` returns running token totals per account; it binds loopback only unless `--listen` says otherwise and then requires `Authorization: Bearer <proxy token>`. Multiple accounts per provider are used round-robin with per-account concurrency limits and 429 backoff.

Both endpoints accept streaming and non-streaming requests (a non-streaming body is forwarded as-is and its JSON `usage` counted; the Codex backend only streams, so a non-streaming `/v1/responses` to a Codex account is answered by streaming upstream and assembling the final response object). `GET /v1/usage` returns `{"accounts":[{"provider","account","account_id","requests","errors","input_tokens","output_tokens","cache_read_tokens","cache_write_tokens"}]}`. `GET /v1/requests[?since=<seq>]` returns the per-request log since the proxy started: `{"requests":[{"seq","start_ns","end_ns","first_byte_ns","provider","account","model","path","stream","status","input_tokens","output_tokens","cache_read_tokens","cache_write_tokens"}]}` (Unix nanoseconds), so benchmarks can attribute every model call. Sting itself is routed through a proxy with `STING_ANTHROPIC_BASE_URL` / `STING_OPENAI_BASE_URL` / `STING_CODEX_BASE_URL` and any placeholder API key (the proxy replaces client credentials). `sting ask` is the headless single-task command.

The C `sting llm` stdout owner is loop-driven: pending bytes are capped at 1 MiB,
flushes at 64 KiB/16 syscalls, and five seconds without write progress fails.
Normal completion drains ordered output before success; cancellation performs
bounded teardown and may discard residual output. Write/overflow/stall errors
cancel owned upstream work and force failure status. INT/TERM/HUP remain
serviceable while stdout is backpressured. Broken pipes return EPIPE without
changing caller SIGPIPE dispositions or consuming preexisting pending SIGPIPE:
Darwin temporarily owns/restores the write-description NOSIGPIPE bit; Linux
fences its generated signal with a restored thread mask. This is not a promise
of bounded blocking regular-filesystem I/O or stalled stderr diagnostics.

## 8. Agents, tools and the completion gate

An agent is an actor owning: a sandbox (§9), an agent shell inside it, a conversation, and a model. Tools (JSON Schema, validated before execution):

| tool | args | effect |
| --- | --- | --- |
| `bash` | `cmd`, `timeout_s` (default 120, max 1800) | run in the agent shell; output capped at 64 KiB (head and tail kept, middle elided and marked) |
| `read` | `path`, `offset`, `limit` | read a file in the sandbox |
| `write` | `path`, `content` | create or overwrite a file |
| `edit` | `path`, `old`, `new` | replace exactly one occurrence; zero or several matches is an error |
| `done` | `summary`, `evidence` | claim completion |

A `done` call never ends the task by itself. It triggers the judge (§10). A failed verdict is returned to the agent as the tool result, listing every failed or unknown criterion, and the loop continues; after 5 failed verdicts the agent stops in state `failed`. Only a passing verdict yields `agent.state{done}`.

`/spawn N task` starts N agents on the same task, each with its own sandbox, run concurrently (bounded by provider concurrency), each judged independently; `/apply <agent>` dumps the chosen one.

## 9. RAM sandboxes

Linux, unprivileged. Every sandbox (an agent's, the judge's checks, `sting sandbox`, `sting env run|shell`) has a root chosen by `sandbox.root`, a project overlay, a size-capped `tmpfs`, its own PID namespace and, where the systemd user manager allows, its own cgroup. Processes started in the sandbox inherit its namespaces; the sandbox lives as long as its init process.

- **`sandbox.root = "env"`** (default): the root is an overlay whose lower layers are the env's identity layer and a materialized environment tree (Alpine packages plus optional Nix paths, content-addressed, kept in RAM; `spec/env.md`), and whose upper layer is in the sandbox's tmpfs. The user namespace maps the caller to uid 0 (`env.user = "root"`) or to itself (`"self"`). Only the project directory and `env.host_paths` (read-only) come from the host; `$HOME` is a directory of the root overlay; no host environment variable passes through. Details: `spec/env.md` section 8.
- **`sandbox.root = "host"`**: the user namespace maps the caller's uid/gid to themselves and the host root stays visible read-only, as described next.

In both modes the project gets an `overlay` mount (`lowerdir=<project, named through /proc/self/fd/<n>>,upperdir=…,workdir=…,userxattr`; the upper gets the project directory's mode first) at its real path, its upper and work directories in the sandbox's tmpfs, so agents see the project where it is while every write lands in RAM. The tmpfs size is `sandbox.size` (default 50% of MemAvailable at creation), capped at the RAM budget below. A project directory that itself contains mount points is refused with a precise error.

Host mode: one tmpfs (`nosuid,nodev`, size as above) is mounted on `/tmp`, and directories in it (mode 1777) are bound on `/tmp`, `/var/tmp` and `/dev/shm` (the last two only when they exist on the host), so every write of the sandbox shares one cap; `$HOME` gets its own overlay with its upper layer in that tmpfs, discarded at close (not part of Diff/Apply; when the project lies under `$HOME` the project overlay is stacked on top at its path); every other mount is remounted read-only, except the mounts at or below `/proc`, `/sys` and `/dev` that were read-write, whose nodes stay writable. Only the project's upper layer can be dumped to disk. Mounts inherited into a user namespace are locked and overlayfs refuses a lower directory with locked submounts, so when submounts exist under `$HOME` (outside the project) each entry of `$HOME` is overlaid separately, descending only into directories that contain submounts; plain files and symlinks directly inside those ancestor directories stay read-only, and the submounts themselves are restored read-only on top.

Writes stay in RAM, and therefore off the host disk, only while their pages cannot be swapped: a user namespace cannot mount tmpfs with `noswap`, so tmpfs pages can be written to a swap device unless the sandbox runs in a cgroup with `memory.swap.max = 0`. Sting therefore runs the sandboxes of a session in one transient systemd user scope (requested over `$XDG_RUNTIME_DIR/systemd/private`, falling back to the user bus) with `Delegate=yes`, `MemoryMax=` the RAM budget `sandbox.ram_budget` (one budget shared by all sandboxes of the session, default 50% of MemTotal) and `MemorySwapMax=0`, and gives each sandbox its own leaf cgroup with `memory.max` = its size, `memory.swap.max = 0`, `memory.oom.group = 1` and `pids.max = 4096`, entered with `clone3(CLONE_INTO_CGROUP)`. An out-of-memory kill ends the whole sandbox and is reported as such. Without a systemd user manager (or without cgroup v2 or memory delegation) Sting prints one warning line and the tmpfs sizes are the only limit; then tmpfs pages can reach a swap device. Exact texts: `spec/env.md` section 8.5.

Fast start: each session runs one template process that owns a user namespace and a minimal mount namespace (created once); sandboxes are cloned from it with only new mount and PID namespaces (plus a network namespace for `--no-net`), and `sandbox.pool` sandboxes for one (env, project, network, size) are kept parked in the session with their shell already running, so taking one needs no system call. Both root modes use the template; sessions use the pool (`spec/env.md` sections 8.1, 8.4, 8.6).

Containment (a sandboxed agent must not reach the user's live session or processes): the sandbox has its own PID namespace with a fresh `/proc` mounted inside, so host processes are invisible and cannot be signalled; in host mode `$XDG_RUNTIME_DIR` (or `/run/user/<uid>`) is covered by an empty tmpfs, and in env mode it does not exist inside, hiding the session socket, ssh/gpg agents and D-Bus; every sandboxed process runs with no capabilities and `PR_SET_NO_NEW_PRIVS`. The session server additionally refuses any peer whose user namespace (`/proc/<peer pid>/ns/user`) differs from its own. `--no-net` adds a network namespace (no network, which also closes abstract Unix sockets); without it, abstract Unix sockets and the network stay reachable, and that is documented as the remaining exposure.

- **Diff**: walk `upper/`. Regular files and symlinks are `add` (absent below) or `modify`; a character device 0/0 is a whiteout (`delete`); a directory with xattr `user.overlay.opaque=y` is `opaque`.
- **Apply** (dump to disk): replay the diff onto the destination (default: the lower directory) in a deterministic order: deletes deepest-first, opaque directories emptied, then directories, then files written to a temp name in the same directory and renamed into place, preserving mode bits and symlink targets.
- **Ignored changes**: Diff marks a change `ignored` when the path is not tracked by git and either (a) git is installed, the lower directory is inside a git work tree and `git check-ignore` reports the path (the project's `.gitignore` files, `.git/info/exclude`, the user's `core.excludesFile`), or (b) the path matches the built-in tool-cache list: a path component `__pycache__`, `.pytest_cache`, `.mypy_cache`, `.ruff_cache`, `.hypothesis` or `.nyc_output`, a file name ending in `.pyc` or `.pyo`, a file named `.coverage`, or anything under `node_modules/.cache`. Everything under an ignored directory is ignored. Ignored changes are still listed, after the others and dim (at most 10, then `… N more ignored`), but Apply without explicit paths skips them, the status bar's `Δ` counts only the others, and the judge's change list, diff, file contents and mechanical scan exclude them. Apply with explicit paths applies every named path, ignored or not.
- **Destroy**: the sandbox's init kills every process of its PID namespace (or Sting kills the init through its pidfd), then `1` is written to the sandbox's `cgroup.kill` when it has a leaf; the tmpfs disappears with the namespace.
- **Commit** (env mode): `/commit AGENT [NAME]` turns the agent's root upper (not the project's) into a new environment whose parent is the agent's (`spec/env.md` sections 8.8 and 9).

Hosts without unprivileged user namespaces or overlayfs fail sandbox creation with a precise error; there is no silent fallback to running unsandboxed, nor from env mode to host mode. A tmpfs upper layer needs Linux 6.6 or later (tmpfs gained `user.*` extended attributes in 6.6; before that overlayfs mounts but opaque directories fail with EIO and renaming a merged directory fails with EXDEV): the template probes `setxattr` of a `user.*` attribute on its tmpfs at start and fails with the error text of `spec/env.md` section 8.1.

## 10. Judge

The judge is separate from the agent it evaluates and runs fresh model calls with no access to the agent's conversation except the evidence it is given. Ignored changes (section 9) are excluded from all evidence.

1. **Mechanical checks** (always, before any model call), over lines added in the sandbox diff: `TODO`, `FIXME`, `XXX`, `placeholder`, `not implemented`, `unimplemented!`, `NotImplementedError`, `panic("TODO`, `pass  # TODO`, `...` as a whole statement; tests marked skipped/ignored in added lines. Each hit fails criterion `no-placeholders` with file:line evidence.
2. **Specification checks**: a verifier call (forced strict tool, uncached) sees the task, the pre-change text of modified files, the added paths and the post-change declarations without bodies, and writes at most 24 checks `{id, requirement, command, derivation, expect_exit, expect_stdout}` derived from the task and documentation only. Each check runs in disposable no-network sandboxes on the pre-change and the post-change tree (20 s and 4 KiB per run, 120 s per tree) and is classified `fixed`, `stable`, `regressed`, `still-failing`, `invalid` or `not-run`. In env mode the post-change sandboxes (and every other judge sandbox standing for the agent's result) run on the agent's result tree, which includes its root changes as `/commit` would record them, and the pre-change sandboxes on its original env tree (`spec/env.md` section 8.7). A defective check never fails the agent by itself; the agent may dispute one in `done.evidence` with proof and the judge must answer every dispute.
3. **Rubric call**: the rubric's criteria become a JSON Schema whose properties are criterion ids, each `{result: pass|fail|unknown, evidence: string}`, all required, no additional properties. Anthropic: forced tool use with that schema as `input_schema`. OpenAI: `text.format` `json_schema` with `strict: true`. The evidence holds the claim, the check results, the commands run after the last edit with exit status, the change list, the unified diff, the full post-change text of changed files (bounded) and a transcript excerpt.
4. **Verdict**: `pass` only if every mandatory criterion is `pass`. `unknown` counts as failing.

Default rubric `complete`: `task-done`, `requirements-covered` (every requirement stated in the task and in the touched code's documentation is met, boundary cases included, each backed by a check or command result), `no-placeholders` (mechanical), `tests-run` (tests or the build ran after the last edit and passed), `claims-supported` (every claim in `done.summary` is backed by a command result or diff hunk).

## 11. Measurement

`sting bench` prints JSON lines `{name, value, unit, conditions}`:

- `rss_idle_kb`, `rss_after_classify_kb`, `rss_after_stream_kb`, `rss_peak_kb`: current/peak self-process RSS after startup, 10 000 classifications and a streamed call against the local SSE fixture. Linux uses `VmRSS`/`VmHWM` from `/proc/self/status`. Darwin uses `proc_pidinfo(PROC_PIDTASKINFO).pti_resident_size` and `getrusage(RUSAGE_SELF).ru_maxrss`, both originally bytes. The legacy `kB` unit/metric suffix means **1024 bytes**, explicitly recorded in `conditions.memory_unit_bytes`. Never divide Linux's already-KiB values again. Peak is max(kernel peak, highest current RSS sampled).
- `classify_ns`: mean over the conformance vectors.
- `parse_mb_s`: bash parser throughput over `spec/vectors/bash/*.sh`.
- `actor_msgs_s`: envelopes per second through a 2-actor ping-pong.
- `stream_tokens_s`: tokens per second through the SSE adapter from the local fixture.

Footprint claims always name the profile and conditions measured; nothing is reported that was not measured.
Memory conditions name `rss_source`, `peak_rss_source` and `memory_scope`.
Darwin peak details use `rusage_maxrss_kb`, `resident_size_kb` and
`max_sampled_resident_size_kb`, not Linux-only `vmhwm_kb`/`vmrss_kb` labels.
These are frontend-process RSS measurements, not Darwin `phys_footprint`,
guaranteed resident/unswappable RAM, memory limits, or aggregate VM/helper/auth/
deployment memory. Failure to read kernel counters fails the benchmark; do not
substitute allocator/virtual-memory statistics or zero values.
