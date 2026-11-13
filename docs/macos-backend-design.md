# Native macOS execution backend design

Status: implemented on Apple Silicon; this document remains the design
rationale. Native Go/C frontends, Linux guest execution and host Apply are
three separate boundaries. The development Lima VM is a regression runner,
not the production broker — production is `vmvz/vzlaunch.swift` under
Virtualization.framework (see `docs/macos.md`).

## Decisions and constraints

1. Keep input, terminal rendering, session ownership, provider credentials,
   policy decisions and explicit host Apply in native macOS processes.
2. Execute sandbox tools, environment builds and Linux store/RAM operations
   in an ARM64 Linux guest. Do not translate namespace/cgroup calls into
   successful Darwin no-ops. Linux binaries are not native macOS frontends.
3. Use an owned, dedicated production guest, never reuse `sting-dev` or a
   user's unrelated Lima instance. No writable **or read-only** host mounts,
   host home, SSH agent, macOS Keychain access or host credential environment.
4. No production acceptance using the development VM's NAT configuration.
   Prefer a VZ guest with **no virtual network interface**, controlled through
   a private host/guest socket transport. A Lima driver is eligible only if
   its effective configuration and runtime prove the same restrictions.
   Lima 2.2.1's fallback management SSH and NAT do not prove them. A guest
   firewall alone does not enforce isolation against a compromised guest.
5. Guest memory and pids limits must be read back and exercised, not inferred
   from configuration. VM RAM is an aggregate deployment cost in addition
   to native frontend RSS. Guest `memory.swap.max=0` does not prevent macOS
   from swapping VM pages. Requests requiring host-wide no-swap are rejected
   before tools launch until an enforceable host mechanism is established.
6. Approval of the development VM is not approval to create additional VMs,
   change host firewall/security settings, import credentials, or perform
   paid inference. Separate such deployment actions from implementation work.

## Ownership and threat model

The frontend and its host-side Apply implementation are trusted. Project
contents, filenames, model output, tool commands and every guest response are
untrusted. Broker requests are not shell command strings. Sandboxed processes
must not reach the broker transport, other sessions, guest management state,
provider credentials or host services. A guest-root compromise must not gain
host filesystem or unrestricted host network access through the VM setup.
Hypervisor/kernel vulnerabilities and physical attacks are not claimed solved.

The host opens an owner-only control endpoint. Verify kernel peer identity for
local clients, then bind one unpredictable capability to the session, guest
incarnation and protocol version. Never put that capability in tool argv,
project files, tool environments or logs. No public TCP listener. A private
socket transport is not authorization by itself: guest processes may attempt
to connect to its host port. Keep management and sandbox descriptors separate,
close them across exec, deny AF_VSOCK/management access in tool policy, and
authenticate every control stream. Test direct connection attempts from tools.

## Capability handshake and fail-closed launch

Before project upload or tool spawn, negotiate protocol version, implementation
identity, guest boot/incarnation, supported operations, maximum frame/upload
sizes, Linux architecture and actual resource/security capabilities. Treat
missing, unknown, contradictory or stale values as unsupported, not defaults.

Required evidence includes no host mounts, no general-purpose NIC/forwarded
ports, namespace isolation, a private root/HOME/tmp, cgroup memory/pids limits,
guest swap denial, whole-tree termination, tmpfs RAM storage and host Apply
separation. Report host-swap enforcement separately as unavailable. No launch
with requested guarantees downgraded to warnings. Handshake claims alone are
not evidence: deployment validation and adversarial acceptance must back them.

Existing Linux `Template`, warm-pool and sandbox control protocols stay guest
internal. `SCM_RIGHTS`, O_PATH descriptors, pidfds and `/proc/self/fd` paths
cannot cross the VM boundary. Native adapters must expose explicit remote
operations and stream bytes, never pretend remote descriptors are host fds.

## Project transfer and Apply

Development `tools/macos-vm-sync.py` is **not** this production upload API.
The shared strict no-symlink beneath-open primitive is now implemented for
canonical project paths (`spec/fs-beneath.md`), using native kernel enforcement
on macOS 15.5 and Linux. It does not yet implement descriptor-relative capture,
symlink-text handling, manifests, baseline conflicts or host Apply, and does not
replace existing Linux agent symlink-following behavior.
Production transfer uses a bounded, versioned manifest and content digests:

- Open the project root once and traverse descriptor-relative paths. Never
  grant the guest a host pathname it can later dereference.
- Use canonical relative paths; reject absolute paths, `..`, NUL, duplicate
  entries, special devices, sockets and unsupported metadata. Bound path
  depth, entry count, expanded bytes and individual object sizes before
  allocation. Detect case/Unicode collisions for the destination filesystem;
  do not normalize two distinct names into one and overwrite silently.
- Transfer regular-file bytes and symlink *text*, not followed symlink targets.
  Preserve safe modes and executable bits. Do not import external contents,
  ownership, security xattrs, setuid executables or host special-file handles.
  Make unsupported semantics explicit rather than quietly losing them.
- Hash each captured entry. Capture a stable upload snapshot or fail if files
  change during capture. Store a host-side baseline token for conflict checks.
  Guest archives must never be extracted directly into the host project.
