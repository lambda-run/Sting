# macOS port: development status

The native macOS port is in progress. Both frontends build and run natively
on Apple Silicon (arm64 only; Intel macOS is not claimed), and the
production execution/transport/Apply boundary — a managed no-NIC Alpine
Linux/aarch64 guest under Virtualization.framework — is implemented and
verified end to end (see "Remaining platform work"). What remains open is
full application acceptance: agent/LLM paths are untested without provider
credentials, there is no per-sandbox VM or warm pool yet, and the security
posture has no formal sign-off. A native terminal frontend and its
execution/isolation backend are separate requirements; disabling
sandboxing is not a secure substitute.
The implementation/acceptance checklist is in `todo.md`.
The boundary is designed in
[`macos-backend-design.md`](macos-backend-design.md); the development VM
below remains regression evidence, not production approval.

## Verified on the development Mac

Host: macOS 15.5, Apple Silicon arm64. Go 1.27.3 and Homebrew Bash 5.3.20.

### Native binaries and full application suites

`make build-all` produces three native arm64 Mach-O executables:
`bin/sting` (Go default), `bin/sting-go` and `bin/sting-c`. The Go build
graph compiles in full on Darwin after the cgroup/sandbox/runtime backend
was split into a Linux implementation plus a Darwin guest backend
(`backend_darwin.go`, below); with no deployment reachable it fails with
the explicit boundary `sandbox: the VZ guest backend is not running
(sting-vzlaunch serves the broker over the host socket)`
rather than pretending host isolation. The C build compiles every
portable source natively; the Linux-only guest-side sources (namespaces,
overlayfs, cgroup, Linux env command) are selected
out by the Makefile. `src/backend_darwin.c` implements the real guest
backend over the broker wire (see "C sandbox backend over the guest"
below), including the Darwin `env` command; with no deployment socket
reachable the no-backend fallback path still reports the explicit
boundary rather than pretending host isolation.
Portable parsing code (nix specs, apk solvers,
alpine repos) and the portable ignore/diff classification are real code on
both platforms, not stubs.

`cd impl/go && go test ./...` passes natively, including `internal/vmwire`
(~83 s), `ui` (the real-binary PTY end-to-end suite: interactive asks,
serve/attach, multi-terminal transcript, Ctrl-C/Ctrl-D, streaming,
cancellation — driven through actual Darwin PTYs via `TIOCPTYGRANT`/
`TIOCPTYUNLK`/`TIOCPTYGNAME` and `proc_pidinfo` RSS measurement). Tests
that exercise agent tasks pass `--no-sandbox` explicitly on Darwin; the
session-socket tests use a short `XDG_RUNTIME_DIR` because macOS tempdirs
exceed the 104-byte `sockaddr_un sun_path` limit — the product reports the
`listen unix` error honestly rather than truncating.

`cd impl/c && make test` passes on native arm64: all unit tests, platform
tests (attach, terminal, signals, memory, auth helper/resolver, LLM CLI,
benchmark), the 303 shared Bash corpus vectors, codec suites, fs
beneath/confinement/symlink-race vectors, and the complete Go↔C vm-wire
interop matrix (TLS, hello/hello2, request/reply, window/windows,
admission, plan2, receive2, data2 — all real-TLS differential peers pass).

`sting-go --version` and `sting-c --version` both report the build;
`sting-c sandbox` runs commands in the guest end to end (upload, exec,
diff, `--apply`), and `sting-c env` store subcommands manage the guest
broker's real env snapshots over the wire, identical to the Go binary
(below): `ls`, `show`, `diff`, `verify`, `gc` and `rollback` each open a
throwaway provisioning sandbox, run `ListEnvs`/`ManageEnv` and read the
`/var/sting/pub/env-<target>.json` sidecar back over a `cat` exec.
`env build` stages into the host content-addressed store on both
binaries, runs the package scripts inside a dedicated guest build
sandbox, then installs the materialized tree into the guest env store
marked `.sting-rootfs` — `env run NAME` then pivots the sandbox root
into that tree (rootfs envs, below).
Manual interactive use of both binaries works natively (terminal, PTY,
sessions, serve/attach verified end to end).

### Go guest sandbox backend (verified end to end)

The Go `sandbox` Darwin backend is implemented over the authenticated v2
wire (`internal/vmwire`) against the Linux guest broker (`cmd/vmbroker`),
not the explicit-boundary stub. The full lifecycle is verified against a
real `aarch64` Linux broker over the private transport: `sandbox.New`
opens an authenticated session, uploads the host project into the
persistent guest workspace (`create` + per-file `cat` execs over channel
lanes), `Spawn` runs real execs whose stdout/stderr and exit codes return
over the wire (three separate execs against one persistent sandbox,
including `echo x > out.txt` then `cat out.txt`), `Diff` returns the
guest-side change list folded against the upload manifest — identical
uploads drop to baseline, diverged ones relabel add → modify, so the
report matches the Linux overlay's host-dir lower — `Apply` publishes the
same folded list onto the host with upload-snapshot baseline conflict
checking, `RootChanges` walks the raw upper diff (its destination starts
empty, so unchanged uploads must materialize) and enumerates typed entries
(file/dir/symlink/whiteout/opaque) with lazy content via `open`, and
`Close` destroys the lease.

Wire transport: framed reads run through a dedicated stream goroutine
(`internal/vmwire/session_reader.go`) because a read deadline on
`tls.Conn` poisons it permanently mid-record and plaintext drained into
TLS's read-ahead buffers is invisible to fd-level polling — both left
the broker reporting idle while real frames piled up, hanging exec
settlement. Framed writes run through a dedicated `writeLoop` goroutine
draining a bounded 512-entry FIFO outbox, so a wedged socket write cannot
freeze the read side; a reader death tears the whole conn down via
`onDead`→`terminate` (stop the writer, close the conn). Each op uses one
serialized session: `Conn` admits non-channel
ops (create/diff/destroy) but a channel exec relinquishes its session for
the data phase, so `Exec`/fetch open a fresh session per call.

The C Darwin backend (`src/backend_darwin.c`) is wired end to end over
the same authenticated v2 wire (`st_vmclient` → `internal/vmwire`) against
the same Linux guest broker. The full lifecycle is verified against a real
`aarch64` broker over the private transport: `st_sandbox_new` opens an
authenticated session and uploads the host project (`create` + one
provisioning `tar -x` exec streamed over the stdin lane), `st_sandbox_spawn` runs real
execs whose stdout/stderr and exit codes return over the wire,
`st_sandbox_diff` returns the guest-side change list (a bare
`[]types.Change` sidecar), `st_sandbox_apply` publishes fetched changes onto
the host with upload-time manifest-digest conflict checking, canonical-path
validation and staged atomic writes, and `st_sandbox_free` destroys the
sandbox. The C exec channel lifecycle mirrors the Go client's: receive-lane
credit grants on stdout/stderr, a CREDIT wait before streaming stdin data,
per-END DRAINED acknowledgements and settled-channel reply read. Sends are
staged on a per-exec outbox (`st_vmexec_sendq_*`) that `st_vmexec_poll` and
the chunked `st_vmexec_recv_deadline` flush opportunistically: lane window
prepare steps run as a frame becomes the active send, the sequence publishes
on first write, and a credit re-grant is clamped to the receive room left at
flush time. A wedged TLS write can then no longer starve inbound drains —
the full-duplex deadlock a blocking send hits when a stdin flood is answered
by a stdout flood.

Protocol parity is byte-exact: C and Go share the operation enum
(create=1, exec=2, destroy=3, diff=4), channel-lane plan (stdin=1 send,
stdout=2/stderr=3 receive), reply layout (outcome/termination/exit_code at
the same byte offsets) and the authenticated mutual-TLS identity. A C diff
or destroy request drives the identical broker dispatch as Go.

### Go agent over the guest backend (verified end to end)

The Go agent's Darwin sandbox (`agent` → `sandbox/rt/rt_darwin.go` →
`sandbox.New`) runs the complete tool+shell+judge lifecycle against the
real Linux broker, verified by `go test ./agent` (26.8 s) with no skips on
the sandbox path:

- **Runtime**: `rt_darwin` is a real `Runtime` over `sandbox.New`, loading
  `deployment.json` (the production `vzlaunch` bootstrap: hex binding,
  target, project, environment, baseline). `sandboxEnv`/`registry` report
  explicit unsupported/unavailable rather than pretending host isolation.
- **Interactive shell**: `shell.Start` spawns bash through the guest
  `sting-sh` multiplexer — bash's `sting.bash` uses fd3/fd4 command and
  state channels, which `sting-sh` bridges over the three exec wire lanes
  (stdin, stdout, stderr). `Spawn` materializes `spec.Files[i>2]` into the
  guest workspace and rewrites `/dev/fd/N` references so the rcfile and
  live channel pipes reach the guest. The broker drains interactive stdin
  every iteration rather than only at EOF, so `Exec` commands reach bash
  while it runs. `remoteProcess.Signal` sends a channel-0 Signal frame to
  the broker, which signals the guest child's process group — real
  trappable semantics with the reply carrying the true termination —
  falling back to conn-close only when the exec's wire owner is already
  dead; `sleep`/`timeout` cancellation and shell restart work, and the
  full `TestRunChecksTimeoutsAndBudget` cancellation path passes.
- **File tools write the guest**: `sandbox.Root` (`guestRoot` on Darwin,
  `osRoot` on Linux) issues `cat`/`stat`/`rm`/`mkdir`/`ln`/`mv`/`chmod`
  execs into the guest workspace, so `w.dir` stays the original host tree
  until `Apply`. Pre-change judge trees see the unchanged lower; the
  `.sting-files` materialization directory is excluded from diffs.
- **Judge pre/post**: `throwaway` applies `w.sb`'s guest changes into a
  fresh throwaway sandbox's `Root()` via `applyRootChanges`, so the
  post-change tree shows the sandbox result and the pre tree shows the
  original. `surface()` keeps Python docstrings so the verifier sees the
  added spec file's contract, not just declarations.
- **Multi-sandbox namespaces**: `policy.Target[:8]` is the deployment
  namespace and `r.Target = ns[:8] || instance` — `New` derives a random
  per-instance target inside the namespace, so concurrent agent and judge
  sandboxes get isolated guest workspaces under one deployment while
  `Issue`/admission/`r.Check` keep a strict nonzero-namespace + prefix
  guarantee (pinned single-instance deployments are unchanged).

### C sandbox backend over the guest (implemented; agent integration verified)

The C frontend's Darwin backend is `src/backend_darwin.c` (compiled only
on Darwin — the Linux-only guest-side sources are selected out by the
Makefile). Every `st_sandbox`/`st_rt` operation is a request over the
authenticated v2 wire to the Linux guest broker; nothing runs sandboxed
on the host itself. The chain is `st_vmclient` (`src/vmclient.c`, a
synchronous driver of the async v2 stack on `st_loop`) → `st_vmtls` →
the host unix socket → a bridge into the guest → `vmbroker`
(`cmd/vmbroker` + `internal/vmbroker`).

**Transport path.** `st_vmclient_connect` dials `cfg.sock` —
`~/.local/share/sting/vmvz/vz.sock` by default, or the `sock` field of
the deployment bootstrap — and wraps it in `st_vmtls` (`src/vmtls.c`). The socket is
bridged to the guest's broker listener. For the production no-NIC
Virtualization.framework guest, `sting-vzlaunch` (`vmvz/vzlaunch.swift`)
binds the host path with `--vsock-unix` and its `VsockBridge` pipes each
accepted connection to the guest's virtio-socket port where `vmbroker`
listens (`--port`, default 1024). Both ends of a bridge run nonblocking
and each direction gets its own thread: `VZVirtioSocketConnection`'s fd
is blocking by default, so a single-threaded pump parked in `write()`
starves inbound reads and deadlocks full-duplex traffic. A peer EOF
half-closes the other direction, and a straggler thread is flagged and
joined before the client fd closes so it cannot write into a reused
descriptor. For non-VZ guests — the `sting-dev`
Lima development VM (`tools/macos-vm.yaml`) — the broker instead listens
on an AF_UNIX `--sock` path that a bridge exposes on the host. The Go
frontend uses the identical chain (`internal/vmclient` →
`net.Dial("unix", cfg.Sock)`); Go and C frontends share the broker.

The `sting-dev` relay pair is `tools/macos-bridge-guest.py` (guest:
TCP `:9123` → `/tmp/broker.sock`) and `tools/macos-bridge-host.py`
(host: `/tmp/sting-vz.sock` → `127.0.0.1:9123`, which Lima's usernet
forwards to the guest listener). Both halves must run their relay
sockets in blocking mode after connecting — a leftover connect timeout
would fire mid-stream as `socket.timeout` and half-close a live conn.
When either pump leg dies both sockets close outright, so a dropped
forward never leaves a peer writing into a conn nobody drains.

Lima's usernet forwarder stalls under sustained bulk streams: a
conn stays ESTABLISHED while bytes stop moving in both directions
(the guest-side send wedges in `sock_alloc_send_pskb` and the peer
never reads). The host bridge takes an optional `HOST PORT` pair so
the leg can be carried by a reliable tunnel instead, e.g.
`ssh -N -L 9124:127.0.0.1:9123 -F ~/.lima/sting-dev/ssh.config
lima-sting-dev` then `tools/macos-bridge-host.py 127.0.0.1 9124`.

**Deployment bootstrap (Go/C parity).** `load_deployment` reads
`~/.local/share/sting/vmvz/deployment.json` — `sock`, `binding.session`,
`binding.incarnation`, `target`, `project`, `environment` and `baseline`
(hex fields decoded to fixed digests) — matching Go `loadDeployment`; an
absent or malformed file is not fatal and the bare socket default
stands. The pinned mutual-TLS identity is
`~/.local/share/sting/vmvz/tls/{client.crt,client.key,broker.crt}` with
expected peer name `broker.sting.invalid`.

**Sandbox lifecycle.** `st_sandbox_new` keeps the deployment's 16-byte
target namespace but randomizes its instance half
(`arc4random_buf(target+8, 8)`), so concurrent agent and judge sandboxes
get isolated guest workspaces (`ws-<target-hex>` beneath the broker's
`--workspace` root, `/var/sting/ws` in the deployment) inside
one deployment. It sends a CREATE admit carrying the deployment's
project/environment digests and the resource contract (capabilities =
`RequiredIsolation`, memory = max(size, 1 GiB), pids = 64; flags =
`ShareNetns` unless `no_net`), then uploads the host project: one
provisioning `umask 022; mkdir -p ws && cd ws && exec busybox tar -xf -`
exec whose stdin lane carries a lazily emitted POSIX ustar archive
(header + padded content per entry, ustar prefix/name split for long
paths), sent only after the broker's CREDIT grants. The upload-time
manifest (path, SHA-256, size, mode, kind) is retained as Apply's
baseline.

