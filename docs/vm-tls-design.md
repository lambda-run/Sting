# Broker transport authentication: implementation status

**Go/C helpers and cross-language tests are implemented; trusted bootstrap and
broker integration are pending. This is not an accepted macOS execution backend.** Framing remains
separate (`spec/vm-wire.md`); the codec cannot authorize any operation.

## Transport policy

Use standard TLS, not a custom challenge/MAC protocol. The Go helper in
`impl/go/internal/vmwire/tls.go` owns the supplied connection and returns a
TLS connection only after its local handshake succeeds. Failure closes the
connection. A caller cancellation, caller deadline or five-second handshake
cap interrupts stalled I/O. No background broker endpoint is enabled by this
helper. C's distinct `src/vmtls.c` context enforces the same peer policy and
does not reuse the HTTP client's system-root configuration.

The C API is nonblocking and takes ownership of the supplied descriptor,
including configuration failures. It makes the descriptor CLOEXEC and refuses
application I/O until its own handshake succeeds. Its owner must serialize
calls, schedule the exposed monotonic five-second deadline while pending,
invoke the handshake step on expiry, and cancel the timer on success. A dormant
C object cannot enforce its own timeout. The optional `vmtls_loop.c` adapter now
owns readiness registration, the real loop deadline and cancellation. Actual
broker lease teardown remains integration work. Remove loop registrations before
freeing a low-level object. C uses per-socket SIGPIPE suppression on Darwin and a temporary,
restored thread mask around OpenSSL calls on Linux, not a global signal handler.

`st_vmtls_start` takes ownership of an unregistered descriptor and consumes the
identity inputs during construction. Its completion is asynchronous on the
owning loop, exactly once for an accepted pending handshake unless cancelled.
It removes the watch before each low-level step (which may close the fd on
failure), then registers only the requested read/write direction. Success
detaches the deadline/watch and transfers authenticated TLS ownership to the
callback; rejection/expiry closes it before reporting a bounded result enum.
The callback may free its pending handle. Cancelling a pending handle removes
all callbacks and closes it silently; cancelling a completed handle does not
close the transferred TLS connection. Free/cancel pending handles before loop
teardown. This adapter does not implement hello I/O, post-auth deadlines,
operation queues or lease/resource cleanup.

The configuration is internal, so callers cannot weaken it after construction:

- TLS 1.3 only; no renegotiation, session tickets/resumption, or early data.
- Mutual certificate verification. Each side gets a new private trust pool
  containing only the bootstrapped peer certificate, **never system CA roots**.
- Additionally pin SHA-256 of the exact peer leaf DER with a constant-time
  comparison. A chain-valid replacement certificate is not the pinned peer.
- Check the explicit peer name in both directions, including client names on
  the server. Names must be canonical lowercase ASCII DNS names with nonempty
  labels of at most 63 bytes, total at most 253 bytes; no wildcard input,
  uppercase, trailing dot, IP literals, empty labels or leading/trailing hyphens.
- Require ALPN exactly `sting-vmwire/1`. Reject unrelated HTTP or unnamed TLS
  traffic, even when its certificate would otherwise be trusted. Explicit v2
  helpers below instead pin only `sting-vmwire/2`; existing APIs stay v1-only.
- Local identity is one certificate with its matching unencrypted private key;
  peer input is exactly one certificate. Each PEM input is bounded to 64 KiB,
  without extra bundles, PEM headers, leading garbage or trailing data other
  than ASCII whitespace. Encrypted keys are rejected without prompting on stdin.
- Keep certificate/key/peer parsing failures generic. Do not echo private key
  material or peer-supplied certificate names into diagnostics. Default Go
  formatting of the identity struct is redacted, including `%#v` and JSON.

The production bootstrap must supply fresh session/incarnation-bound identities
and exact public peer certificates over a separately trusted channel. Private
keys cannot be put in tool argv, environment variables, project files or logs.
That bootstrap, identity lifetime, renewal, private-file permissions and
incarnation reconciliation are **not implemented** by this transport helper.
Do not obtain the expected peer certificate from the unverified TLS endpoint.

## Explicit v2 transport selection