- Guest changes remain private until explicit Apply. Diff is bounded metadata
  plus content digests; selected file bytes are fetched separately and checked.
  Apply checks baseline conflicts and destination traversal/symlink races,
  stages regular files on the destination filesystem, and publishes atomically
  per file. Define/report partial multi-file failure; do not claim whole-tree
  atomicity without a transaction mechanism. Preserve current delete/opaque/
  directory-order semantics and ignored-path selection rules.
- A guest cannot choose arbitrary host Apply destinations, issue an implicit
  Apply, or reuse another session's baseline. Re-check selection and current
  authorization on the host, including judged pre/post snapshot operations.

## Process and streaming operations

One bounded framed stream carries typed requests and replies; independent
bounded streams carry stdin/stdout/stderr/PTY data and file bytes. Every
request includes session/incarnation and a monotonically increasing request
identifier. Reject replay, unmatched replies, oversized frames and unsupported
operations. No file descriptors or ambient host environment cross this wire.

Spawn accepts argv, explicit environment, guest-relative cwd and stdio mode.
PTY resize, EOF/half-close, signals, cancellation, exit status and OOM are
separate events. Backpressure must be bounded and cancellation must interrupt
blocked reads/writes. Keep result classification identical for Go and C.

Cancellation/close terminate the entire sandbox cgroup before acknowledging
completion. Channel loss invalidates the incarnation and triggers guest-side
lease expiry and process-tree cleanup; it never triggers host Apply. Reconnect
requires explicit reconciliation; do not silently replay spawn, commit or
Apply. A timed-out mutation has unknown outcome until reconciled, not success.

## Environments, tools and credentials

Linux environment identity, Alpine/Nix selection, commit/rollback, store GC,
load roots and RAM write-behind stay guest-side. Cache identity includes guest
architecture and the existing content-addressed identifiers. Never materialize
Linux environment binaries as runnable Darwin tools. Disk persistence and
guest tmpfs RAM placement remain distinct capabilities.

macOS host executables and absolute host paths cannot become Linux tool
executables merely through path rewriting. Secure VM execution must declare
Linux tool semantics. Existing host-root mode requires an explicit compatibility
decision and tests; do not silently reinterpret an explicitly selected Darwin
host toolchain as the guest root. Explicit `--no-sandbox` remains a separately
warned, native-host mode, never the secure fallback for unsupported operations.

Provider resolution and inference authorization stay on the host. If tools
need inference, expose a session-scoped semantic gateway with bounded requests,
not raw refresh tokens, accounts files or unrestricted host HTTP forwarding.
Do not reuse the management capability as a gateway credential. General network
access and environment downloads need a separately constrained, authenticated
egress service; until implemented, reject requests requiring them in a no-NIC
deployment. Offline cache misses must be actionable errors, not relaxed NAT.

## Implementation and acceptance gates

1. Framing v1 and shared malformed-header vectors are implemented in
   `spec/vm-wire.md`, Go `internal/vmwire` and C `vmwire.c`. Strict sequencing,
   bounded allocation, fragmented input and terminal-error handling are tested.
   Initial typed create/exec/destroy/diff schemas and pure exact local grant
   checks are implemented (`spec/vm-requests.md`). Optional serialized Go/C
   client/server owners now handle bounded create/destroy/diff request/reply
   transport and phase/replay ownership (`spec/vm-replies.md`). Real current-grant
   dispatch, channel lifecycle, credit and cancellation acknowledgement remain
   required before integration; exec is refused and no endpoint is enabled.
   Separate Go/C pinned TLS 1.3 mutual-authentication helpers and bidirectional
   interoperability/rejection tests are implemented (`docs/vm-tls-design.md`).
   Go/C session/incarnation-bound hello readiness helpers now implement exact
   capability/resource agreement, acknowledgement/confirmation and write/abort
   fencing with shared vectors and real-TLS interoperability tests. Trusted
   identity bootstrap, authoritative enforcement probes, broker lease cleanup
   and actual dispatch authorization remain pending. C's optional loop adapter
   now owns handshake readiness/deadline/cancellation and detached transfer;
   `vmready.c` now also schedules bounded hello I/O/deadlines and transfers the
   continuous decoder only after confirmation. Post-ready operation scheduling
   and native frontend wiring of both connection owners remain pending. Go's
   owning `Establish` helper now drives TLS+hello with independent deadlines,
   cancellation/late-callback fencing and continuous stream transfer. Synthetic
   fixture profiles are not proof of deployed isolation.
2. Implement a Linux broker around existing real templates, RAM stores and
   cgroups; prove capability failures occur before spawn/upload side effects.
3. Implement host upload/baseline/Diff/Apply with traversal, Unicode/case,
   symlink-race, conflict and interrupted-publication tests on APFS.
4. Implement private production VM transport/lifecycle and no-NIC deployment;
   test guest-root attempts to access host files/services and management.
5. Connect native Go and C adapters; verify install paths, executable/package
   discovery, auth gateway and full terminal/session behavior on macOS.
6. Exercise concurrent agents, warm pool, snapshots, Diff/Apply, env transactions,
   GC, OOM, pids exhaustion, cancellation, frontend/broker crashes, VM restarts,
   disk-full/offline failures and cleanup. Inspect host files before Apply.
7. Re-run Linux regressions and shared parity, then manual native acceptance.
   Publish measured full deployment overhead and unresolved guarantees. Keep
   the macOS support status incomplete until every required gate is evidenced.