Every operation opens a fresh serialized session: the wire model admits
non-channel ops (create/diff/destroy) freely on a connection, but an
exec relinquishes its session for the channel data phase, so execs and
fetches each dial again. Exec requests carry a real argv vector (no
shell quoting — `spawn_exec`), a workspace-relative cwd and deduplicated
strictly-sorted environment over three channel lanes: 1 stdin send
(64 KiB window), 2 stdout / 3 stderr receive (1 MiB windows, re-granted
as bytes drain). Shell spawns (`st_sandbox_spawn` with fds beyond
stdio) fork a helper that execs `/var/sting/bin/sting-sh` — the
guest-side multiplexer (`cmd/stingsh`) that maps lane 1 to the child's
command pipe (fd3), merges its output onto lane 2 and its state records
(fd4) onto lane 3 — and pumps the shell's live pipes over the lanes with
`poll()`. Regular-file fds ≥ 3 (the rcfile) are materialized into
`<ws>/.sting-files/fd-N` and `/dev/fd/N`/`/proc/self/fd/N` references in
argv are rewritten to the guest path, mirroring Go `materializeFiles`.
The credit protocol is honoured exactly: no DATA before the peer's
CREDIT, END acknowledges with DRAINED, and receive credit is re-granted
as buffered bytes are released.

`st_sandbox_diff` sends DIFF; the broker writes the change list to
`/var/sting/pub/diff-<target>.json` (the completed reply carries only the
manifest digest and counts), so the entries are read back with `cat`
over a second session and folded against the upload manifest —
identical uploads drop to baseline, diverged ones relabel add → modify.
`st_sandbox_apply` fetches each entry's typed content (L link / D dir /
F file header then bytes) and publishes onto the host with canonical
relative-path validation, upload-time manifest-digest conflict checks
and staged atomic writes (`O_EXCL` + fsync + `rename`; staged symlinks;
delete/opaque → remove). `st_sandbox_apply_to` publishes the same
entries into another guest sandbox's workspace — the post-change
judge/verifier tree when both trees live in the VM. `st_sandbox_free`
sends DESTROY. The agent's file tools route through
`st_sandbox_guest_{read,write,stat,mkdir,rm,chmod,readlink,ln,mv,exec}`
as `/bin/sh -c` execs in the workspace. On the `st_rt` side,
`st_rt_agent` runs `st_sandbox_new` on a detached worker and always
delivers the callback on the loop via `st_loop_post` (cancel-safe);
`st_rt_judge` creates a fresh sandbox for the verifier/throwaway trees.
`st_rt_commit` snapshots a target workspace into a named guest env —
wire ops `CommitSandbox`(5)/`LoadSandbox`(6) snapshot
`ws-<target>` (or a live sandbox's merged view, so exec writes in the
tmpfs upper are captured) to `<workspaceRoot>/envs/<name>`, moving a
replaced env to `<workspaceRoot>/gens/<name>` as its previous
generation — and `sting env run|shell|commit` plus `sting sandbox`
drive those ops over fresh per-op sessions. On Darwin the host env
store is never populated, so `sting env ls|show|diff|verify|gc|
rollback` go over the wire instead: `ListEnvs`(7) returns the broker's
envs with real size, file count, mtime and per-env integrity problems
(verify reads the same document; a missing or empty envs dir is an
empty list, not an error), and `ManageEnv`(8) carries one action —
`stat` (a bounded per-path manifest for `env show`), `diff` (a real
env-to-env tree diff for `env diff`), `gc` (drops non-directories,
non-refname entries and interrupted `.tmp` commits) or `rollback`
(swaps the env with its previous commit generation). Each reply's
manifest digest binds a `/var/sting/pub/env-<target>.json` sidecar the
client reads back through a provisioning exec, like the diff entries —
a failed op's document carries `{"error": ...}` and both clients
surface that message instead of the bare reply outcome. `LoadSandbox`
and `CommitSandbox` failures park the same document (`env run` naming a
missing env reports `no env named X`, not `outcome=3`); since the failed
target never lived, both clients read that sidecar through a throwaway
sandbox's live exec. The sidecars
live under a dedicated `/var/sting/pub` directory — not
`/var/sting` itself — so the directory can be host-mounted read-only
into rootfs env sandboxes without covering their workspace mount,
which lives under `/var/sting/ws`.

**Rootfs envs.** `sting env build [--name N] [PKG...]` builds a real
Linux root filesystem the same way on both frontends: the package set
stages into the host content-addressed store (disk tier on Darwin —
there is no tmpfs), the apk/nix scripts run inside a dedicated
unconfined guest build sandbox (Go `NewBuild`; C's `st_build_*` speaks
the same framed protocol over the exec lanes, streaming lowers and the
upper as tars in both directions), and the materialized tree streams
into the guest env store as one `busybox tar` over an unconfined exec:
`envs/<name>.tmp` unpacks, `.sting-rootfs` marks it, a replaced env
moves to `gens/<name>` for rollback and the tmp dir renames into place.
The broker's LoadSandbox is marker-aware: an env carrying
`.sting-rootfs` is not copied into `ws-<target>` — it is recorded
pending and the next CreateSandbox starts env-mode instead, so
`env run NAME` pivots the sandbox root into the env tree (the broker's
identity layer and the env tree as overlay lowers, the sandbox tmpfs
as the writable upper) with the target's fresh workspace bound at
`/var/sting/ws/ws-<target>` and the sidecar dir at `/var/sting/pub`.
Unmarked envs (everything `env commit` writes) keep the snapshot-copy
semantics. Required runtime paths stay reachable: the alpine rootfs
carries busybox and the loader, `/sbin/sting-vmbroker` and
`/sbin/sting-sh` ride in as host paths, and system writes land in the
ephemeral tmpfs upper so the env tree stays immutable and shareable.
`st_rt_lookup` tracks the session's named agent
sandboxes; `st_rt_budget` reports the configured guest budget.
`/commit` follows env mode: `st_rt_is_env` (Go `Runtime.IsEnv`) reads
`sandbox.root != "host"` from the config, and a session env selected
via `st_rt_opts.env` (Go `rt.Options.Env`) makes `st_rt_agent`/
`st_rt_sandbox`/`st_rt_judge` LOAD it before CREATE so the workspace
runs env-mode with no project upload — a caller-set `env_id` always
wins, matching `envOpts`. A `/commit AGENT` with no explicit name
defaults to `store.DefaultRef` (`"default"`) — the wire's envRefName
rejects an empty env name and there is no session ref to resolve on
Darwin. Committing an env-mode sandbox snapshots its
merged view, which carries `.sting-rootfs`, so the new env keeps
rootfs kind; agent execs in env-mode sandboxes get the clean
`Environ` env (`TERM` + the guest `PATH`), never the host's.
`sting env run|shell` list the sandbox's project changes on stderr
after the command, like `oneShot` — a named env's baseline is the
env itself so the listing stays empty unless the run writes.

**Broker dispatch.** `cmd/vmbroker` accepts each connection, performs
the authenticated v2 hello (`Establish2` + `NewChannelSession2` +
`NewAdmissionServer2`), issues a `LeaseRegistry2` lease (one live lease
per binding, TTL, revoked on connection EOF) and runs the serialized
loop: registry grant → `Next` → `lease.Admitted` → accepted reply →
dispatch → completed reply → `lease.Settled`. Exec goes through
`execDispatch` → `NewChannelData2` → `runExec`: `sb.Spawn` with the real
`proc.Spec{Argv, Dir, Env, Files:[stdin,stdout,stderr]}`, grant stdin
credit once, re-grant it as bytes drain into the child (the ledger's
`ended` flag gates re-grant after peer EOF), pump credited outbound
frames, drain inbound stdin every
iteration (interactive input reaches a running child), publish END only
after a lane's backlog is sent, then complete through `ReplyServer2` on
the settled data owner — the reply's outcome/termination/exit_code come
from the reaped guest process. The guest's internal `opExit` frame
carries the raw `wait4` status word rather than the shell-collapsed
`128+signal` code — which cannot tell `exit 137` from `kill -9` — so
`Exited` keeps exit codes up to 255 and `Signaled` carries the real
Linux signal number. A dispatch failure before the reply owner exists
still owes the peer an outcome: the broker first writes the spawn error
onto the exec's stderr lane (a real exec failure reports its cause —
`proc: <name>: not found in PATH` — instead of a bare 127), then a
`ReplyCompleted`-phase `ReplyFailed` goes out via `SendOutcome` on the
unsettled data owner or session before it is fenced, and a wire error
during the run SIGKILLs the child rather than deadlocking `p.Wait` on a
pipe this loop serves.
Create/destroy/diff go through
`controlDispatch`: `sandbox.New(lower, sandbox.Options{NoNet})` over the
target's `ws-<target>` workspace (re-create on a live target is
idempotent), `closeTarget`, or `sb.Diff()` + the JSON sidecar. Sandboxes
persist in the shared `Store` for the target's lease across serialized
connections.

**Wire protocol.** `st_vmtls` pins TLS 1.3 only (min = max version),
mutual authentication, the peer certificate pinned by SHA-256 digest
*and* `X509_check_host` on the expected name, ALPN `sting-vmwire/2`, no
tickets/resumption/renegotiation/compression, a 5 s handshake deadline,
`SO_NOSIGPIPE` on Darwin and a post-fork `RAND_poll` re-seed. Frames are
32-byte `STVM` headers (kind, length, channel, request, strictly
increasing per-direction sequence) with kinds
HELLO/REQUEST/REPLY/DATA/END/CANCEL/ERROR plus the v2-only CREDIT
(8-byte grant), DRAINED and SIGNAL; DATA payloads cap at `ST_VMWIRE_MAX_DATA`
(64 KiB), whole payloads at 1 MiB. Above framing sit the typed layers,
mirrored byte-exact between C and Go: `vmhello2` contract + channel
budget negotiation, `vmchannels2` sessions, `vmadmission2` exchanges
(admit → accepted → completed), `vmwindows`/`vmdata2` credit windows
(≤ 64 channels, ≤ 1 MiB per channel, ≤ 16 MiB aggregate), `vmrequest`/
`vmreply` typed payloads (ops create=1, exec=2, destroy=3, diff=4; the
create body carries `Flags` at bytes [84:88]) and `vmreply2`
completion-reply send (Go `ReplyServer2`). A terminal `Reply` frame
that reaches channel 0 while a data owner still drains its lanes is
not a lane violation: both clients stash it (Go `pendv`, C the
`st_vmchannels2` stash) so the pump stops waiting on lanes that will
never settle and the reply exchange consumes the owed outcome — a
failed exec surfaces as `ReplyFailed` with its real message instead of
an `invalid channel receive window` fence. The stash outlives the data
owner itself: a lane-maintenance send that races the peer's post-reply
close fences the owner with the reply already buffered (or captures it
in a final pre-fence drain), so `WaitReply` still consumes the owed
outcome — which both frontends report as exit 127, the can't-execute
convention, with the broker's stderr-lane diagnostic above it. Lane
maintenance sends (credit re-grants, drained acks) therefore only run
on an idle poll beat, never immediately after a delivered frame.
SIGNAL is the exec's in-band interrupt: a channel-0 frame whose single
payload byte is a Linux guest signal number, consuming one sequence
like lane traffic. The client's `SendSignal` (Go `ExecData.SendSignal`,
C `st_vmexec_signal`) writes it mid-exec — a separate conn's operation
would serialize behind the running exec — the broker's wire loop reads
it as a control event and calls `p.Signal`, and because exec spawns
carry `proc.Spec.Setpgid` (a `flagSetpgid` bit through the guest's
spawn wire) the signal reaches the child's whole process group like a
host foreground ^C. Frontends forward SIGINT/SIGQUIT: Go `oneShot`
notifies a forwarder into `remoteProcess.Signal` (translating the
divergent Darwin numbers); C installs `guest_sig_*` watch/restore and
polls the flag inside the 20 ms `st_vmexec_poll` beat, restoring the
caller's disposition and re-raising on unwind so the signal still
applies locally. The exec then completes normally — the reply carries
`Signaled` with the real guest signal, mapped to `128+signal` on both
frontends (verified live: ^C on `sleep`/`sh -c` children and `env run`
returns 130, ^\ returns 131).
The specs live in `spec/vm-*.md` with shared Go↔C test vectors.