Go `AuthenticatedTLS2`, C `st_vmtls2_new` and the owning loop adapter
`st_vmtls2_start` explicitly select ALPN **`sting-vmwire/2`**. They retain the
same TLS-1.3-only private trust pool, exact leaf pin, peer-name/PEM checks,
resumption prohibition, descriptor/connection ownership, handshake deadlines,
cancellation and error redaction as v1. There is no caller-controlled ALPN list,
auto-detection, retry or fallback. Opposite-version and missing/foreign ALPN
fail before an authenticated application transport is handed off.

The C object's immutable local protocol pin is reported by `st_vmtls_protocol`
only after authentication (1/2), otherwise zero. Its server ALPN callback uses
that object's expected static pin, and a separate post-handshake check requires
the exact negotiated ALPN even when the peer sent no extension. Private bootstrap
identity inputs do not get to choose a different protocol through peer bytes.

These helpers authenticate transport only. Existing Go `Establish` and C hello
drivers remain v1-only; `st_vmready_start` consumes/closes and rejects a v2 TLS
object before any hello I/O. A separate local v2 hello/capability/channel-budget
codec and negotiator is implemented (`spec/vm-hello2.md`). Go `Establish2` now owns
the corresponding v2 TLS/hello I/O and continuous decoder transfer; C
`st_vmready2_start` now supplies the separate v2 hello owner over authenticated
TLS2, with immutable authenticated role matching required by both C readiness
versions. Actual Go↔C readiness lifecycle checks and the serialized driver audit
pass (`docs/vm-ready2-audit.md`); admission/operation integration remains pending.
Neither v2 TLS authentication nor local v2 framing/
window models enable an endpoint, channel dispatcher, sandbox execution or host
Apply. Do not send v2 frames through a v1 authenticated/ready stream.

Native/Linux ARM64 Go-race and actual C ASan/UBSan interoperability verify both
roles with low-level and owning-loop v2 selection, v2 framing, cross-version
rejection, wrong/expired identities and v1 hello refusal. Deliberately permissive
standard-TLS fixture peers verify C independently rejects missing/foreign ALPN,
TLS 1.2 and missing peer certificates; the fixture must not reject empty ALPN
on C's behalf. Real cancellation/deadline/cap, retained handles, removed timers,
fd reuse, SIGPIPE restoration, pre-auth use, concurrent construction and invalid
configuration checks pass. Twenty fast rounds pass per platform, native TSan
passes, and independent factory-selection/post-handshake-ALPN/v1-adoption
mutations fail. Full native transport race, ordinary interop and combined TSan,
plus final guest `make check` and sanitizer interop pass. Remote CI is unexecuted.

## Authentication is not session readiness

TLS 1.3 client handshake completion can precede the server's final client-
certificate decision. The client having authenticated the server does not prove
that the server accepted the client. The server must never expose application
dispatch until its own mutual-authentication handshake succeeds. Both sides
must then complete the explicit session/incarnation/capability hello, including
an authenticated readiness acknowledgement, before operations are permitted.
Failure, EOF or timeout is not a successful acknowledgement.

Go `hello.go` and C `vmhello.c` now implement that readiness exchange, with
the normative layout and sequence rules in `spec/vm-wire.md`. The server checks
the expected session/incarnation and locally supplied capability/resource
budget; the client rejects any changed grant. Readiness requires the three-phase
offer/acknowledgement/confirmation transcript. Outgoing frames are staged until
their full write commits; abort fences late completions. A framing decoder must
remain alive across negotiation and subsequent operations, never restart its
sequence at readiness. Owners must impose negotiation deadlines and close on
EOF, cancellation or write failure.

C `vmready.c` now supplies an owning loop driver for this exchange after local
TLS authentication. `st_vmready_start` consumes the authenticated TLS object,
copies the expected binding/profile, generates an OS-random nonce and schedules
a separate five-second hello deadline. Its receive state buffers exactly one
32-byte header and one 128-byte payload, rejecting non-hello/wrong-sized headers
before decoder allocation. It retains outgoing bytes across nonblocking retries
and commits only complete frame writes. It drains TLS-buffered plaintext until
AGAIN or protocol completion, rather than waiting for a new kernel-read event
while plaintext may already be buffered inside TLS.

