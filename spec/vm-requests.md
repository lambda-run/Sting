# VM broker request schemas v1

Explicit v2 operation envelopes with mandatory typed exec proposals are separately
specified in `vm-requests2.md`. They do not change these v1 payloads or APIs.

These typed payload codecs and local-policy checks are implemented in Go/C.
**No production endpoint or dispatcher is enabled.** Trusted identity bootstrap,
enforcement probes, ready-session/target ownership, request replay tracking,
channel credit, replies, cancellation acknowledgement and lease cleanup remain
required before use. Valid syntax is neither attestation nor completed work.

Use only in a request-reading phase after pinned TLS and completed readiness
(`vm-wire.md`). Preserve the same continuous framing decoder and sequences.
`CheckRequestHeader` / `st_vmrequest_header` reject before payload allocation:
kind must be request, request ID/sequence nonzero, channel zero, payload length
64..131136. The enclosing stream owner must additionally reject replay/skips and
unmatched operations, rather than resetting the decoder or trusting an ID.

## Common prefix

Every payload is a 64-byte prefix followed by exactly its declared body length.
Unsigned integers are big-endian; no native structs, pointers, file descriptors,
JSON keys or implicit host-path/ambient-environment capabilities are transmitted.

| Offset | Bytes | Field |
| --- | --- | --- |
| 0 | 1 | schema, exactly 1 |
| 1 | 1 | operation: create 1, exec 2, destroy 3, diff 4, commit 5, load 6, list 7, manage 8 |
| 2 | 2 | reserved zero |
| 4 | 4 | body length, exact |
| 8 | 16 | session, nonzero |
| 24 | 16 | guest incarnation, nonzero |
| 40 | 16 | opaque sandbox target, nonzero |
| 56 | 8 | reserved zero |

Bindings and targets must be expected local grants, never adopted from the
request. Unknown operations (including any attempted host Apply), flags,
reserved bytes, truncation, trailing bytes and noncanonical representations fail.
All codec/policy errors are generic and do not interpolate payload strings.

## Create (body exactly 96 bytes)

| Body offset | Bytes | Field |
| --- | --- | --- |
| 0 | 32 | nonzero project snapshot identifier |
| 32 | 32 | nonzero Linux environment identifier |
| 64 | 8 | exact capabilities from readiness |
| 72 | 8 | exact per-sandbox memory bytes |
| 80 | 4 | exact pids limit |
| 84 | 12 | reserved zero |

Identifiers are opaque content selectors, not paths or proof that the caller
owns a global cache object. The owner resolves them only from this session's
authorized, leased project/environment records. Contract syntax/ranges match
hello: mandatory isolation bits, no unknown bits, memory 1..INT64_MAX and pids
1..4096. Recognizing the host-no-swap bit does not make it an available guarantee.
The policy checker requires exact content identifiers and negotiated contract;
there is no implicit smaller/larger grant or default environment.

## Exec (body at most 131072 bytes)

| Body offset | Bytes | Field |
| --- | --- | --- |
| 0 | 4 | stdin channel, nonzero |
| 4 | 4 | stdout channel, nonzero and different from stdin |
| 8 | 4 | stderr channel (see mode) |
| 12 | 1 | mode: pipes 0, PTY 1 |
| 13 | 3 | reserved zero |
| 16 | 2 | PTY rows |
| 18 | 2 | PTY columns |
| 20 | 2 | argc, 1..256 |
| 22 | 2 | environment entry count, 0..256 |
| 24 | 2 | cwd byte length, 0..4096 |
| 26 | 2 | reserved zero |
| 28 | variable | cwd bytes, then argv, then environment entries |

Pipe mode requires three distinct nonzero channels and zero rows/columns. PTY
mode requires stderr channel zero (merged output), with rows/columns 1..4096.
Channel allocation, exclusivity, credit, EOF and session/request association
must be checked by the actual channel owner; numeric syntax is not an open grant.

Cwd is guest-relative: empty means the sandbox root. Otherwise it has 1..64
nonempty components, each 1..255 bytes, no leading/trailing/doubled slash, `.` or
`..`. This lexical check is not filesystem confinement or symlink policy; real
guest-relative resolution and namespace/root enforcement remain mandatory.