**Sandbox networking.** `no_net` maps to `sandbox.Options.NoNet` — a
private `CLONE_NEWNET` namespace with loopback down, fully isolated.
With `no_net=false` the create body's `ShareNetns` flag
(`CreateRequest.Flags` bit 0) keeps the sandbox in the broker's netns,
where `startLoopbackForward` (`cmd/vmbroker/main.go`) has installed
`iptables -t nat -A OUTPUT -p tcp -d 127.0.0.0/8 --dport 32768:65535 -j
REDIRECT --to-port 40001`: the listener on `127.0.0.1:40001` recovers
the original destination port via `SO_ORIGINAL_DST` and relays to
`192.168.5.2:<port>` — the Lima usernet gateway, which lands on host
loopback. A networked guest sandbox's `connect(127.0.0.1:<ephemeral>)`
therefore reaches a TCP listener on the host's loopback — this is loopback
forwarding only, not general network access. On the no-NIC VZ production
guest the equivalent reach runs over vsock instead: vzlaunch's
`NetForwardListener` on port 1026 accepts the guest's `host:port`-tagged
connections, resolves DNS host-side and dials the real target — so a
net-enabled sandbox gets genuine internet egress through the broker's
CONNECT proxy, not just host loopback. The Go Spawn path
exports `STING_NET=1` (and `STING_NET_HOST` when set) into the guest
child's environment so `sting-sh` runs the loopback proxy: an unset
`STING_NET_HOST` dials the host over vsock :1026, while a gateway address
(such as Lima's usernet 192.168.5.2) is dialed directly.

**Verified.** `make -C impl/c test-platform-tls` (mutual-TLS fixtures
plus the missing-library negative), `test-platform-vmwire2` (shared
frame/credit vectors + Go↔C differential) and `test-platform-vmadmit`
(channel admission + session2 interop) pass natively; the full Go↔C
interop matrix above stands. `net_probe` end-to-end: a net-enabled
guest sandbox reaches a host HTTP listener through the injected
`http_proxy` and busybox `wget`, while a `no_net` sandbox cannot.
`tests/test_agent.c` drives the whole agent loop — bash tool through
`sting-sh`, file tools, transcript, judge and verifier — against the
real guest backend, including `net_probe(true)` isolated and
`net_probe(false)` reaching the host listener and the "NO network"
agent notice. The suite runs under `make test` on Darwin and skips
cleanly when no guest socket is present; against the live VZ guest it
passes in full (the serialized per-op session reconnects are stable:
teardown emits `close_notify`, guest-originated loopback conns
propagate half-close both ways, and the shell pump child closes every
inherited fd it does not own).

### Portable Go configuration

`cd impl/go && go test -race ./config ./env/alpine/recipe` now works natively.
Configuration no longer imports the Linux installer/sandbox/cgroup dependency
graph merely to validate a package or repository. The installer and config share
the extracted original parser; this is not a smaller Darwin-only substitute.
Native kernel machine detection uses x/sys Uname, checked against real
`uname -m`; host metadata does not establish the selected guest architecture.
All 43 shared cases pass through the config library with exact JSON and
diagnostics. The full CLI vector harness remains required on Linux; these are
not complete native CLI binaries. Twenty race rounds pass on each ARM64
platform, with native CGO-disabled checks and Linux database-parser comparisons.

The original version tests moved with their implementation. Native verification
also supplied `STING_APK_VERSION_DATA` from the checked apk-tools v3.0.8 commit
`44dcdfc255c26a4e19a4a27f66a54169cce5ca72`; an explicit missing reference is an
error, not a skip. Native CI fetches that pin. Full guest `make check` passes
after extraction, including complete Linux binaries, real sandbox/cgroups,
auth proof, config/TOML suites, TLS interoperability and Go/C parity. The
historical Alpine musl re-fetch still explicitly skips. Native sandbox/cgroup
integration remains unfinished; self-process benchmark memory is covered below.
The extraction also unblocks native race-enabled `go test ./llm ./bench` local
provider/stream/usage fixtures. These make no paid provider calls. Config/recipe additionally cross-compile for
Darwin amd64 and Linux amd64/arm64; those targets were not executed here.

### Kernel process-memory measurements

Go/C sampling now uses Darwin `proc_pidinfo(PROC_PIDTASKINFO)` current resident
bytes and `getrusage(RUSAGE_SELF)` peak resident bytes, divided by 1024. Linux
retains `/proc/self/status` VmRSS/VmHWM, already in KiB. Legacy `kB` metric names
remain, with `memory_unit_bytes=1024`, explicit kernel sources and process-only
scope in JSON conditions. Darwin uses resident/ru_maxrss labels, not VmRSS/VmHWM.
Peak includes the highest sampled current RSS in case kernel peak counters lag.
These are not `phys_footprint`, VM/helper/deployment memory, resource limits or
an assurance that macOS cannot swap pages.

Reproduce with `cd impl/go && go test -race ./bench` (all eight real benchmark
workloads) and `make -C impl/c test-platform-memory test-platform-memory-sanitize`
from the root. Native Go CGO-disabled tests also pass. Actual touched 64-MiB
allocations prove RSS growth rather than virtual reservation. Twenty Go race
rounds of memory tests pass per platform. C real/fault cases pass 100 ordinary
and 20 sanitizer rounds per platform; the focused fixture calls production
sampling/JSON emission with other workloads dead-stripped, not stubbed. It is
not a full native C binary. SDK size/offset/flavor checks and independent raw
current/peak comparisons verify Darwin units; a bytes-as-KiB mutation fails.
Go's native sampler uses the Darwin PROC_INFO syscall with exact-size validation,
without CGO or shelling out. Go benchmark cross-compiles for Darwin amd64 and
Linux amd64/arm64; C SDK syntax checks also pass for Darwin amd64.

Full guest `make check` passes after this sampler change: complete Linux builds,
actual Go benchmark workloads, C memory/JSON/fault gates, real sandbox/cgroups,
complete auth proof, config/TOML suites, TLS interoperability and Go/C parity.
The historical Alpine musl re-fetch still explicitly skips. Native strict
checkptr memory tests pass too. Full native CLI and deployment/backend
acceptance are still unfinished.

C benchmark metadata now fails before output on uname failure or unavailable/
zero CPU counts. Its actual-source fixture poisons or leaves uname storage
untouched and verifies no reads/partial conditions escape; all four failures
return 1 with a diagnostic and empty stdout. Positive output checks CPU/OS
metadata too. Both platforms pass ordinary/ASan/UBSan and 100 ordinary/20
sanitizer repetitions; independent check-removal mutations are rejected. The
complete guest regression run for this follow-up passes, including auth proof,
real sandbox/cgroups and Go/C parity (historical Alpine re-fetch still skips).

The auth/LLM dependencies identified by the earlier failed native C benchmark
build are now ported and exercised below. `make -C impl/c test-platform-bench
test-platform-bench-sanitize` runs all eight production measurements natively on
macOS ARM64, including actual classifier/parser/actor and local streaming-model
workloads. It links real production auth/model code, not substitutes, through a
focused benchmark entry point; it is not a complete installed Sting application.
The checker verifies full workload sizes and real RSS/peak source/unit/self-only
scope. Linux ordinary and sanitizer workloads and the full guest regression
pass. The Linux sanitizer parser workload exceeded the initial 120-second
harness budget; temporary instrumentation confirmed forward progress, and the
full unchanged workload passes with a bounded 600-second budget, without
reducing the workload, sanitizer instrumentation or default quarantine.

### C auth-helper launcher

`make -C impl/c test-platform-auth-helper test-platform-auth-helper-sanitize`
now exercises the actual launcher and unchanged packaged helper on both ARM64
platforms. Executable discovery, CLOEXEC pipes and OS randomness use the shared
native primitives. Secret buffers in this module use volatile-byte wiping;
the primitive also passes an optimized LTO build. Darwin's close-by-default
spawn policy explicitly preserves stdio while fencing the non-atomic pipe flag
setup window. Tests hold an unflagged pipe open to prove it cannot leak.

Coverage includes child-only environment replacement, process groups, signal
defaults/masks, 32 launches across eight threads, eight closed-stdio combinations,
JSON/nonzero/signal failures, syscall faults and exact descriptor cleanup. Tests
use a fresh exec baseline for sanitizer-owned startup descriptors. Real provider
inventory agrees through capture, exec and sibling discovery from staged paths
with spaces and spoofed argv/PATH/cwd. Staged helper/addon hashes match schema-2
provenance. The test environment is allowlisted with private HOME/XDG state;
host credentials and paid inference are not used.

Five ordinary/three sanitizer full repetitions pass per platform. Native
`test-platform-auth-helper-thread` passes under ThreadSanitizer; independent
descriptor-fence/wipe mutations fail. Full guest `make check` passes with the
new mandatory launcher gate, complete Linux applications, auth proof, real
sandbox/cgroups, all TOML cases and parity. Native CI requires these focused
tests but has not been run remotely. Callers must serialize environment mutation
with launches. This is launcher/package evidence, not complete native C
bridge/resolver/gateway lifecycle or full installed frontend acceptance.

### Persistent C credential resolver

`make -C impl/c test-platform-auth-resolver test-platform-auth-resolver-sanitize`
tests the actual adapter and real executable peers on macOS/Linux ARM64. Darwin
sets F_SETNOSIGPIPE on its owned write description: XNU's pipe SIGPIPE is
process-directed, so blocking it on one thread alone would leave other threads
exposed. Caller masks/dispositions/preexisting pending signals remain untouched.
Linux retains its generated-signal thread-mask fence. Secret buffers use the
portable wipe primitive. C now restarts at the real uint32 correlation-ID limit,
not the larger JS-safe range that the packaged resolve-server rejects.

Tests cover reuse, 32 requests across eight threads, environment restart, fork
ownership, bounds and malformed replies, descriptor setup failures, forced real
EPIPE after readiness, default/custom/ignored/pending SIGPIPE cases and active
thread cancellation with restored mask/mutex/descriptor ownership. Deadline
cleanup is tested with a shortened clock, not a claimed 120-second wall-time
experiment. The real packaged helper accepts the final uint32 ID, restarts, then
observes a synthetic API-key import and logout in the same running helper. HOME
and XDG state are private/allowlisted; no host credentials or paid calls are used.

Five ordinary/three sanitizer complete repetitions pass per platform. Native
`test-platform-auth-resolver-thread` passes under ThreadSanitizer; strict native
and Darwin amd64 syntax checks pass. Removing SIGPIPE protection or restoring
the old ID maximum fails the regression fixture. Full guest `make check` passes
with the mandatory resolver gate, complete Linux builds, real sandbox/cgroups,
auth proof, TOML cases, TLS interoperability and parity. Historical Alpine
re-fetch still skips. Remote native CI has not been run.

Queued calls now use a portable trylock/10-ms sleep gate: cancellation is
disabled only across acquisition and active cleanup registration, not while
waiting. Queue expiry/cancellation cannot close the active owner's helper or
release its mutex. One monotonic 120-second budget covers both queue and
exchange. Actual stalled-owner regressions verify queued cancellation returns
before active cancellation, queued expiry preserves the running peer and its
descriptors, and masks/cancellation-enable state are preserved. A synthetic
119-second queue wait leaves at most one second for I/O; a read-only mutation
that resets the exchange budget is rejected. Ordinary/sanitizer suites and
five/three repetitions pass on each platform; native ThreadSanitizer passes.
The full guest regression for this follow-up passes. Complete native
frontend, bridge/gateway, deployment/backend acceptance remains unfinished.

### Native C model adapters and LLM CLI

`make -C impl/c test-platform-llm test-platform-llm-sanitize` runs the existing
full real Anthropic/OpenAI/Codex adapter suite and local proxy fixtures, plus the
actual production LLM CLI with local HTTP peers. Secret wiping now uses the
portable primitive. Proxy sockets/accept/randomness use shared native helpers.
The CLI owns portable INT/TERM/HUP notifications before model workers start;
there is no static handler/write-fd or Linux-only signal pipe. Source/watch/
exclusive-owner failures report an error and restore ownership correctly.
Darwin `--rss` uses actual resident/peak KiB with source/self-only scope labels.

Ordinary/ASan/UBSan suites pass on both ARM64 platforms. CLI fixtures verify two
calls in the same process, authenticated local SSE, custom/ignored dispositions,
preblocked INT/unrelated mask bits, source/watch/EBUSY/invalid-model failures,
INT/TERM/HUP active cancellation, peer socket closure and exact fd/mask/action
cleanup. Five ordinary/three sanitizer repetitions pass per platform; native
ThreadSanitizer passes. Removing signal-owner release fails the fixture. Full
guest `make check` passes with model/CLI and ordinary full benchmark gates,
complete Go/C builds, real sandbox/cgroups, auth proof, TLS interoperability and
parity. Historical Alpine re-fetch still skips; remote CI is unexecuted.

The CLI now uses the actual bounded loop-driven stdout writer. Successful
completion waits for the queue to drain; cancellation makes one bounded final
flush and discards residual backlog. Queue cap is 1 MiB, write bursts are at
most 64 KiB/16 syscalls, and five seconds without progress fails explicitly.
Errors cancel the model transport and force a failure status. Opt-in pipe
protection saves/sets/restores Darwin's owned-description F_SETNOSIGPIPE bit;
Linux fences its per-write generated SIGPIPE with restored thread mask and
cancellation state. Default/custom/ignored actions and preexisting pending
SIGPIPE remain caller-owned; the default terminal writer policy is unchanged.

Actual CLI tests verify a 256-KiB ordered burst, successful deferred drain,
INT/TERM/HUP cancellation with >=128 KiB observed pending stdout (under three
seconds), a real measured five-second stall failure, queue overflow/upstream
closure and all four closed-pipe disposition/pending cases. Exact fd/mask/
action/status-flag cleanup passes, including Darwin NOSIGPIPE restoration.
Shared writer tests cover drain transitions, idempotent protection and Darwin
setup/Linux pending-inspection failures (11 real/fault output groups). Ordinary/
ASan/UBSan plus five/three full CLI repetitions pass per platform; native TSan
passes. Missing-protection and premature-stop mutations fail independently.
The full guest regression for these output changes passes, including the final
single-flush cancellation refinement.

These are unpaid local fixtures, not paid inference or complete native
application/backend/installed-auth acceptance. Stalled stderr and blocking
regular-filesystem I/O are not covered by the stdout pipe responsiveness claim.

### Native C public host-auth bridge

`make -C impl/c test-platform-auth-bridge test-platform-auth-bridge-sanitize`
runs actual public API/source tests on macOS/Linux ARM64. Pipes/sockets/randomness
and wiping use native shared primitives. Per-invocation signal ownership replaces
global signal flags/handlers, including HUP cancellation and WINCH. DNS/connect/
TLS/WebSocket upgrade share five seconds; terminal sends have a five-second cap.
Protected loop-driven stdout preserves output-before-exit, bounds pending writes
and expires after five seconds without progress. Raw mode uses existing default-
fatal guards, is acquired before host start, and is restored without writing
screen escapes. Other raw/signal owners are rejected, never stolen.

This is a single-threaded CLI API, before worker creation. DNS uses a private
native child (no shell/helper), with reset child masks/actions and explicit
kill/wait cleanup on cancellation/expiry. SIGCHLD must be default and waitable;
ignored/custom/NOCLDWAIT policies are rejected before fork to prevent PID reuse
hazards. No competing child reaper may consume that PID while the call owns it.

Tests cover public argument/frame bounds, local WSS success with a private
process-only test CA (no host trust changes), untrusted/hostname rejection before
application bytes, real PTY input/resize/ping/pong/output, a 256-KiB output file,
setup failures/ownership conflicts, DNS/upgrade/stalled-output cancellation,
real five-second DNS/upgrade/output deadlines, default/custom/ignored/pending
SIGPIPE preservation and default SIGQUIT restoring raw mode before fatal exit.
Exact fd/status-flag/NOSIGPIPE/mask/action/termios cleanup and DNS child reaping
are checked. Three ordinary/two sanitizer repetitions pass per platform; native
ThreadSanitizer passes. Removing raw restoration or signal-source release fails
independently. The file-output case found a shared writer bug: fairness-budget
exhaustion now schedules timer continuation rather than invalid epoll readiness
on regular files. Restoring that bug is mutation-rejected on Linux.

Full guest `make check` passes for the bridge/regular-file changes, including
both complete builds/suites, real sandbox/cgroups, full auth proof, 712 TOML
cases, race-enabled TLS interoperability and parity. Historical Alpine re-fetch
still explicitly skips. Final preflight failures are checked to make no TCP
connection; strict native/Darwin amd64 syntax checks pass. No background check
remains. Native CI and C test/conformance require these gates; remote CI has not run. These are
private unpaid fixtures, not installed frontend/gateway/full VM acceptance or
a claim that blocking filesystem/stderr I/O has a hard deadline.

### Typed VM requests (development log)

`make -C impl/c test-platform-vmrequest test-platform-vmrequest-sanitize` tests
the real Go/C create/exec/destroy/diff payload codecs and exact local grant
checks (`spec/vm-requests.md`). Request headers reject semantic oversize before
payload allocation/read. The common payload binds session/incarnation/target;
creation additionally binds exact negotiated resources and project/environment
identifiers, and diff binds the exact locally granted baseline. Default or
mismatched grants and unknown operations fail. Lease expiry/currentness must
still be enforced by the future owner. Guest host-Apply is not an opcode.

Exec validates distinct pipe/PTY channels and geometry, canonical guest-relative
cwd, bounded argv/environment counts and lengths, unique sorted environment
keys, no NUL and a 128-KiB body cap. Linux byte strings/empty non-first arguments
are preserved. C decoding allocates nothing and returns immutable borrowed
views, which must be copied before a framing decoder is fed again. Go decoded
strings own their bytes. Error output remains private and C outputs/buffers are
untouched on failure. Cwd syntax checks do not allocate component arrays, even
on a malicious all-slashes path; no filesystem confinement is implied by syntax.

Final 64 fixed shared vectors, exact field/encoding checks, all-byte truncation,
C bit mutations, boundary/policy/ownership tests and actual Go↔C differential
checks pass on macOS/Linux ARM64 under Go race and C ASan/UBSan. Twenty request
race rounds with the real sanitizer C peer pass per platform; native pure-Go,
vet/style and strict native/Darwin amd64 syntax checks pass. Fuzzing passes on
both platforms (three 10-second runs each). Independently removing the target
grant check or accepting duplicate env keys fails both Go and C regressions.
Final full guest `make check` passes with all 64 vectors, allocation-free cwd
validation, the new module and mandatory request gate, complete Go/C builds/
suites, real sandbox/cgroups, auth proof, TLS interoperability and parity.
Historical Alpine re-fetch still explicitly skips. No background check remains.
Native CI requires the matrix; remote CI remains unexecuted.

This is a bounded schema/local-policy layer, not trusted bootstrap, enforcement
attestation, readiness, replay/channel ownership, target/content lease management
or authorized execution. No endpoint/host Apply/production VM is enabled. Real
post-ready dispatch and reply/credit/cancellation/resource cleanup remain open.

Go now has an optional owning request-only receive phase (`NewRequestReceiver`),
consuming a server stream minted by `Establish` exactly once. It preserves the
continuous decoder, requires an explicit expiring trusted expected-target grant,
rejects replay/nonincreasing IDs and returns independently owned decoded strings.
Each call is bounded by grant expiry, caller context and a five-second cap;
cancellation/error closes raw transport terminally. Success clears read deadlines
and joins/disarms cancellation before handoff. Aliases must be relinquished and
methods serialized. No endpoint, dispatcher, reply/channel manager or idle/dynamic
lease revocation is enabled. The matching C receive owner is described below.

Real Go TLS/hello plus codec-generated C→Go fragmented/coalesced/replay tests pass
20 race rounds per platform using the actual C sanitizer peer. Full transport
suites pass on macOS/Linux ARM64 under Go race and C ASan/UBSan, including the
actual five-second receive cap. Transfer/ownership, exact deadline removal and
injected deadline setup/handoff failures pass; independent replay/policy/expiry
mutations fail. The new C→Go fixture passes native C TSan too. Full guest
`make check` passes with this phase and cross-language fixture; final added
deadline-fault tests also pass focused race rounds. Go vet/style and test-package
cross-compilation pass (Darwin amd64, Linux amd64/arm64; not execution evidence).

C now has the matching optional request-only loop owner (`sting/vmreceive.h`).
It consumes a real server ready stream using private provenance, preserves the
continuous decoder and monotonic request-ID state, and requires an explicit
expected-target grant with absolute monotonic expiry. Real watches/timers enforce
the earliest of caller deadline, grant expiry and five seconds. Headers are
checked before payload allocation/read; no subsequent frame is consumed ahead.
Success returns one independently owned bounded payload with immutable decoded
views. Completion detaches watches/timer first, permitting immediate next receive
or free from the callback. All errors close/finally free the receive owner;
cancel is silent and idempotent while the pending handle is live. Do not reuse
transferred/freed C pointers or retain payload views after their owning result.

Go→C tests run the real owning TLS/hello and receive code, not a dispatcher stub.
Native ordinary/ASan/UBSan and Linux sanitizer interoperability suites pass:
byte fragmentation/coalescing, maximum 128-KiB exec body, owned-view lifetime,
callback-safe next receive/free, replay and framing errors, invalid/expired/
mismatched grants, caller deadline, real five-second cap, partial-payload
cancellation/truncation, detached timer and descriptor reuse. Injected first-
watch/rewatch failures pass with the actual production receive source. Twenty
race rounds of fast rejection/max-body and watch-fault cases pass per platform;
the complete C receive matrix passes native TSan too. Independent mutations
bypassing replay, trusted policy, expiry or copied-stream rejection fail.
Strict native/Darwin-amd64 C syntax and Go vet/style checks pass. Full guest
`make check` passes with the new module, mandatory receive/watch-fault
interoperability, complete builds/suites, auth proof, sandbox/cgroups and parity;
final expanded max-body/default-grant cases also pass focused sanitizer gates.
No background check remains. No broker endpoint or authorized dispatch is enabled.

Initial typed reply payloads are now available (`spec/vm-replies.md`): fixed
128-byte Go/C structures bind the exact local outstanding request ID, session,
incarnation, target and operation. Accepted carries no result/outcome; completed
replies distinguish success, rejection, failure and completed cancellation. Exec
success carries a separate Linux exit/signal result, not implicit judge success.
Diff advertises only an opaque manifest and counts within explicit local budgets;
it grants neither cache access nor host Apply. Unknown/reserved data, malformed
result combinations, default/mismatched expectations and wrong header sizes fail.
Decoded results own all fixed fields; C error outputs remain unchanged.

`make -C impl/c test-platform-vmreply test-platform-vmreply-sanitize` passes on
macOS/Linux ARM64 with 57 shared vectors, C bit mutations/truncation/poisoned
outputs and real Go↔C differential tests. Twenty race rounds per platform with
the actual sanitizer C peer pass; 10-second fuzzing passes (~770k native/~491k
Linux executions). Independent accepted-outcome/request-ID/budget mutations fail
in both implementations; strict native/Darwin-amd64 C and Go vet/style pass.
Full guest `make check` with the reply module and required gates passed. This is only a
reply schema/association layer: no sender, phase/replay owner, channel/credit
scheduling, resource-settled dispatcher or cancellation acknowledgement is enabled.

Go now has an optional serialized `ControlExchange` consuming a real client
ready stream exactly once. It validates a current expiring grant, assigns request
IDs, fully writes create/destroy/diff requests, and returns only a matching
completed reply after at most one accepted reply. Whole-call deadlines and
cancellation bound both writes and reads; success clears deadlines and disarms/
joins cancellation, while every error closes terminally. No ambiguous write is
retried and no queue/read-ahead is introduced. Exec is refused before writing
until channel/credit/drain ownership exists. A completed reply remains a claim;
nil Go error is not operation success, cleanup attestation or host Apply.

Repeated calls, accepted/completed ordering, duplicate/late/mismatched replies,
fragmentation/coalescing, semantic header rejection, sequence/ID exhaustion,
blocked-write/accepted-read cancellation, expiry, actual five-second cap, exact
deadline removal and injected setup/handoff failures pass under Go race. Real
Go-client→C-request-owner/reply-codec fixtures exercise create/destroy/diff,
repeat calls and budgets with synthetic results, not tool execution. Twenty fast
race rounds pass per platform with the actual C ASan/UBSan peer; the new fixture
also passes native C TSan. Full native transport race tests and full guest
`make check` pass; final incoming-sequence exhaustion/timing assertions pass
focused tests. The expiry mutation initially exposed a test timing blind spot
(same eventual error), which is now bounded and rejects the mutation. No
owning reply sender, channel manager, dispatcher or deployment
integration is enabled by this Go phase.

C now has the matching serialized client control owner (`sting/vmexchange.h`),
consuming a privately proven client ready stream and owning one actual loop-
driven request/reply call. It copies/encodes trusted input before returning,
commits IDs/sequences only after a full write, preserves continuous reply
sequencing, and returns an independently owned completed claim after at most one
accepted message. Real watches/timers bound writes/reads by grant expiry, caller
deadline and five seconds. Detach-before-callback permits immediate next calls,
free-from-callback and completed-handle cancellation without closing transferred
ownership. Failure/cancellation closes locally and never claims remote cleanup.
Exec remains rejected before writing; no server reply sender or dispatch enabled.

Native ordinary/ASan/UBSan and Linux sanitizer interoperability pass for real
C-client→Go-request-owner exchanges with synthetic create/destroy/diff results:
fragmentation/coalescing, repeated and retained-handle calls, copied/default/
expired/unsupported grants, phase/replay/association/budget/frame failures,
premature EOF, immediate/pending cancellation, actual five-second read/write
caps, actual saturated-socket write cancellation, removed-timer/fd reuse, and
owned input/results. A dedicated production-source fault peer checks first/
rewatch failures, real one-byte TLS writes, zero/over/error write progress and
final/exhausted request/outgoing/incoming counters. Twenty final fast-case and
fault race rounds pass per platform with actual C sanitizer peers; the complete
new C client matrix also passes native TSan. Independent phase/expiry/exec/
copied-stream mutations fail. Full native transport race and full guest
`make check` pass; final ownership/counter cases also pass focused sanitizer
rounds. Root ordinary/sanitizer/TSan gates include the new matrix; only the suite
watchdog grew to 120 seconds for the added real-time cases, not operation caps.
No background check remains. This is not native application/backend acceptance.

Go now has an optional owning `ControlServer` for one serialized control request
and its replies. It consumes a real server ready stream, retains private reply
association/budgets/original expiry, and forbids receiving another request until
a completed reply fully commits. It validates and writes bounded accepted/
completed replies with internal IDs/sequences, rejects duplicate/mismatched
replies, and fences exhausted counters. Exec is refused before handoff. Context,
original grant expiry and a five-second per-send cap bound writes; cancellation
closes raw I/O and success clears deadlines and joins/disarms callbacks.

The C client now uses this actual Go receive/send owner for successful synthetic
create/destroy/diff, repeat/retained-handle, direct-completion and rejection cases,
instead of fixture-only reply writes. Deliberately malformed C-client tests still
use raw scripted replies to exercise rejection. Native/Linux ARM64 race tests
cover phase misuse, exact association/budgets, immutable metadata after caller
mutation, blocked-write cancellation/deadline/expiry, real five-second send cap,
deadline setup/clear faults, exact deadline removal and counter exhaustion.
Twenty fast server-owner rounds pass per platform; positive real C sanitizer
interop rounds and native C TSan pass. Independent phase/association/expiry
mutations fail. Full native transport race suite and full guest `make check`
pass; final added counter/preflight cases also pass focused checks. No background
check remains. This proves transport ownership, not tool execution, sandbox
cleanup or remote processing acknowledgement. Channel/lifecycle/dispatcher
integration remains unfinished.

C now has the matching optional `st_vmrespond` server receive/reply owner
(`sting/vmrespond.h`, `src/vmrespond.c`). It delegates real request reception,
retains immutable association/budgets/original expiry, owns fixed 160-byte reply
writes and forbids another receive until completed full-write commit. It
rejects duplicate/mismatched replies, unsupported exec and exhausted counters;
accepted cannot consume the last outgoing sequence. Each receive/send is bounded
by caller deadline, original grant expiry and five seconds. Loop watches/timers
detach before callbacks; callbacks may free pending or immediately transfer the
server into the next operation. Completed handles cannot close transferred
ownership. Caller input is copied, and independent received results can outlive
transport teardown. Errors/cancellation close locally, without acknowledging
remote cancellation or proving sandbox cleanup.

Go-client success fixtures now use actual C receive/send ownership, including
create/destroy/diff, direct completion, rejection, repeated calls and retained
handles. Only deliberate fragmentation/protocol-error producers retain scripted
writes. Native/Linux ARM64 race plus C ASan/UBSan tests cover input poisoning,
association/budget/phase misuse, receive EOF/truncation/expiry/deadline/cancel,
send expiry/deadline/real five-second cap/cancel, detached timers and fd reuse.
Production-source fault shims verify initial/rewatch failure, actual one-byte TLS
writes, zero/over/error progress and final/exhausted request/incoming/outgoing
counters. Twenty fast server and fault rounds pass on both platforms; native
C TSan also passes the complete server matrix and wrong-role constructor case.
Independent accepted-phase/association/original-expiry/pending-receive mutations
fail; strict ARM64/x86-64 Darwin C syntax, Clang static analysis and Go vet/style
pass. Expanded Linux sanitizer interoperability passes. Root ordinary/sanitizer
gates require the responder fault peer; suite watchdogs are 150 seconds and the
combined TSan watchdog is 120 seconds, with operation caps unchanged. Actual
dispatch, current target/content leases, channels and resource cleanup are still
absent. These synthetic-result tests are not native application acceptance.
Final native ordinary interoperability, full transport Go-race with all C
sanitizer peers, combined native C TSan and expanded guest `make check` pass.
The guest exercised complete applications, real sandbox/cgroups, auth lifecycle
and parity; the historical unavailable Alpine re-fetch remains an explicit skip.

The next local primitive is bounded Go/C receive-credit accounting
(`spec/vm-channel-window.md`). A window grants no initial credit, distinguishes
one staged grant from full-write committed peer credit, reserves a whole data
frame before allocation/read and frees capacity only after actual delivery.
Peer EOF preserves buffered bytes and a crossing staged grant until they settle;
errors/abort fence reuse. Capacity is explicit and capped at 1 MiB, without byte
storage or peer-sized allocation. Native ordinary/ASan/UBSan and Go-race gates
pass 38 shared expected traces, 1000 randomized differential traces, valid-stream
conservation checks and twenty repeated rounds. Go fuzzing and independent Go/C
negative controls pass. This changes no v1 frame kinds and enables no transport
or exec. Channel authority, owned buffers and transport integration are not
established by these model tests.

Linux source-tree receive-window ordinary/sanitizer differential gates, twenty
repeated race rounds and fuzzing also pass. Matching Go/C sender accounting now
reserves byte credit until full-write commit, stages EOF only after data commits,
and reports local EOF-written evidence only. It validates bounded grants crossing
EOF without allowing more data. Native/Linux sanitizer/race gates pass 34 shared
sender traces, randomized differential/conservation checks and twenty combined
rounds; sender fuzzing and independent Go/C pending-capacity/EOF/reservation
negative controls pass. Neither model stores bytes or enforces aggregate limits.
Channel authority, session-wide admission, scheduling and live v2/channel
transport ownership remain outstanding; exec remains refused.
The full native transport Go-race suite with all C sanitizer/differential peers
also passes with both window models. Native and Linux CI gates now require the
window checks, but remote CI has not been run. The first full guest window check
exposed a Python auth-bridge fixture teardown race: listener close could beat a
not-yet-scheduled accept thread after a fast client failure. Teardown now joins
the bounded peer before closing the listener; a deferred-accept case exercises
that ordering deterministically. Native/Linux full ordinary/sanitizer bridge
gates and thirty extra deferred-accept sanitizer rounds pass; restoring early
listener close fails with EBADF on both platforms. Native C TSan bridge tests
also pass. The full guest retry passes with the window models linked into the
complete C application, required differential gates, real sandbox/cgroups,
complete auth lifecycle and parity. Historical unavailable Alpine re-fetch still
explicitly skips; remote CI remains unexecuted.

Optional Go/C owning per-request channel plans now copy immutable exact
session/incarnation/target/request association and unique ID/direction/capacity
metadata (`spec/vm-channel-plans.md`). They own hidden receive/send counters,
reserve summed capacity for the whole plan lifetime, and reject unknown IDs,
wrong directions, malformed actions or window violations terminally across all
lanes. Each plan has explicit 1..64 channels, each <=1 MiB, and an explicit
aggregate budget <=16 MiB; this is not session-wide admission across requests.
No byte buffer, transport, lease authority or wire extension is enabled.
Native/Linux ordinary/sanitizer/race gates pass 43 shared traces, randomized
differential tests, all-lane matrices for sizes 1..64 and twenty repeated rounds.
Plan fuzzing, independent aggregate/association/fencing/duplicate-ID mutations,
strict C syntax/static analysis and Go vet/style pass. Local EOF evidence cannot
authorize ID reuse or establish remote settlement/cleanup. Full native transport
race and complete guest checks with the plan module pass, including complete C
applications, mandatory differential gates, real sandbox/cgroups, auth and parity.

Separate local v2 header/credit codecs and bounded decoders now exist
(`spec/vm-wire2.md`). V1 APIs reject v2 headers/kinds, and v2 rejects v1; no
connection owner auto-detects or upgrades. C decoders latch their explicitly
selected API version on first feed, even with no bytes, and terminally reject
entry-point switching before consumption/allocation. V2 pins credit=8 with an
eight-byte positive <=1 MiB payload and drained=9 with no payload. Pure exact
request/channel/limit checks do not accumulate credit or establish authority.
No v2 hello/endpoint, live channel drain state or exec is enabled. Optional v2
TLS-authentication helpers are described below.

Native/Linux ordinary/sanitizer/race v1/v2 checks pass shared v2 header/credit
vectors, exhaustive truncation/bit-mutation cross-language cases, explicit
version isolation, fragmentation/coalescing, terminal EOF/sequence handling,
association/budgets and poisoned C outputs. Twenty repeated rounds per platform,
fuzzing, independent negative controls, strict C/static analysis and Go vet/style
pass. CI requires separate v2 gates, but remote CI has not run. Combined native
C TSan, coherent full native transport race and initial complete guest framing
checks pass after the shared framing-engine refactor. Audit added an explicit
decoder-version-1 requirement to C's private ready-stream ownership claim;
real client/server fixtures reject zero/v2/unknown caller-mutated latches without
consuming the stream. Twenty focused native/Linux sanitizer/race rounds and native
C TSan pass, and removing that provenance check makes both real constructor
matrices fail. Final complete guest checks and combined native C TSan pass with
the provenance change.

Local Go/C window and plan models now also enforce drain-acknowledgement phases:
receive acknowledgements may stage only after EOF, delivery and pending credit
settlement, then require a separate full-write commit; send acknowledgements
require a fully written EOF, reject duplicates, and fence later credit. Whole-plan
ChannelsSettled is distinct from byte-only local EOF and combines local receive
acknowledgement writes with validated send peer claims. It proves no independent
peer honesty, operation/resource completion, lease authority or ID reuse.
Native/Linux ordinary/sanitizer/race checks pass 50/47/58 receiver/sender/plan
traces, randomized differential tests, all-lane matrices, twenty repeated rounds,
updated fuzzing and independent negative controls. Strict C/static analysis and
Go vet/style pass. One async native check mixed an old compiled trace parser with
newly edited vectors and failed; the stable foreground full transport Go-race
rerun passes (144.872 s). Keep source/vector generations fixed during checks.
The final guest full checks pass with these drain models and readiness provenance.
V2 hello agreement, transport-bound byte/drain ownership, session admission,
real dispatch/resources and production deployment remain open.

Optional Go `AuthenticatedTLS2`, C `st_vmtls2_new` and owning loop
`st_vmtls2_start` explicitly pin only ALPN `sting-vmwire/2`, with the same strict
TLS-1.3-only mutual identity/pin/name/PEM checks, no resumption, socket ownership,
five-second cap and cancellation as v1. Existing APIs remain v1-only, without
fallback. C's immutable protocol getter returns 1/2 only after authentication;
v1 hello setup rejects and closes v2 TLS before application I/O. V2 readiness,
capability/channel-budget agreement and operation dispatch are not enabled.

Native/Linux real Go↔C sanitizer/race tests pass both roles and low-level/loop
v2 framing, cross-version refusal, identity/configuration failure, missing/foreign
ALPN, TLS 1.2, missing peer certificates and v1 hello refusal. Permissive standard
TLS fixture peers isolate C's own post-handshake ALPN rejection. Actual caps,
cancellation, retained ownership, removed timers/fd reuse, SIGPIPE and pre-auth
checks pass; twenty fast rounds pass per platform. Independent factory/ALPN/
v1-adoption mutations fail. Strict ARM64/x86-64 C/static analysis and Go vet/style
pass. Final native full transport race (176.171 s), ordinary interop (137.197 s)
and combined C TSan (122.301 s) pass. Final complete guest `make check` passes
with the v2 helpers linked into complete C applications, latest negative cases,
all suites, real sandbox/cgroups, auth lifecycle, mandatory interop (137.219 s)
and parity; expanded Linux sanitizer interop passes (145.215 s). Suite watchdogs
are now 180 s ordinary/sanitizer and 150 s combined TSan, with five-second
operation caps unchanged. Historical unavailable Alpine re-fetch still explicitly
skips, and remote CI remains unexecuted. No background check remains.

Local Go/C v2 hello codecs and serialized negotiators now agree exact sandbox
capability/resource and channel-window budgets (`spec/vm-hello2.md`). Schema 2 is
exactly 160 bytes, with strict nonce/binding/reserved rules and explicit consistent
per-channel/aggregate/count limits. The server accepts only supported requirements
and echoes them exactly; confirmation and full-write commits govern model readiness.
Default/unsupported/changed profiles and phase/replay/abort misuse fail terminally.
Metadata is copied and returned by value. No v2 owning readiness driver, OS nonce
generation, session admission, channel transport, enforcement or exec is enabled.

Native/Linux ordinary/sanitizer/race checks pass 49 shared vectors, exhaustive
truncation/bit-mutation C↔Go differential cases, real production C↔Go v2-framed
pipe transcripts in both roles, budget/phase/ownership/poisoned-output cases and
twenty repeated rounds. Codec/transcript fuzzing, six independent Go/C negative
controls, strict C/static analysis and Go vet/style pass. Full native transport
race with all C sanitizer/differential peers passes (211.013 s). The first
concurrent guest full run reached the 600-second outer harness limit; after a
targeted leftover-process check, an isolated source-stable retry with a 900-second
whole-suite allowance passes. Individual protocol caps remain unchanged. The
complete guest C application includes vmhello2, mandatory gates, complete suites,
real sandbox/cgroups, auth proof and parity; the historical Alpine re-fetch skip
remains. CI requires hello2 gates but has not run remotely. No background checks
remain. Pipe/model evidence is not a deployed v2 readiness or resource guarantee.

The final C hello2 constructor audit also covers binding/nonce inputs aliased
inside the destination model: snapshot all inputs before clearing it. A mutation
that clears first fails the regression. After this fix, native/Linux ordinary and
sanitizer hello2 gates, strict C/static analysis and Go vet pass. The full native
transport race passes again (173.824 s), and final guest `make check` passes again
(mandatory transport interop 135.545 s), including complete suites, auth proof,
real sandbox/cgroups and parity. The earlier 211.013/135.610-second full checks
precede this last fix. The historical Alpine skip and absent v2 owning readiness,
admission, dispatch and production isolation remain unchanged.

Go `Establish2` now owns v2 TLS/hello readiness I/O (`spec/vm-hello2.md`): fresh
OS-random nonces, explicitly pinned TLS2, independent bounded hello I/O, early
header policy, full-write commits, joined/disarmed cancellation, removed deadlines
and private one-use continuous-decoder transfer. V1 is unchanged. This is not a
current lease, VM enforcement, admission, endpoint or exec implementation.
The C v2 readiness owner and cross-language readiness lifecycle remain pending.

Native/Linux readiness race tests pass real TLS both-role/fresh-nonce/v1-refusal,
one-byte fragmentation and hello/application coalescing, continuous counters,
actual five-second cap/caller deadline, blocked I/O cancellation, callback join,
write/deadline faults and one-use/mutated/reset/advanced provenance checks. Ten
repeated rounds pass per platform; six independent Go negative controls fail as
expected. Ordinary/sanitizer-peer hello2 gates include these tests, Go vet/style
pass, and the full native transport race passes (179.267 s). The final guest
`make check` passes (mandatory transport interop 135.527 s), including complete
suites, auth proof, real sandbox/cgroups and parity. Historical Alpine re-fetch
remains skipped; remote CI is unexecuted. No background checks remain. The full
Go/C readiness gate stays open pending the C owner and additional real TLS fault/
stall/lifecycle coverage.

C `st_vmready2_start` now owns the separate v2 hello I/O over explicitly
authenticated TLS2, with fresh randomness, copied trusted metadata, fixed bounded
I/O, independent cap/final-expiry fencing and detached watch/timer before callback
transfer. Private one-use provenance binds original address, TLS, role, exact
budgets/agreement and continuous decoder version/counters. V1 remains unchanged.
Go↔C TLS/readiness tests pass both roles, nonce freshness, fragmentation/coalescing,
continuous application framing, admission/provenance refusal, partial confirmation,
server cap, cancellation and fd/timer reuse. Narrow production-owner fault shims
cover randomness/watch/write errors; they do not prove real TLS backpressure.

Native/Linux sanitizer-peer/race readiness checks pass (28.914/27.173 s), as do
ten repeated fast matrices per platform, native TSan readiness (30.301 s), six C
negative controls, strict C/static analysis and Go vet/style. Full native sanitizer
interop passes (175.525 s). Readiness now has its own required 90-second gate,
keeping the existing 180-second interop watchdog and five-second operation caps
unchanged. Full native transport race passes with all C sanitizer/fault peers
(206.019 s); final guest `make check` passes with complete applications/suites,
auth proof, real sandbox/cgroups and parity (interop 135.642 s; readiness 26.845 s).
Historical Alpine re-fetch remains skipped and remote CI unexecuted. No background
checks remain. Extended real TLS stall/final-I/O-expiry/malformed-grant/SIGPIPE
lifecycle gates remain open; no session admission, endpoint, dispatch, exec or
production isolation is enabled by this readiness work.

The C readiness lifecycle extension now rejects 57 malformed real-TLS transcripts,
tests the C-client hello cap, both-role socket-pressure expiry/cancellation and
both-role real write-shutdown/SIGPIPE ownership. Pressure deliberately saturates
the authenticated raw socket with junk; an observing shim requires actual OpenSSL
WANT_WRITE for server expiry. This is a transport fault, not a valid TLS stream,
and cancellation alone does not prove an SSL write was attempted. An injected
post-commit clock advance tests final-I/O expiry separately from real-time caps.
Saturation/SIGPIPE/final-expiry negative controls all fail as intended.

Native/Linux sanitizer-peer/race and native C TSan extended readiness checks pass,
with ten repeated fast matrices per platform, strict C and Go vet/style. Full
native transport race with all C sanitizer/fault peers passes (241.033 s); final
guest `make check` passes (interop 135.632 s, readiness 52.585 s), including all
suites, auth proof, real sandbox/cgroups and parity. Historical Alpine re-fetch
remains skipped; remote CI is unexecuted. No production code changed or background
checks remain. The Go owner's extended actual-TLS fault matrix and phase-specific
final-confirmation pressure lifecycle still need proof before the combined
readiness gate closes. No admission, dispatch, exec or production isolation is
enabled by these tests.

Go `Establish2` now has the corresponding actual-TLS failure matrix, not only
scripted I/O tests: 57 shared malformed transcript cases; all incoming phases'
caller cancellation/deadline, real five-second cap and EOF boundaries; both-role
deadline setup/clear failure and joined cancellation at post-confirmation handoff.
Offer/ACK/final-confirmation writes are tested against real UNIX sockets saturated
to EAGAIN immediately before TLS ciphertext delegation. The peer does not read;
all three phases refuse readiness on cancellation/deadline/cap. Saturation uses
deliberate raw junk and proves transport failure handling, not valid TLS success.
Four independent negative controls reject weakened agreement/header/version gates
and falsely claimed saturation. Fixture teardown joins the owner on error too.

Native/Linux focused race checks pass (38.136/38.182 s), with ten repeated fast
matrices per platform and Go vet/style. Full final native transport race with all
C sanitizer/fault peers passes (271.580 s), including the shared C mutation-test
refactor. Final guest `make check` passes (Go hello2/readiness 43.799 s, interop
135.659 s, C readiness 52.568 s), including complete suites, auth proof, real
sandbox/cgroups and parity. Existing watchdogs/caps remain unchanged. Historical
Alpine re-fetch is still skipped; remote CI is unexecuted; no production code
changed or background checks remain. C final-confirmation pressure and the final
combined readiness evidence audit remain open; admission/dispatch/exec and
production isolation remain absent.

The serialized Go/C v2 readiness-driver gate is now audited in
`docs/vm-ready2-audit.md`. C final-confirmation pressure/read waits observe real
phase-specific blocked watches before arming cancellation, and test original
expiry plus fd/timer reuse. The audit found and fixed missing C TLS-role binding:
both readiness versions now reject a hello role differing from the immutable
authenticated TLS role, before hello I/O. Both-role tests and independent role-
gate/saturation mutations verify these changes. Three sanitizer/race rounds pass
per platform, as does native C TSan final-phase/fault/expiry coverage (24.877 s).
Strict C/static analysis and Go vet/style pass. Full native transport race with
every C sanitizer/fault peer passes (294.371 s; 360-second aggregate allowance,
unchanged 180/90-second required suite watchdogs and five-second protocol caps).

The final Linux regressions exposed two fixture assumptions, not passing runs:
20 ms was insufficient to assume full terminal-queue drainage when descheduled,
and a 100 ms TLS+hello caller budget sometimes expired during authentication.
The output fixture now waits for its actual drain callback under a one-second
watchdog, deliberately delays capture and retains byte/burst assertions; a
restored 20 ms guess fails deterministically. The caller-deadline test now matches
v1's one-second budget and explicitly bounds elapsed time; production caps are
unchanged. Ten native/Linux drain-sanitizer and deadline-race rounds pass. The
294.371-second native full result precedes these fixture-only corrections.

The final source-stable guest `make check` passes (interop 137.773 s, readiness
74.005 s), including complete applications/suites, auth proof, real Linux
sandbox/cgroups and parity. Historical Alpine re-fetch remains skipped; remote
CI is unexecuted. A GCC sanitizer-build warning about possible null format in
`bash/parse.c:p_pos_err` is tracked, not claimed resolved. No background checks
remain. Next: connection-wide admission and typed v2 channel plans. Production
VM bootstrap/isolation, authority, transport-bound channel/resource lifecycle,
dispatch and exec remain unfinished; readiness does not supply those guarantees.

The tracked GCC parser warning is now fixed without warning suppression. Shared
checked diagnostic formatting rejects missing format and failed/inconsistent
formatting, preserves the first error, and fixes current-position diagnostics
being truncated at 1023 bytes. Native/Linux ordinary/sanitizer `-Werror` gates
cover boundaries, failures, varargs and ownership; 303 shared Bash records remain
byte-identical, and actual Go/C long ASCII/UTF-8 records match through 16384
characters. Ten sanitizer-peer/race rounds pass per platform, as do three negative
controls, strict C/static analysis, Go vet/style and production GCC sanitizer +
FORTIFY + -Werror compilation. The Linux terminal sanitizer rebuild is clean.

For this later parser-only change, the final source-stable guest `make check`
completed its full Go/C test/auth/transport prefix (transport 141.156/74.304 s)
but hit the 900-second outer limit late in conformance; it is not a whole-suite
pass. No matching test processes remained. A standalone final `make conformance`
passed (required transport 137.110/73.614 s), including all conformance checks and
final shared Bash/default-config parity. CI now requires the new diagnostic gates
but remains unexecuted remotely. Historical Alpine re-fetch is still skipped;
no background checks remain. Connection admission and the remaining macOS backend
requirements are still open; exec remains disabled.

Local shared channel accounting is now implemented in Go/C
(`spec/vm-channel-admission.md`). One ledger owns all request plans under a shared
capacity/count budget, atomically refuses invalid/exhausted plans, prevents global
channel-ID reuse and fences every plan on step errors. Capacity/IDs stay reserved
through EOF/settlement/abort until ledger destruction. No payload memory, release
API, authenticated stream binding or operation authority is supplied; at most 64
channels can be reserved over this conservative ledger's lifetime. Ready-stream
integration, typed wire plans and resource-backed release remain open.

Native/Linux ordinary/sanitizer/race admission gates, twenty repeated differential
rounds per platform, fuzzing, six Go/C negative controls, strict C/static analysis
and Go vet/style pass. Broad transport-package Go-race passes (native 75.637 s;
Linux 73.234 s) with the admission sanitizer peer, not every C TLS peer. Complete
guest C tests and explicit admission/hello2 sanitizer gates pass with full C
applications and real sandbox/cgroups; historical Alpine re-fetch still skips.
After a final test-only PATH-only child environment pin, focused gates pass again.
CI requires admission gates but has not run remotely. No background checks remain.
This local ledger does not close the authoritative session-admission requirement
or enable dispatch/exec.

Go `ChannelSession2` and C `st_vmchannels2` now consume private one-use v2
readiness provenance and bind exactly one ledger using its private negotiated
budget. Returned constructor errors leave readiness untouched/open; success
preserves the original TLS/decoder and prevents duplicate ownership. No public
raw I/O/decoder/mutable-ledger view escapes. Normal reservation refusal leaves
transport live; Step failure aborts accounting and closes transport. Repeated
Close is safe, retaining failed reservation snapshots without resource cleanup
or capacity-reuse claims. Typed wire plans, frame/byte/drain dispatch and current
resource/operation authority remain missing; no endpoint or exec is enabled.

Both-role actual Go↔C TLS tests pass limits, provenance refusal/consumption,
continuous framing, retained/context cleanup, Close/error fencing and C fd reuse;
twenty sanitizer/race rounds pass per platform, as do native TSan interop and five
Go/C negative controls. Strict C/static analysis and Go vet/style pass. Full
sanitizer transport gates pass natively (145.409 s baseline; 78.390 s readiness)
and Linux (137.776/74.157 s), keeping required watchdogs unchanged. Broad native
Go transport-package race with the C admission peer passes (72.129 s), and complete
guest C tests plus admission sanitizer gates pass with full applications, all C
suites and real sandbox/cgroups. This is not a new whole root `make check` run.
Historical Alpine skip remains; remote CI unexecuted; no background checks remain.

The next proposal-format component is implemented separately in
`spec/vm-channel-plan2.md`: Go/C canonical typed metadata with exact capacities,
association and TLS-client-relative directions. Trusted policy derives matching
complementary endpoint lanes without admitting a request. Native/Linux focused
ordinary and sanitizer/race checks pass 14,195 shared cases and twenty repeats
per platform; independent mutations and native fuzz pass. No production caller,
byte/drain transport or exec is enabled.

Explicit v2 operation envelope codecs now bind exec to exact typed proposal
association, capacities, roles and directions (`spec/vm-requests2.md`). Existing
v1 body grammar is shared internally, without received-v1 fallback or API changes.
Pipe exec requires exactly three lanes and PTY two; non-exec proposals fail. The
wire acceptance/refusal/replay owner and connection-bound immutable agreement are
still missing. Valid metadata does not reserve shared capacity or authorize work.

Envelope validation passes 2,797 shared records, v1 regression tests, native/Linux
ordinary/sanitizer gates and twenty repeat rounds per platform; native fuzz and
five independent Go/C mutations pass. Full sanitizer TLS transport gates pass
native (144.958/78.111 s baseline/readiness) and Linux (137.812/74.047 s), without
changing watchdogs. Native transport-package race with the envelope sanitizer
peer passes (72.110 s); complete guest C test passes, including real sandbox and
cgroups. Strict C/static analysis, Go vet/style and portability checks pass.
No new aggregate root check or remote CI pass is claimed; Alpine's historical
unavailable-package re-fetch skip remains. No background checks remain.

Exact-operation references and separate v2 accept/refuse reply codecs are now
implemented (`spec/vm-admission-replies2.md`). The reference hashes every canonical
envelope/body/proposal byte under a pinned version domain and explicit length;
both decisions require exact local reference matching. This is not an owning
agreement/replay exchange, initial credit, completion or resource cleanup proof.
No production I/O caller or exec is enabled.

Native/Linux ordinary/sanitizer/race checks pass 320 reference and 1,017 reply
records, twenty repeats per platform, an independent golden digest and C hash-
failure output-ownership injection. Six paired Go/C mutations and a separate C
hash-failure-publication mutation fail; native fuzz passes 538,308 executions.
Strict C/static analysis, Go vet/style and portability checks pass. Broad native
transport-package race with the reply sanitizer peer passes (72.118 s); complete
guest C test plus focused sanitizer gates pass with real sandbox/cgroups.
No new aggregate root check, full TLS-peer interop or remote CI pass is claimed;
the historical Alpine re-fetch skip remains. No background checks remain.

Actual optional Go/C v2 request-only receive owners now consume a fresh server
bound session, preserve continuous TLS/framing and track every increasing wire
request ID, including policy refusals (`spec/vm-receive2.md`). A valid denied
request returns a local refused receipt without reserving capacity or sending a
reply; replaying its ID fences transport before payload allocation. Permitted is
only a current policy snapshot, not acceptance or dispatch authority. Private
receipt bytes/references survive later receives and close. No production endpoint,
wire admission agreement, channel byte/credit I/O or exec is enabled.

Initial actual TLS tests pass fragmentation/coalescing, zero ledger side effects,
refusal/replay, provenance/ownership, expiry/cancel, independent five-second caps,
deadline/watch faults and C fd reuse; twenty focused sanitizer/race rounds pass
per platform, and four paired Go/C mutations fail. Full native sanitizer transport
gates pass baseline/readiness/receive2 in 146.286/78.935/12.126 s; Linux passes in
137.776/74.127/11.507 s. Existing 180/90-second watchdogs are unchanged; receive2
has a separate mandatory 30-second gate. Native transport-package race passes
(77.550 s), as does complete guest C test with real sandbox/cgroups. Strict C,
static analysis, Go vet/style and portability checks pass. Deeper receive2 audit,
owning admission agreement and resource/byte/drain lifecycles remain pending.
No new aggregate root check/remote CI pass is claimed; the Alpine re-fetch skip
remains. No background checks remain.

Receive2 qualification now includes late permitted/refused handoff, real truncated
TLS, injected read/hash failures and oversized read counts, callback-time next
receive, and recycled fd reuse beyond old grant deadlines. The C owner now rejects
read counts exceeding its staging size before touching decoder storage. This
defensive check models a broken TLS read contract, not an observed OpenSSL bug.
Go's late-handoff tests wait for actual expiry/cancellation; C's post-hash expiry
injection proves fencing only, separately from its real five-second cap tests.

Twenty final native/Linux sanitizer/race rounds pass the added audit cases;
independent negative controls detect missing final fences, the read-count guard
(ASan stack overflow) and stale timer cancellation (ASan use-after-free). Full
native sanitizer transport gates pass baseline/readiness/receive2 in
145.458/78.315/14.694 s; Linux passes in 137.889/74.128/13.507 s, preserving
180/90/30-second watchdogs. Broad native transport-package race (78.221 s), complete
guest C tests with sandbox/cgroups, strict C/static analysis, Go vet/style and
portability checks pass. The request-only receive audit is now complete in
`docs/vm-receive2-audit.md`. Go and C each passed 3,118 real owning transcripts
per platform, covering the full request2 bit/random corpus, framing vectors,
header/body EOF cuts and replay/association scenarios. All ordinary, sanitizer/
race and sixteen TSan shards pass; earlier unsplit 120-second attempts are recorded
as failed harness runs. Five-second operation caps are unchanged. This is not
admission, dispatch, channel byte/drain ownership, resource enforcement or a
production endpoint; those gates remain open. Corrected build targets pass all
ordinary and sanitizer shards on macOS/Linux, and all TSan shards; the full guest
C suite and broad native transport race (99.910 s) also pass. Earlier unsplit and
working-directory harness failures are not counted as passes.
No new aggregate root check or remote CI pass is claimed; Alpine's historical
re-fetch skip remains. No background checks remain.

The connection-bound serialized admission exchange is now implemented in both
implementations (`spec/vm-admission-replies2.md`): Go `AdmissionServer2`/
`AdmissionClient2` and C `st_vmadmission_server2_*`/`st_vmadmission_client2_*`
compose the request-only receiver with exact operation references and
accept/refuse replies. The server reads one receipt at a time, accepts only
policy-permitted receipts, and reserves an exec plan before its acceptance write;
shared capacity/ID exhaustion becomes an exact refusal without disturbing
existing plans. The client commits its request ID only after the full request
write and reserves an accepted exec plan only after verifying the whole reply
reference; refusal charges nothing. Policy-refused wire IDs stay consumed, and
`refuse-next` proves both C roles accept the strictly newer request while keeping
identical plan usage. Any partial/zero/over write, invalid count, wrong/late/
replayed reference, oversized read or expiry terminally closes without a
decision.

Real Go↔C TLS passes both roles for accept/refuse/policy-refuse/duplicate/destroy/
refuse-next. Focused admission gates pass natively with sanitizer and thread peers;
Linux sanitizer-peer and guest `make test` admission reruns pass (`ADMISSION_OK`).
Twenty rounds pass natively (226.598 s, before the `refuse-next` addition) and in
the guest with the expanded matrix (218.872 s). Six independent mutations are
confirmed and reverted: skipped reply-reference verification, premature client
reservation, refuse→accept mapping, ignored C reservation failure, C ID commit
only on accept, and C denied-receipt-as-permitted. Full native sanitizer transport
gates pass baseline/readiness/receive2/admission/four shards in
148.913/78.297/14.718/12.634/42.889/42.592/44.565/45.131 s; Linux passes in
143.067/74.122/13.549/12.400/19.535/20.046/20.059/20.223 s. Native TSan admission
passes (15.760 s). An earlier unsplit 900-second native TSan aggregate run that
finished only 14/16 corpus shards is recorded as a harness timeout, not a pass.
This exchange still exposes no channel byte/credit/drain I/O, dispatch, current
resource leases, release/reuse or exec; those remain open gates.

The transported byte phase is now implemented as Go `ChannelData2` and C
`st_vmdata2` (`spec/vm-data2.md`). Each claims exactly one already admitted plan
from a handed-off session and serializes Data/Credit/End/Drained with exact
request/channel/direction association, one-frame delivery, pre-delivery credit
charging, send commits on outbox enqueue fenced by a fifteen-minute write
deadline, a five-second cap, non-fencing `ErrQueueFull` backpressure and
terminal fencing. It
exposes no dispatch, current resource lease, cleanup proof, capacity/ID release or
exec. Go unit tests cover ownership/copy rejection, a full bidirectional
three-lane exchange, credit/direction/oversize enforcement, malformed frames,
delivery failure, expiry, pre-cancelled context and nil callbacks. C unit tests
cover one-owner plan claims and immutable lane snapshots, including wrong
binding/target/request, double claim and aborted plans.

Real Go↔C TLS data interop passes both roles: C `server-data`/`client-data`
fixtures run the ordered duplex transcript against the Go owner, and Go drives the
C owner in both roles. Negative cases prove the C server rejects no-credit,
unknown-channel, wrong-direction credit, wrong request and wrong sequence; the C
client rejects no-credit and wrong-direction credit; local overdraw and
drained-before-EOF are refused without sending. Focused native gates pass ordinary
(0.538 s), Go `-race` (1.352 s), C ASan/UBSan peer (1.833 s) and C TSan peer
(2.836 s). Full native transport gates also pass: ordinary baseline/readiness/
receive2/admission/data in 137.821/73.849/13.744/11.899/1.344 s plus four corpus
shards (14.629/14.445/15.254/14.762 s); sanitizer 145.312/78.289/14.690/12.798/
1.741 s plus shards (45.580/45.984/45.947/46.535 s); TSan 1.549/114.726/68.692/
24.958/17.684/15.661/3.103 s plus sixteen shards (36.497-56.027 s). The complete
Go transport package passes (`81.811 s`). Guest full C `make test` passes, and
guest data interop passes with ordinary (1.077 s) and ASan/UBSan (1.179 s) peers.
The Linux C TSan peer cannot run in this guest (`FATAL: ThreadSanitizer:
unexpected memory mapping`), an environment limitation rather than a pass. These
are component transport results, not a new full application or
production-isolation gate. Capacity/ID release, current operation leases,
dispatch and cleanup-backed exec remain disabled.

### Other verified components

- The root auth producer parses/runs under Apple's GNU Make 3.81. Isolated
  build-graph tests cover freshness, missing package files, parallel consumers
  and a checkout path containing spaces. The root now selects the native
  auth artifacts; the separate complete-helper proof is described below.
- Go `term` uses Darwin terminal-attribute ioctls. Its real-PTY tests pass.
- Go `shell` uses Darwin PTY allocation, `/dev/fd` bootstrap/descriptor access,
  and system process enumeration for pipe-shell interruption. The host-shell
  suite passes, including race detection, persistent state, job interruption,
  cancellation/restart, resize, descriptor checks and typeahead recovery.
- C's event loop has a native kqueue backend, nonblocking pipe wakeups and
  NOTE_EXIT child watches (including already-exited children). Fifteen test
  groups pass normally and with AddressSanitizer/UndefinedBehaviorSanitizer;
  100 ordinary and 20 sanitized stress runs pass. Coverage includes saturated
  thread posts, stale-registration fencing, combined readiness, socket errors,
  EOF, timer ordering and registered sandbox-status descriptors. (These
  checks predate the complete Darwin build: `bin/sting-c` now compiles and
  runs natively, per "Native binaries and full application suites".)
- C's persistent host shell now uses native Darwin PTY/bootstrap/entropy APIs
  and `posix_spawn` with controlling-tty/session setup, signal reset and
  default descriptor closure. All nine existing/extended shell test groups
  pass normally and under ASan/UBSan; ten ordinary and five sanitized stress
  runs pass. Checks include login/rc/logout behavior, interrupts, resize,
  child PATH/cwd selection, explicit login Bash, high inherited descriptors,
  private history defaults and bootstrap-file closure through Darwin libproc.
- Go and C session transports now use Darwin kernel peer credentials/audit
  tokens, with no post-connect PID lookup. Both real multiplayer suites pass,
  including same-UID subprocesses, principal stamping, broadcast, invalid
  handshakes and slow-consumer isolation. C passes ten ordinary and five
  ASan/UBSan session stress runs; Go passes three race-enabled runs, vet and
  style checks. Linux amd64/arm64 Go session tests cross-compile. A peer that
  disconnected before credentials can be read is rejected. UID-policy unit
  checks are not a real foreign-UID process test (that integration is pending).
  These are transport checks, **not Darwin sandbox containment**; see the
  explicit boundary in `spec/protocol.md`.
- Go's filesystem publication primitives and the store's syscall adapter run
  natively: atomic no-replace uses Darwin `RENAME_EXCL`, and stat metadata is
  copied explicitly between the standard library and x/sys layouts. Twenty
  race-enabled primitive rounds and ten adapter rounds pass, including
  concurrent publication, existing targets/symlinks, renamed-directory fd
  anchoring, metadata and permissions. Pinned `golang.org/x/sys` v0.49.0 adds
  native Unix wrappers without requiring CGO.
- The Go disk store now compiles and its suite passes natively: 35 top-level
  tests passed in an audited race-enabled run; 15 test/subtest skips require
  Linux tmpfs/RAM fixtures. Disk boundary/materialization checks now run
  independently of those fixtures. Darwin uses native directory enumeration,
  physical-memory and process-start metadata, and per-file `F_FULLFSYNC`
  before publication, plus directory/rename metadata barriers. Tests cover
  concurrent trees, restrictive/special file modes, Unicode/spaced paths,
  case-collision rejection without overwrite, load-root GC protection and
  failure cleanup. Three repeated race-enabled store suites and a combined
  CGO-disabled regression run pass. This is **disk-tier** acceptance, not a
  native RAM tier, a power-loss experiment or full application support.
- Linux amd64 and arm64 shell tests cross-compile. They have **not** been run
  on Linux as part of this macOS pass. An existing arm64 `fstatat` syscall-name
  mismatch in the environment store was fixed during cross-compilation.
- The complete shared auth helper builds as native ARM64 Mach-O with the
  unchanged pinned Darwin 18.8.3 addon. `make test-auth` passes four package/
  platform regression tests and the isolated complete-engine lifecycle proof
  (95 entries including one fixture, 12 independent refresh processes, fake
  model/gateway streaming, durable accounts/usage, cancellation and redaction).
  Root and focused Go/C auth-package copies pass installed-byte/provenance
  checks. This does not prove either full frontend or a human provider grant.
- Go's auth bridge now uses portable `unix.Poll` instead of an unavailable
  Linux ARM64 `SYS_POLL`. Native race-enabled auth tests pass, including real
  Darwin PTY Ctrl-C/dimensions/restoration and poll readiness, cancellation,
  invalid-fd rejection and caller-descriptor ownership checks.
- Go/C now share a bounded VM framing layer (`spec/vm-wire.md`) and 31
  accepted/rejected header vectors. Native and Linux ARM64 tests cover
  fragmentation/coalescing, truncation, maximum payloads, replay and sequence
  exhaustion, with race detection (Go) and ASan/UBSan (C). A native Go header
  fuzz run exercised about 18 million cases. This is **framing only**, not an
  authenticated broker, flow control, a launch API or security acceptance.
- C's HTTP/fetch and crypto/TLS layers now run natively. OpenSSL 3 is loaded
  lazily from configured Darwin dylib paths, with no link-time OpenSSL
  dependency. Local HTTPS/CONNECT tests verify chain and hostname checks,
  explicit CA-file trust, untrusted/wrong-host rejection, proxy credential
  isolation, deadlines, cancellation and HTTP framing. Ordinary and ASan/UBSan
  suites pass here and on Linux ARM64. Native crypto initialization also passes
  ThreadSanitizer, with digest/reset known answers, missing-library/trust failure
  and eight concurrent initializers. Repeated native HTTP and crypto runs pass.
  This is not broker mutual authentication, a provider grant or full frontend
  acceptance. (The full C build has since been ported: `bin/sting-c` now
  builds and runs natively, per "Native binaries and full application
  suites".)
- Go/C have separate pinned TLS 1.3 mutual-authentication helpers for the future
  broker, with isolated trust, exact peer pins/names, dedicated ALPN,
  cancellation/deadlines and secret-safe diagnostics. Native and Linux ARM64
  Go unit tests pass 20 race-enabled rounds. Actual Go↔C handshakes and framing
  pass in both client/server directions, normally and with C ASan/UBSan plus
  Go race detection, on macOS and Linux ARM64. Native C concurrent initialization
  also passes ThreadSanitizer. Root conformance now requires this interop gate;
   full guest checks pass. Shared Go/C hello readiness helpers now pass 26
   payload vectors, write/abort fencing and real-TLS composition on both platforms,
   rejecting wrong bindings, changed grants, unavailable host no-swap, premature
   requests and partial confirmation. Trusted identity bootstrap, authoritative
   capability probes, post-ready scheduling/broker lease integration and operation
   authorization remain pending. See [`vm-tls-design.md`](vm-tls-design.md).
   C's optional handshake loop adapter now passes macOS/Linux ARM64 real-loop timeout,
   cancellation, ownership-transfer and fd-reuse tests under Go race detection
   and C ASan/UBSan; it does not expose a production broker.
   A separate C hello loop driver now passes macOS/Linux ARM64 real-TLS readiness/expiry/
   cancellation tests, fragmented/coalesced TLS input, early header rejection and
   application sequence continuity after ownership transfer. It advertises only
   synthetic fixture profiles, not verified VM isolation.
   Go's owning `Establish` helper now passes macOS/Linux ARM64 context/deadline, short-write,
   abort/late-callback and continuous-stream tests, plus real bidirectional
   interoperability with C's loop adapters under Go race detection/C ASan/UBSan.
   Neither owner is yet integrated with frontend dispatch or trusted VM probes.

Go/C now also have strict beneath-open primitives for future project capture and
Apply: native macOS 15.5/Linux ARM64 tests share 31 path/18 release vectors and
race directory/symlink replacement during reads and truncation, retaining outside
sentinels. Go race/CGO-disabled/vet/style and C ASan/UBSan pass; native C TSan and
stress pass. Older Darwin fails closed (minimum kernel 24.5), not a weaker open.
This does not follow even internal symlinks or implement manifests/Apply, and
does not replace existing Linux agent lookup semantics. See
[`../spec/fs-beneath.md`](../spec/fs-beneath.md).

C agent reads, sandbox commit reads and build file preparation no longer inspect
stat fields after `fstat` failure, or lose that failure's errno during cleanup.
`make test-c-file-errors` compiles the actual function bodies verbatim with
syscall fault shims; 434 ownership/diagnostic/type/bounded-read checks pass on
macOS and Linux ARM64, normally and with ASan/UBSan. The historical-HEAD negative
control detects all three old bugs without resetting/editing the worktree:

```sh
make test-c-file-errors
python3 tools/test-c-file-errors.py --source-ref HEAD --expect-regression
```

The native fixture substitutes the Linux-only openers; it verifies error paths,
not native sandbox/agent integration or opener confinement. Actual kernel
confinement and full Linux runtime checks are separate gates.
After the fixes, full guest `make check` passes with the fault fixture required
by root C checks/conformance, plus actual Linux agent/build/commit, sandbox,
cgroup, auth lifecycle and parity tests. Five additional ordinary+ASan/UBSan
fixture rounds pass on each platform; the historical Alpine re-fetch still skips.

The C frontend signal source now uses kqueue on Darwin and signalfd on Linux.
`make -C impl/c test-platform-signals test-platform-signals-sanitize` verifies
nine isolated delivery, pending-signal consumption, mask/disposition preservation,
ownership and resource-failure cases. Both ARM64 platforms pass 100 ordinary and
20 ASan/UBSan stress rounds. Host, attach and ask use this API; ask acquires it
before actor workers and detaches it before teardown loop draining. Real Linux
ask SIGINT/SIGTERM cancellation passes against a private stalled fake provider
(`python3 tools/test-c-cli-signals.py`), now required by root C tests/conformance.
The API requires exclusive signal ownership and creation before worker threads;
children must reset inherited masks. Guest-template SIGCHLD remains Linux-only.
The full guest `make check` passes after this signal integration (including
auth proof and Go/C parity); the historical Alpine musl re-fetch still skips.

Host sockets now use the portable CLOEXEC helper. Executable lookup uses native
Darwin `proc_pidpath`/Linux `readlink` with explicit truncation checks; it never
trusts argv, PATH or the working directory. The `/proc` executable-page trimming
optimization and its timers are explicitly Linux-only. Native host/UI/platform
now pass warning-as-error syntax checks. Run the focused primitive fixtures:

```sh
make -C impl/c test-platform-primitives test-platform-primitives-sanitize
```

Both ARM64 platforms pass ordinary/ASan/UBSan tests, 100 ordinary + 20 sanitizer
stress rounds and relocated executables in paths containing spaces. Real Linux
serve INT/TERM/HUP shutdown passes after a session-state readiness barrier,
including socket removal and shell reaping. The CLI gate requires those checks.
Early-startup signal shutdown now exits cleanly instead of being misreported
as shell startup failure. The CLI fixture blocks bashrc with a builtin read
to enforce the startup phase; INT/TERM/HUP pass in both startup and ready phases
with socket removal and shell reaping. Genuine startup shell exits 0/17 still
produce the expected failure diagnostics. The old binary fails the new test;
five additional complete fixture rounds pass on Linux ARM64. Executable paths do not
prove identity or eliminate replacement races. These changes are not full native
frontend acceptance: agent filesystem integration and
actual native attach/serve lifecycle acceptance remain open in `../todo.md`.
The subsequent full guest check exposed a pool-count test race: refill could
finish before the test's 2-ms waiter returned. The fixture now records the exact
count at take delivery; five complete runtime-suite repetitions pass. Full
guest `make check` then passes with both the pool and startup-signal corrections.

### Focused native production attach

`make -C impl/c test-platform-attach test-platform-attach-sanitize` now runs the
actual `cmd_attach`, session client, renderer, editor, classifier and configuration
code on a real PTY. A small test entry point and normal linker dead stripping
exclude unreachable host/agent functions; no substitute implementations or
unresolved-symbol stubs are used. This is **not** a normal full Sting binary,
installation, Linux VM backend or host/attach end-to-end acceptance.

Five real private protocol-peer cases cover detach, disconnect, remote quit,
handshake refusal and a read-only PTY stdout. A separate fault build includes
the actual UI source with narrow call shims for raw setup, signal-source creation
and signal/stdin watch registration failures; no production hooks are added.
Successful joins verify raw mode, SIGWINCH resize and Ctrl-C cancellation.
Every return checks terminal restoration, fd 0..255 state, the source's SIGWINCH
mask/disposition and released signal ownership. Darwin's kernel-set PENDIN is
normalized with FIONREAD (input is not flushed), then termios must match exactly.
All nine cases pass on both ARM64 platforms normally/with ASan/UBSan, plus five
additional complete ordinary/sanitizer rounds per platform.

Permanent output errors now notify both UIs once and cause exit 1, rather than
leaving an invisible running UI. Writer errno is sticky and destruction disarms
callbacks. `make -C impl/c test-platform-term test-platform-term-sanitize` runs
the complete native terminal suite, including timer-driven real write failure,
once-only notification, borrowed descriptor ownership and destructor cleanup.
The pre-fix attach times out with real read-only PTY stdout; the fixed one exits
with diagnostics and restored terminal state.

Terminal output now owns a CLOEXEC duplicate and temporarily sets shared-OFD
O_NONBLOCK (the caller must exclusively own that bit). Writes resume through
event-loop readiness, with a 64-KiB/16-syscall flush budget, 1-MiB pending cap
(ENOBUFS), and five-second no-progress deadline (ETIMEDOUT). Cleanup makes one
bounded flush then discards backlog, cancels watches/timers, and restores only
the added status bit. Pipe/socket users retain responsibility for SIGPIPE policy.
Ten actual-source output test groups pass normally/with ASan/UBSan on both
platforms, including real EAGAIN, syscall faults, exact byte ordering, high fds,
borrowed-fd reuse and the measured five-second deadline. Ten ordinary/five
sanitizer repetitions per platform and native ThreadSanitizer pass. Production
attach remains responsive to Ctrl-D with 128 KiB of stalled PTY output; five
ordinary/sanitizer repetitions per platform verify cleanup and status flags.
Full guest `make check` passes for this rewrite, including real sandbox/cgroups,
712 TOML cases, complete auth proof, race-enabled TLS interoperability and Go/C
parity. Additional deadline-reset assertions pass focused ordinary/sanitizer
suites on both platforms. The historical Alpine musl re-fetch still skips;
these checks do not imply complete native application/backend/install support.

Raw-terminal guards now preserve custom/ignored actions without replacing their
signal context; such handlers remain responsible for their own cleanup. Only
default fatal dispositions get a Sting guard, and only owned guards are restored.
Setup failures roll back guards/modes, including an ioctl that applies raw mode
then fails. Fatal cleanup restores modes without a potentially blocking screen
write. Lock-free ownership and per-thread masks serialize normal cleanup against
fatal delivery on a worker; re-raising waits for in-progress mode restoration.
Thirteen isolated PTY/syscall-fault cases pass on both ARM64 platforms normally
and under ASan/UBSan, plus 100 ordinary/20 sanitizer rounds each. They include
custom/ignored/default actions, partial setup, a full output queue and a worker
signal during deliberately paused normal restoration. Historical code fails the
negative control. Attach now verifies all ten relevant signal dispositions.

Create raw state before workers (or block the guard set on every existing
thread), keep its fd live and do not reenter the API from unrelated signal
handlers or use inherited state after fork. Kernel/device restoration is
best-effort; the API no longer promises unconditional recovery. Full guest
`make check` now passes with the final 13-case and per-thread-mask correction,
required terminal/attach gates, real sandbox/cgroups, complete auth proof and
Go/C parity. The historical Alpine musl re-fetch remains an explicit skip.
`make -C impl/c test-platform-term-guards-thread` also passes all 13 cases under
native ThreadSanitizer; native CI now requires it. The final historical-source
negative control rejects the paused-normal-restoration race as well.

Linking those real prerequisites also exposed Darwin timestamp/locale-header
portability issues, now fixed. `test-platform-classify[-sanitize]` passes all 82
vectors and host-environment cases; `test-platform-toml[-sanitize]` passes all
712 manifest-pinned reference cases on both platforms. Set `STING_TOML_TEST_DIR`
to the pinned reference's `tests` directory if it is not in the default location;
inspect skips. Native proof used a temporary copy of the verified guest pin;
CI now explicitly fetches that pin. Fatal UBSan exposed and now rejects the old
Bash parser's null+zero comment-buffer pointer arithmetic; the fixed classifier
passes. A GCC sanitizer-build null-format warning remains recorded in `../todo.md`.
Full guest checks are being repeated with the added attach gates.

No full-build, complete C runtime, frontend authentication, sandbox, paid inference, GUI or
complete-deployment resource-limit acceptance is implied by these checks.
The macOS CI job covers these focused Go/C layers and complete helper proof;
its remote execution is separate from local results.

## Reproduce the focused checks

Install a Go version compatible with `impl/go/go.mod`, Python 3 and modern
Bash. The shared bootstrap uses dynamic file descriptors and `mapfile`, which
are not supported by Apple's system Bash 3.2. Ensure the modern Bash is first
on PATH (or select it explicitly through the shell API's `Options.Bash`).

```sh
brew install go bash
export PATH="$(brew --prefix bash)/bin:$PATH"
python3 tools/test-build-portability.py
cd impl/go
go vet ./term ./shell ./session
go test -race -count=1 -timeout 120s ./term ./shell ./session
go test -race -count=1 ./internal/fsat
go test -race -count=1 -timeout 120s ./env/store
```

Inspect reported skips: native Darwin RAM-tier support is not implemented.

For focused C checks, run from the repository root with Xcode Command Line
Tools installed (no auth helper or OpenSSL is needed; shell tests require
the modern Bash on PATH):

```sh
make -C impl/c test-platform-loop test-platform-loop-sanitize
make -C impl/c test-platform-shell test-platform-shell-sanitize
make -C impl/c test-platform-session test-platform-session-sanitize
```

For native crypto and verified HTTPS checks, install Homebrew OpenSSL 3 first:

```sh
brew install openssl@3
make -C impl/c test-platform-tls test-platform-tls-sanitize test-platform-tls-thread
make -C impl/c test-platform-http test-platform-http-sanitize
```

Make uses `brew --prefix openssl@3`; `OPENSSL_PREFIX=/absolute/installation`
overrides both headers and dylib/fixture-tool paths. The installed library must
remain available at that path. The tests use ephemeral local certificates, not
live providers or host credentials. Linux retains `libssl.so.3`/`libcrypto.so.3`
and default `/etc/ssl/certs` hashed lookup. Darwin uses OpenSSL's default CA
paths (typically Homebrew's maintained bundle), **not the macOS Keychain**.
Nonempty `SSL_CERT_DIR`/`SSL_CERT_FILE` override default trust; if both are set,
both are loaded. Missing custom CA files fail closed. Crypto-only hashing does
not require a usable CA store. Broker identity/pinning/mTLS still needs its own
transport policy; the HTTP client's TLS configuration is not that policy.
Changing `OPENSSL_PREFIX` invalidates affected binaries even under Apple's
whole-second Make timestamps; an unchanged prefix is a no-op. The build-graph
suite now has six passing tests, including quoted paths with spaces, and a
real native prefix containing spaces was also compiled/loaded/tested.

Go tests do not need Bun for these focused packages. Full source auth builds
require exactly Bun 1.4.0. Add it to PATH, then run `make test-auth` from the
repository root. The current developer installation is
`~/.local/share/sting/toolchains/bun-1.4.0/bun-darwin-aarch64/bun`.
No shell profile or macOS security settings were changed to run these checks.

With the production deployment running (`tools/macos-vz-boot.sh`, which
loads the `ai.sting.vzlaunch` LaunchAgent), the live-guest checks are:

```sh
python3 tools/test-darwin-vz.py                       # 10 cases; STING_GO_BINARY selects the binary
cd impl/go && STING_E2E=1 go test ./sandbox -run Guest -v
```

Both skip cleanly when the broker socket is absent, so they are safe to
leave in local runs. The Lima development VM below is a regression
runner, not this backend.

## Isolated Linux ARM64 development VM

With user approval, Lima 2.2.1 runs `sting-dev` using Apple VZ, two CPUs,
4 GiB memory and a 20 GiB sparse disk. `tools/macos-vm.yaml` pins the Ubuntu
24.04 ARM64 image by SHA-256; `tools/macos-vm-provision.sh` pins Go 1.26.0
and Bun 1.4.0 archives by SHA-256. Namespace policy changes apply **only to
the disposable guest**, not the Mac.
Toolchains are extracted into private staging directories under an install
lock, validated (including the complete Go SDK and runnable formatter), marked
with their pinned archive digest and then published. Invalid/pre-marker trees
are preserved in `.previous-*` diagnostic directories, not overwritten in
place. Completed installations are validated offline without another download.
Interrupted failed operations clean their private staging on ordinary exit and
SIGTERM; SIGKILL/power loss can leave unreferenced staging/diagnostic data whose
bounded-retention policy is still pending. These directories are never trusted
as completed installs. Run `python3 tools/test-macos-vm-provision.py` inside
Linux to exercise tiny offline fixtures, not real downloads/root provisioning.

```sh
brew install lima
export LIMA_HOME="$HOME/.local/share/sting/lima"
mkdir -m 700 -p "$LIMA_HOME"
limactl validate tools/macos-vm.yaml
limactl start --name=sting-dev --mount-none --tty=false --timeout=20m tools/macos-vm.yaml
python3 tools/macos-vm-sync.py
# Use guest_source from the emitted snapshot.json (a fresh directory each run):
limactl shell --workdir=/home/USER/sting-src-SUFFIX sting-dev make -j2 build-all
# Full C tests need the pinned reference suites (with exact-commit mirror fallback):
limactl shell --workdir=/home/USER/sting-src-SUFFIX sting-dev python3 tools/fetch-test-references.py
limactl shell --workdir=/home/USER/sting-src-SUFFIX sting-dev make test conformance
```

The snapshot includes tracked and nonignored working files, excluding `.git`,
`.claude` and `.deps`; it records archive SHA-256, host HEAD and guest path.
It is a development source copy, **not a safe project-upload protocol for
untrusted input**. Audit the source for secrets before copying. No host
directories are mounted. Runtime preflight confirmed no virtiofs/9p mounts,
no visible `/Users/secemp9`, no forwarded SSH agent/detected credential
environment, working user namespaces, an active systemd user manager and
cgroup memory/pids controllers on Linux 6.8 ARM64.
The guest verifies the archive SHA-256 before filtered extraction. Four
offline filtering/checksum/traversal/destination tests pass under guest
Python 3.12 (`python3 tools/test-macos-vm-sync.py`); Apple's Python 3.9
cannot exercise `tarfile.data_filter`, so it explicitly skips two cases.

Both complete Linux binaries build there with `make -j2 build-all`.
The Linux ARM64 auth addon is pinned alongside Linux x64 and Darwin ARM64;
the guest's four package tests and complete isolated lifecycle proof pass.
`make test conformance` passes in the guest, including real host/env sandbox
execution, cgroup membership and shared Go/C parity. Ten race-enabled rounds
of store/auth/HTTP/session/shell/terminal/filesystem tests pass. The C run
initially skipped the optional missing TOML reference suite; after supplying
its pinned clone, 218 valid and 494 invalid cases pass. One old Alpine-package
re-fetch no longer available upstream still skips.
The pinned codec/apk reference suites were supplied, not silently skipped.
Focused C event-loop/shell/session ASan/UBSan checks also pass on Linux ARM64.
The complete guest `make check` now passes with the real formatter, vet/style,
Go/C tests, auth proof, conformance and parity; missing/failed formatters now
fail the check rather than silently succeeding.
This is **not** a native macOS full-application result. Full guest regressions
and production broker integration are tracked separately in `todo.md`.

Lima disabled automatic guest TCP/UDP publication except management SSH.
Requested SSH-over-vsock fell back to a user-network SSH forwarder. Lima
2.2.1 does not expose the newer `networkOpts.hostLoopback` control: **host
network/service isolation is not established**. Guest cgroup no-swap policy
also does not establish that macOS never swaps VM memory. This development
VM is not yet a production execution backend or security acceptance result.

## Remaining platform work

Both frontends now build as native arm64 Mach-O binaries and pass their
native test suites; the Linux-only sandbox/cgroup backend code is
guest-side (see above). On Darwin the sandbox backend runs over the guest
broker wire above and the `env` commands drive the guest broker's env
store over the same wire — the host env store is never populated — rather
than compiling dead Linux calls. The selected direction is a managed Linux
VM execution backend with native macOS frontends.

The production no-NIC VZ guest (`vmvz/vzlaunch` + the pinned
`linux-virt` kernel and initramfs) is implemented and verified end-to-end:
`tools/macos-vz-boot.sh` provisions TLS identities and binding digests,
repacks the initramfs and launches under launchd; `tools/macos-vz-seed.sh`
stages the guest userspace from pinned, sha256-verified Alpine v3.23
aarch64 packages; the only host↔guest transport is the vsock that vzlaunch
bridges to a private unix socket. A full 131 MB `.git` workspace upload,
guest exec and diff complete over that wire in ~11 s.

Two acceptance suites pin this posture against a live guest (they skip
cleanly when the socket is absent): `STING_E2E=1 go test ./sandbox -run
Guest -v` under `impl/go` drives the backend API — upload/exec/diff/apply
round-trips, busybox pipeline workloads, the `http_proxy` loopback path
and its `--no-net` counterpart, a ~1.5 MB tree verified by guest
`sha256sum -c`, serialized and concurrent sandboxes, the named-env
commit/load snapshot and a judge-style post-tree verifier — and
`python3 tools/test-darwin-vz.py` drives the same matrix through the
`sting sandbox` CLI including exit-code propagation, signal forwarding,
full-duplex stdin and `--apply`; it passes 10/10 against both
`sting-go` and `sting-c`. The rest of the live verification:
`make -C impl/c test` passes the full native suite including the Go↔C
peer tests and the `spawn_feed`/`hammer_conn` guest regressions,
`go test -race` passes over `sandbox`, `internal/vmbroker` and
`internal/vmwire`, and `serve`/`attach` over a real PTY works end to end
on both binaries.

Guest loopback networking has no NIC or netfilter to build on, so
net-enabled sandboxes share the broker's network namespace and reach out
through a broker-side HTTP CONNECT proxy on the guest loopback
(`--vsock-forward`). Each proxy connection dials vzlaunch's vsock
forwarder carrying a `host:port` target line; vzlaunch resolves DNS and
connects on the host's network with a bounded budget, so egress is real
internet, not just host loopback. Proxy env vars are injected into
net-enabled sandboxes so `curl`, `wget`, `git` and `apk` work —
transparent `connect()` interception is deliberately absent, and `NoNet`
sandboxes still get an isolated netns with no proxy env and no egress.

The guest userland is staged reproducibly by `tools/macos-vz-seed.sh`
from pinned, sha256-verified Alpine v3.23 aarch64 packages: busybox
(with every applet the pinned build provides linked into `/bin`, the
applet table extracted from the binary's own `applet_names[]`), real
`bash` 5.3 + readline/ncursesw/terminfo (the agent's sandboxed shell is
a real bash running the rcfile contract), `python3` 3.12 with its
library closure and the generated CA bundle/hash links — so judge and
verifier spec checks that run `python3` work inside the sandbox, and
HTTPS egress validates certificates against the Mozilla CA set.

**Security posture of the VZ deployment.** The guest has no virtual
NIC — the only host↔guest transport is the virtio-socket that
`vzlaunch` bridges to a unix socket under the 0700 deployment root
(`~/.local/share/sting/vmvz/vz.sock`), so neither other local users
nor any network peer can reach the broker. The session is mutual TLS
with certificate pinning on both sides (`--peer-cert`/`--peer-name`;
self-signed deployment leaves generated by `macos-vz-boot.sh` under
umask 077), then admission-charged against the deployment binding
digests in `deployment.json`. `vzlaunch` runs as an unprivileged
LaunchAgent (`ai.sting.vzlaunch`, user launchd, `KeepAlive`), holding
only the `com.apple.security.virtualization` entitlement — no
sandbox-relaxing or network entitlements. Guest→network forwarding
exists only for sandboxes that opt out of `NoNet`: the broker proxy
hands vzlaunch a `host:port` target, and vzlaunch resolves and dials it
from the host's real network stack. Outbound exposure is therefore:
guest code can reach the internet and host-loopback listeners, and only
when the sandbox was created network-enabled. The sandbox init also
installs a seccomp filter denying `socket(AF_VSOCK, …)` — `CLONE_NEWNET`
does not namespace vsock, so without it a `NoNet` workload could open a
raw vsock connection to the host forwarder and bypass `NoNet` entirely;
net-enabled workloads have no legitimate vsock use either (egress goes
through the TCP proxy), so the deny applies to every sandboxed child
and cannot be removed (`no_new_privs` is already set).

Guest-side env builds (`NewBuild`) are implemented: the host uploads
each lower layer and the upper dir to the guest as tar streams, the
guest helper (re-exec'd broker code, spawned unconfined via the
`ExecUnconfined` create flag so it can `mount(2)` — workload execs stay
confined) mounts overlayfs, runs the script inside the merged root via
chroot with a `CLONE_NEWNS` mount namespace, and the host pulls the
resulting upper layer back as a tar stream applied into the store.
Verified end-to-end by `go test ./sandbox -run GuestBuild`.

**Current limits.** Apple Silicon (arm64) only; Intel macOS is not
claimed. The guest is one shared VM, not a VM per sandbox: isolation is
workspace- and contract-level inside that guest (`ws-<target>` plus the
admitted capability/resource contract), not hypervisor separation
between sandboxes. There is no warm pool yet — each sandbox gets one
serialized wire session and `Template` exists only as the policy
carrier. There is no cgroup-equivalent resource-enforcement spec for the
deployment; guest memory is fixed at boot. Agent/LLM paths are untested
without provider credentials, and `env commit` needs an agent session.
CI covers the native frontend tests on macos-14/15 but not yet the VM
backend.

The verified path is real and isolated as described above; a formal
sign-off of the posture against a production threat model is still open.
Linux namespace, overlayfs and cgroup guarantees cannot simply be
attributed to Darwin. See the detailed unchecked tasks in `todo.md`
rather than treating focused package successes as full macOS support.