Success transfers `st_vmready_stream` with the same inbound decoder, negotiated
agreement and first outgoing application sequence (client 3/server 2). It reads
no application bytes ahead of confirmation. All watches/timers detach before
completion; failure/expiry closes the stream, and silent cancellation aborts
the negotiator before cleanup. Pending handles must be freed before loop
teardown; a completion callback may free its handle. This driver does not add
operation schemas, application I/O scheduling/backpressure, post-ready deadlines,
lease cleanup or a production bootstrap/probe provider.

Go `ready.go` now provides `Establish`: it consumes the raw connection, validates
the expected binding/profile, generates a fresh OS-random nonce, authenticates
pinned mutual TLS, then drives hello with a separate five-second cap and the
earlier caller deadline. A phase-specific decoder policy rejects non-hello or
wrong-sized headers before payload allocation/read without resetting sequence
state. Full-write commits and confirmation govern readiness. Failure aborts the
negotiator and closes the raw socket (without a blocking TLS close_notify).
Cancellation interrupts blocked I/O; its callback is disarmed/joined before
handoff, so it cannot later close a transferred connection. Deadline-clear
failure or cancellation racing confirmation never publishes a stream. Success
returns the TLS connection, continuous decoder, exact agreement and next outgoing
sequence, with negotiation deadlines removed. Later cancellation of the old
context does not own that transferred connection. Both Go/C owners remain
unwired to native frontend dispatch and trusted VM bootstrap/enforcement probes.

These helpers do not discover or attest capabilities. Production profiles must
come from authoritative enforcement probes and trusted bootstrap. Test fixtures
use synthetic profiles and fixed expected bindings with OS-random nonces, not
actual VM guarantees. In particular the current development VM cannot offer
no-NIC isolation or host no-swap. No production operation dispatcher is enabled.

Initial typed create/exec/destroy/diff payload codecs and pure local binding/
target/content-grant checks are now available (`spec/vm-requests.md`). They are
now connected to an optional Go owning request-only receive phase, consuming a
server stream exactly once and bounding I/O by an expiring trusted grant, caller
context and five-second cap. The matching C loop owner now retains private
readiness provenance, owns watches/timers, returns independent operation-owned
payloads and detaches before callback-safe handoff/cancellation. Both are optional
request-only phases, not enabled endpoints. Post-ready dispatch must still obtain
current trusted grants and enforce target/channel/lease lifecycle; receive/local-
policy checks do not implement attestation or completion.

Peer authentication does not attest VM kernel/configuration, enforce no-NIC
deployment, authorize project transfer or Apply, establish host no-swap, or
implement bounded channel queues. Those are separate acceptance gates in
`docs/macos-backend-design.md` and `todo.md`.

## Evidence and remaining work

The Go owner passes macOS/Linux ARM64 Go race tests for Go↔Go TLS readiness, exact agreement,
continuous request/reply sequences, removed deadlines and cancellation disarmed
after transfer. Both roles generate fresh nonzero nonces across connections.
Tests cover the actual independent five-second hello expiry, earlier caller
deadline, pre-cancelled/configuration failures and owned-socket closure. Scripted
I/O covers one-byte/zero-progress writes, private read/write/deadline errors,
deadline-clear failure, truncation and header rejection before payload read.
Deterministic blocked-read/confirmation-write, cancellation-after-confirmation
and gated in-flight-callback tests prove terminal abort/cleanup before return.
Twenty race-enabled rounds of the fast owner/hello cases pass on both platforms;
vet/style pass. Real Go `Establish`↔C TLS+hello loop adapters pass in both roles under Go
race detection and C ASan/UBSan, including continuous application bytes after
handoff and rejection of wrong binding, unsupported host no-swap, wrong identity
and pre-cancelled establishment, including ten additional sanitizer/race rounds
per platform on the final owner implementation. The final full guest `make check`
passes with both owners, complete auth proof, real sandbox/cgroups and parity;
the historical Alpine re-fetch skip remains. Fixture profiles remain synthetic.