Each argv item is a uint32 byte length followed by bytes (0..32768), with a
nonempty first item. Each environment entry is uint16 name length, uint16 value
length, then name/value bytes. Names are 1..255 ASCII bytes matching
`[A-Za-z_][A-Za-z0-9_]*`, strictly byte-sorted and unique. Values are 0..32768
bytes. All strings reject NUL. Non-UTF-8 Linux bytes and empty non-first arguments
are preserved; nothing is silently normalized or converted into a host path.
Lengths/counts and minimum remaining bytes are checked before constructing
bounded arrays, and the full body cap includes every field/string/length prefix.

Environment is explicit, not merged with host, broker or provider state. The
dispatch/policy owner must enforce reserved credential/management variables and
network/command policy; syntax validation cannot detect arbitrary secret values.
Darwin tools, host roots and host executable paths are not transparently mapped
to Linux semantics. Unsupported behavior fails before launching work.
Resolve argv[0]/PATH only inside the guest sandbox using its explicit execution
environment, never with a host/broker PATH lookup before sandbox entry.

## Destroy and Diff

Destroy has an empty body. A valid request does not mean the process tree has
stopped or resources/leases have been released: success needs the real cgroup
owner and an explicit reply after cleanup.

Diff has exactly one nonzero 32-byte baseline selector. It must match the local
target's granted baseline, not an arbitrary global snapshot. Initial fixed Diff
reply claims are described in `vm-replies.md`; manifest encoding, bounded
metadata/content fetching and explicit conflict-safe host Apply remain separate
work. There is deliberately no guest-initiated Apply operation here.

## Commit and Load (body 3..257 bytes)

Commit snapshots the target's effective workspace into the broker's named env
`envs/<name>`; Load selects it back. The body is a uint16 byte
length followed by an env ref name: 1..255 bytes of `[A-Za-z0-9._-]`, never
leading `.` — a plain directory name the broker maps under its envs root, not a
host path. Commit preserves a replaced env as that env's previous generation
for rollback.

Load is marker-aware: an env carrying `envs/<name>/.sting-rootfs` is a rootfs
env. Loading one records it pending for the target instead of copying it, and
the next Create runs the target env-mode — the env tree becomes the sandbox
root (an overlay lower beneath the broker's identity layer, with the sandbox
tmpfs as the writable upper) and the target's fresh workspace is bound at its
real path inside it. An unmarked env keeps the snapshot semantics: its tree is
copied into `ws-<target>` and Create runs the ordinary workspace sandbox.
Create consumes the pending selection only on success, so a failed create can
be retried env-mode; Destroy and a later Load clear it. `env build` writes the
marker at install; `env commit` leaves workspace snapshots unmarked.

## List and Manage (list empty; manage 1..515 bytes)

List has an empty body, like Destroy. It returns the broker's named env
snapshots — names, sizes, file counts, mtimes and integrity problems — in a
result document bound by the reply's manifest digest and read back through a
provisioning exec, exactly like the diff sidecar.

Manage carries one action byte and its env ref operands:

| Body offset | Bytes | Field |
| --- | --- | --- |
| 0 | 1 | action: stat 1, diff 2, gc 3, rollback 4 |
| 1 | 2 | first env ref name length (stat, diff, rollback) |
| 3 | variable | first env ref name, then (diff only) uint16 length + second name |

Stat and rollback take exactly one name; gc takes none (body is the action byte
alone); diff takes exactly two. Action names follow the same env ref grammar as
commit/load. The result document rides the same manifest-bound sidecar channel
as List.

## Local policy check and ownership

`BrokerRequest.Check` / `st_vmrequest_check` take trusted policy containing the
exact binding, target, known operation allow-mask (bit operation-1), contract and
content grants. Zero/default or wrong binding/target/operation grants fail.
Create requires exact project/environment/contract; Diff requires exact baseline.
The checker is pure: repeated checks do not reserve a target, allocate channels,
track request IDs, discover ownership, attest limits or execute anything. The
actual authenticated dispatcher must obtain current local grants, enforce
creation/execution/destroy lifecycle and fence expired/disconnected incarnations.

