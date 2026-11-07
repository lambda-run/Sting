# V2 readiness ownership audit

Status: the **serialized TLS/hello readiness driver** gate is satisfied by the
evidence below. This is not completion of the macOS backend or persistent goal.
No v2 operation owner, session admission, endpoint, dispatch or exec is enabled.
Evidence uses private synthetic identities and profiles, not enforcement claims.

## Requirements and evidence

| Requirement | Authoritative implementation and checks |
| --- | --- |
| Explicit authenticated v2 transport, no fallback | Go `Establish2` calls `AuthenticatedTLS2`; C `st_vmready2_start` requires authenticated fd, protocol 2 and matching immutable TLS role. `TestEstablish2ConfigurationAndVersion`, `TestTLSInteropReady2Admission` and existing v2 authentication matrices reject v1, pre-authentication, invalid profile and role reassignment before hello I/O. |
| Expected binding, exact supported profile and fresh nonces | `hello2.go` / `vmhello2.c` copy inputs and enforce binding, nonce, phase and exact sandbox/window agreement. `ready2.go` uses `crypto/rand`; `vmready2.c` uses `st_random_bytes`. Both-role freshness tests, shared vectors and actual TLS malformed transcripts cover changed identifiers/agreements and failed randomness. A current trusted profile still must come from a future bootstrap/probe owner. |
| Continuous v2 framing, bounded hello reads | Go uses one `Decoder2` and pre-payload header policy; C retains one version-2-latched decoder and fixed header/payload buffers. Both reject wrong version/kind/size before payload read/allocation. Real TLS fragmentation, coalescing and application-frame tests retain client 3/server 2 outgoing sequence and the original incoming counters. |
| Full-write confirmation, no premature readiness | Both models stage then commit only after complete error-free writes; C server receives the full confirmation before ready. Scripted short/error/impossible writes and actual TLS EOF at partial header/payload/final-byte boundaries reject readiness. The local client commit is not proof the remote side accepted its confirmation. |
| Original independent hello cap and caller cancellation | Both owners initialize a separate five-second hello deadline once. Go also honors parent context and joins/disarms its close callback; C serializes cancellation on its owning loop, detaches watch/timer and suppresses completion. Actual phase-specific read/write stalls and real caps pass; C final completion independently checks expiry. Injected post-commit clock advance tests that last fence, not real elapsed time. |
| Final-confirmation pressure | `TestEstablish2TLSWritePressure` saturates the actual UNIX socket at Go's offer/ACK/confirmation TLS writes, then delegates to the real connection. `TestTLSInteropReady2FinalConfirmation` uses a narrow C shim to saturate only at confirmation; real OpenSSL WANT_WRITE and a registered write watch must be observed. Server cancellation is armed only after the full ACK and a read watch for confirmation. Both C cases test cancellation and the original real cap. |
| Cleanup before handoff/callback, no revival | Go deadline setup/clear faults and gated in-flight cancellation over real TLS publish no stream. C callback-side free, retained handles, repeated cancel, fd 3 reuse and waits beyond the original timer reject stale callbacks. C cancel/free do not own a successfully transferred stream. |
| Private one-use provenance | Go `ReadyStream2.take` checks private binding/role/agreement, original connection/decoder, untouched counters and a shared consumed token. C private claim checks original stream address, TLS role/version, exact agreement and pristine decoder state; copied structs and repeated claims fail with unchanged outputs. Tests exercise default, copied, changed, reset, advanced and wrong-role metadata. |
| Signal ownership | C real write-shutdown/OpenSSL errors preserve SIGPIPE handler, mask and caller-owned pending signal in both roles, including fatal default disposition. Native/Linux sanitizer and native TSan checks pass; removing Darwin SIGPIPE protection is mutation-rejected. |

The C audit found a missing TLS-role setup binding. TLS now stores its immutable
local role; `st_vmtls_role` reports client/server only after authentication. Both
C readiness versions reject mismatched role at setup and claim, without changing
their signatures or valid transcripts. Removing either setup gate is independently
rejected by both-role actual TLS tests.

## Evidence boundaries