Native macOS and Linux ARM64 readiness-loop tests pass under Go race detection and C ASan/UBSan in
both C roles, including exact agreement, rejection of wrong bindings/grants,
unavailable host no-swap, pre-auth use and requests before hello. They cover
partial confirmation, cancellation, idle expiry, free-from-completion,
completed-handle cancellation without closing the transferred stream, keeping
the loop alive past a removed hello timer, and application request/reply across
the transferred decoder. Byte-by-byte TLS records plus a final confirmation byte
coalesced with an application request prove buffered data is neither stranded
nor consumed ahead of readiness. Header-only oversized, wrong-kind and replay
cases reject without waiting for payload/expiry. Ten additional native
race/ASan/UBSan rounds of the fast rejection/fragmentation cases pass; Clang
static analysis, Go vet and the no-inline-if-error checker pass. The final
completed-handle/data-transfer/fragmentation cases also pass ten race/ASan/UBSan
rounds on Linux ARM64 and three native C ThreadSanitizer rounds. Full guest
`make check` passes with `vmready.c` compiled into the application and readiness
interop in root conformance, including auth proof, real sandbox/cgroups and
shared parity. The historical unavailable Alpine re-fetch remains an explicit skip.

Native macOS and Linux ARM64 tests exercise real local TLS connections and
framed application bytes. Coverage includes mutual pinned success, wrong
server/client pins, expired server/client identities, a missing client
certificate, TLS 1.2 downgrade, wrong/missing ALPN, strict key/config parsing,
redaction, connection closure on configuration error, cancellation during a
started handshake and a stalled-peer deadline. A direct verification-hook test
also proves a different chain-valid leaf cannot bypass the exact pin.

Go/C private-socketpair tests pass in both client/server directions on macOS
and Linux ARM64. They include directly trusted non-self-signed leaves and
rejection of chain-valid, CA-signed replacement certificates that do not match
the exact leaf pin. They also cover pre-auth read/write rejection, owned-fd
closure, a scheduled C handshake expiry, peer resets with unchanged SIGPIPE
handler/mask, and eight concurrent C initializers. The fixture child inherits
no host credentials, proxy or SSH-agent environment and runs with deliberately
invalid ambient CA paths. Certificates/keys are generated locally for tests.

Readiness composition also passes on macOS and Linux ARM64 in both Go/C roles,
under Go race detection and C ASan/UBSan. It rejects wrong incarnation, unsupported
host no-swap, altered grants, requests before hello and incomplete confirmation.
The 26 shared payload vectors and state tests cover canonical encoding, bounded
resources, phase/replay failures and write-commit ordering. Native tests exercise
abort in every phase (including after readiness); the same phase-abort tests
also pass on Linux ARM64. Both implementations test continuous decoder sequences
across hello into request/reply (3/2), rejecting subsequent replay without reset.
Go codec fuzzing passed over 6.8 million inputs without accepting a noncanonical
payload.

Native macOS and Linux ARM64 real-loop tests exercise both C client/server roles, rejected and already-
disconnected peers, malformed configuration, idle five-second expiry, cancellation
before dispatch and while waiting, freeing from completion, and cancelling a
completed handle without invalidating transferred TLS. The loop remains alive
beyond removed deadlines after success/cancellation, with fd-number reuse after
cancellation. These pass with Go race detection and C ASan/UBSan; no polling
driver enforces the new adapter's deadlines. The full Linux ARM64 `make check`
also passes with the adapter compiled into the C application and the real-loop
tests required by root interop/conformance; the historical Alpine re-fetch skip
remains unchanged.

```sh
make test-vmtls-interop
make test-vmtls-interop-sanitize
# Native macOS: ThreadSanitizer on the concurrent C initialization case
make test-vmtls-interop-thread
```

These run Go race detection and the actual C implementation; the sanitizer
variant uses ASan/UBSan. Root `test` and `conformance` require ordinary interop;
CI adds sanitizer coverage. Standalone Go-only unit tests explicitly skip the
opt-in C tests without `STING_VMTLS_TEST_PEER`; that is not interop acceptance.
The full Linux ARM64 `make check` passes, including the transport and hello gates,
auth lifecycle, real sandbox/cgroup tests and parity. One unavailable historical
Alpine package re-fetch still skips. C HTTP TLS remains a **separate policy**.