Go decoded strings own their bytes. C decoding allocates nothing and returns
views into an immutable payload, with fixed 256-item arrays. Views into a framing
decoder expire on its next feed/free. Copy into bounded operation-owned storage
before asynchronous work. C decode output and encoding buffers are untouched on
error; encoders validate before allocating/appending. Shared vectors are in
`vectors/vm-request.tsv`, including canonical exact bytes, malformed payloads,
Linux byte-string preservation and size/geometry/content boundaries.

## Owning Go request-only receive phase

`NewRequestReceiver` consumes an unmodified server-side `ReadyStream` from
`Establish`. A private shared one-use token rejects manufactured readiness and
copied/reused stream values. Callers must relinquish all connection/decoder
aliases and serialize receiver methods. The trusted binding/contract and raw
connection are retained privately by establishment, not reconstructed from
mutable public metadata. Client streams or a decoder already advanced past the
hello confirmation cannot enter this phase.

`Next` requires a caller-supplied current `RequestGrant` for the expected target:
an exact policy plus a nonzero absolute expiry. No lookup or authority is derived
from received fields. It reads exactly one frame with the continuous decoder,
validates the request header before allocation/read, rejects nonincreasing
request IDs (gaps allowed, no wrapping), decodes, and checks the trusted policy.
All returned strings own their bytes across subsequent receives and close.

The earliest of grant expiry, caller deadline and a five-second per-call cap
bounds I/O. Cancellation closes the raw connection, not blocking TLS
close_notify. Successful completion clears the receive deadline and disarms/
joins its cancellation callback before publishing a result, then rechecks time.
Any error is terminal: no partial result, transport closed, no decoder reuse.
`Close` is idempotent. It is not a concurrent interrupt API; use the context.

This phase cannot send replies or multiplex data/cancel frames. No endpoint,
dispatch, channel credit, dynamic revocation, idle lease expiry or resource
cleanup is implemented by it. A grant is only a trusted time-bounded snapshot;
the future lifecycle/dispatcher owner must revalidate current authority before
using a returned request.

## Owning C request-only receive phase

`st_vmreceive_new` consumes a server stream minted by `st_vmready_start` on
success, not on rejection. The readiness owner retains private trusted binding,
agreement, role and original stream/TLS identity. Claiming rejects manufactured
zero state, live shallow copies, reused claims or a decoder advanced beyond the
hello confirmation. C callers must relinquish all aliases and must never reuse
a transferred/freed pointer; these checks cannot make dangling C pointers safe.

`st_vmreceive_start` takes receiver ownership even on setup failure. It copies
the supplied trusted expected-target `st_vmreceive_grant`, whose mandatory
expiry is an absolute monotonic `st_mono_ns()` timestamp. An optional absolute
caller deadline and the five-second cap further bound this receive. Invalid
configuration closes/frees the receiver and returns NULL without a callback.
An already-expired otherwise valid grant completes asynchronously as expired.

The pending owner registers real loop watches/timers and stages only the header
before semantic/ID checks and framing allocation. It reads no more plaintext
than the current frame requires, preserves the hello decoder's sequence, and
rejects nonincreasing request IDs (gaps allowed, no wrapping). A zero-delay
initial timer also drives already-buffered TLS bytes, without waiting for new
kernel readability. Loop callbacks and all owner operations are serialized.

Success copies the bounded frame into one independent `st_vmreceived`
allocation, decodes its views against that owned payload, checks the trusted
policy, and rechecks time before handoff. Views remain valid across the next
receive and transport cleanup, until `st_vmreceived_free`. Do not mutate the
payload or retain views after freeing it. There are no internal operation queues.

Watches/timers detach before completion, which may free the pending handle,
free returned objects or start another receive immediately. Success transfers
receiver and request. Any receive failure/expiry closes/frees the receiver and
returns neither object; cancellation silently detaches and closes/frees without
completion. Cancel is idempotent while the pending handle remains live; free
pending before loop teardown. TLS cleanup closes raw transport without a
potentially blocking close_notify. As with Go, this is not a dispatcher, channel
manager, dynamic revocation mechanism, idle lease expiry or resource cleanup.