- Socket-pressure fixtures deliberately write raw junk after authentication to
  reach EAGAIN. They prove transport pressure handling, **not** a valid successful
  TLS transcript. Observing shims delegate real SSL calls; they do not fabricate
  WANT_WRITE. A falsely unsaturated final write is mutation-rejected.
- C phase-specific cancellation starts only after observing the intended blocked
  watch. Earlier initial-offer/ACK pressure cancellation alone did not prove this.
- APIs require serialized ownership and relinquishing aliases. They do not make
  concurrent local mutation, use-after-transfer or dangling C pointers safe.
- Readiness is copied negotiated metadata and authenticated stream provenance,
  not VM attestation, a current lease, allocation, remote processing/drain proof,
  cleanup postconditions or host Apply authority.

## Final regression evidence

- Native/Linux sanitizer/Go-race final-phase and admission checks pass three
  repeated rounds. Native C TSan/Go-race final-phase/fault/expiry gate passes
  (24.877 s). Strict Darwin ARM64/x86-64/Linux C, Clang analysis and Go vet/style
  pass for the role-binding changes.
- Full native transport race with every C sanitizer/differential/fault peer
  passes (294.371 s), using a 360-second aggregate allowance for the expanded
  suite. Required interop/readiness watchdogs remain 180/90 seconds, and all
  individual protocol caps remain five seconds.
- That native full run precedes two subsequent **fixture-only** corrections:
  terminal output now waits for its actual drain callback with a bounded watchdog
  and deliberately delayed capture (the old 20 ms guess is mutation-rejected);
  the caller-deadline fixture uses v1's one-second TLS+hello budget and explicitly
  bounds caller-deadline elapsed time. Ten native/Linux sanitizer drain rounds
  and ten native/Linux caller-deadline race rounds pass after these corrections.
- Final source-stable guest `make check` passes: complete applications/suites,
  ordinary interop (137.773 s), readiness (74.005 s), auth proof, real Linux
  sandbox/cgroups and parity. Earlier full attempts stopping on the 20 ms drain
  guess and the 100 ms caller-budget assumption are failures, not passing evidence.
- Historical unavailable Alpine re-fetch remains explicitly skipped; remote CI
  is unexecuted. A GCC sanitizer-build warning in `bash/parse.c:p_pos_err`
  (`-Wformat-truncation`, possible null format) was separately tracked and is now
  resolved by checked parser diagnostic formatting with focused strict/sanitizer/
  differential tests (see `todo.md`). That later parser change is not part of the
  294.371-second native readiness result. Its final guest aggregate check hit a
  900-second limit late in conformance; the completed test/auth prefix and a
  separate passing final `make conformance` are recorded explicitly in `todo.md`.

Follow-up: `ChannelSession2` / `st_vmchannels2` now bind exactly one ledger to the
private one-use readiness claim and negotiated profile
(`spec/vm-channel-admission.md`). Non-consuming inspection preserves caller
ownership on constructor rejection; success retains the same connection/decoder.
Step failure closes transport, while Close retains failed reservation snapshots.
Actual both-role TLS/interop, repeat/default/mutated provenance, negotiated limits,
decoder continuity, callback/context detachment and C fd-reuse checks pass on
native/Linux sanitizer/race gates; native TSan and five independent Go/C negative
controls pass. This remains accounting plus stream ownership, not request dispatch.

Typed channel proposals and operation envelope codecs now exist separately in
`spec/vm-channel-plan2.md` and `spec/vm-requests2.md`, without a production caller.
Exact operation references and v2 accept/refuse codecs now exist separately in
`spec/vm-admission-replies2.md`, still without a production I/O caller.
The request-only owner in `spec/vm-receive2.md` now consumes wire request IDs,
including policy refusals, separately from accepted-ledger IDs. Its request-only
serialized corpus/state audit is complete in `docs/vm-receive2-audit.md`; that
does not complete admission/channel/resource integration.
Next gate: connection-bound immutable
admission agreement with full-write/peer-confirmation fencing; then transport-bound
byte/drain ownership and resource authorization/lifecycle.
Production no-NIC VM bootstrap/probes/transport and host memory guarantees remain
separate requirements. Do not enable exec from this readiness audit.
