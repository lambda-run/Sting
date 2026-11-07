# V2 request-only serialized driver audit

Status: the **request-only Go/C owning driver gate** described here is satisfied by
the current evidence. This is not an owning admission exchange, production broker,
VM enforcement, resource authority, channel byte/drain lifecycle or exec. The
persistent macOS/backend goal remains incomplete. All tests use synthetic private
TLS identities and homes; no host credentials, paid calls or public listener exist.

## State machine and authoritative evidence

The only published local results are a refused receipt with exact operation
reference, a permitted receipt with exact reference, terminal rejection, expiry,
or silent cancellation. A receipt is not wire acceptance or dispatch permission.

| State / transition | Required invariant | Evidence |
| --- | --- | --- |
| Readiness -> bound owner | Preserve original v2 TLS/decoder/ledger and private role/binding/agreement; one-use provenance. | Existing readiness/bound-owner gates plus receive constructors check role, version-latched decoder at incoming sequence 2, empty ledger and exact usage. Invalid constructor leaves caller owner unchanged/open. Go clears transferred handle; C privately claims once. |
| Fresh receive armed | Copy trusted grant; validate private binding/contract, target and expiry. Allowed zero means deny-all. Independent five-second cap plus caller/grant deadline. | Go deadline and context tests; C setup/null callback, grant copying and actual cap tests. No configuration can create acceptance or channel storage. |
| Header partial | Retain no application read-ahead; no payload-sized allocation. Continue only within current deadline. | Real one-byte fragmentation, shared EOF transcripts, C TLS read/EOF/AGAIN injection and Go real TLS closure. |
| Header complete | Require v2 request shape/bounds, strictly increasing wire ID and continuous decoder sequence. Consume every admitted wire ID, including policy refusals, independently of accepted-ledger ID. | 3,118 actual owning transcripts per implementation/platform, replay/decrease/after-UINT64_MAX/zero/wrong-sequence cases, preflight oversized/out-of-phase headers and codec mutation controls. Header-only replay fences before payload. |
| Payload partial | Read exactly declared body into one bounded decoder buffer; no extra frame consumption; reject bad read count before use. | Fragmentation/coalescing, body EOF at every offset of a canonical exec request, C zero/error/oversized-count faults. ASan confirms the removed read-count guard produces a stack overflow. |
| Payload complete | Decode canonical v2 operation, exact frame/envelope association, private binding. Hash full canonical bytes for reference. Invalid syntax/binding is terminal. | Full request2 named/boundary/bit/random corpus through real receivers, foreign binding, reference-hash failure and whole-operation golden reference. Go strings and C views are receipt-owned. |
| Policy evaluated | Refusal is local and nonterminal for valid same-binding syntax; permitted is only a current policy snapshot. Neither reserves ledger capacity, sends replies or dispatches. | Deny-all then newer permitted request; target/content/operation/budget policy failures; zero ledger usage after every valid refusal. Four paired policy/replay/binding/terminal-close mutations fail. |
| Final handoff | Clear deadlines/detach watches and timers, join cancellation, recheck expiry before publication. Never publish expired receipt or owner. | Go gated deadline removal and actual cancel/expiry for permitted/refused; C post-reference final clock expiry for both paths. Injected clock proves fencing, not elapsed cap. Callback-time pending free and next receive tests. |
| Successful next receive | Same continuous TLS/decoder; old receipt remains independent; next grant current and copied. | Coalesced requests, C callback-started next receive after actual blocked TLS read, saved receipt/reference comparisons and mutable Go snapshot tests. |
| Terminal failure / cancel | Abort accounting, close raw transport, no receipt/receiver, no remote-cleanup claim; detach before TLS calls and completion. | Corpus terminal cases, fault paths, Go/C callback cancellation and repeated close/cancel tests. |
| Reuse / stale callbacks | Removed watches cannot act on recycled fd; old deadline cannot fire on a new owner. | C fd 3 recycling plus loop survival beyond both old one-second grant deadlines; removing timer cancellation produces confirmed ASan heap-use-after-free. |
| Reference-only refusal retry | Refused ID remains consumed even though accepted-ledger watermark unchanged; no automatic wire refusal. | Refused replay cases after valid prefix and explicit zero ledger usage. No acceptance reply is emitted by this phase. |

## Corpus scope and harness accounting

The owning matrix has **3,118 cases** for each implementation: all 2,797 shared
request2 codec records (named vectors, boundaries, exact max body, bit mutations,
and deterministic random records), all 31 framing vectors, 32 header EOF cuts,
247 payload EOF cuts for the canonical exec request, and 11 explicit replay/
sequence/association/out-of-phase scenarios. Every case uses a fresh authenticated
stream and real owning I/O; malformed cases expect terminal fencing, not a later
resynchronization. Valid cases use deny-all policy and compare the exact reference
while requiring an untouched empty ledger and live transport.

All shards pass:

- Native ASan/UBSan C peer plus Go race: four shards, 41.527/41.714/44.278/44.054 s.
- Linux ASan/UBSan C peer plus Go race: four shards, 19.956/18.280/17.329/17.367 s.
- Native ordinary C peer plus Go race: four shards, 16.328/15.751/15.857/15.858 s.
- Native C TSan plus Go race: sixteen shards, 37.315/38.792/40.940/42.457/
  49.424/53.900/54.940/57.242/56.688/57.284/57.655/59.127/60.503/60.823/
  60.759/63.376 s.

The earlier unsplit sanitizer run timed out at 120 s late in the matrix, and a
four-way TSan attempt timed out at 120 s. Those are recorded as failed aggregate
runs, not passes or protocol faults. Sharding makes completion authoritative; no
per-operation five-second cap was increased. Build targets use four 90-second
shards for ordinary/sanitizer and sixteen 75-second shards for TSan.

## Fault and mutation evidence

- Real empty/header/truncated-body TLS closure and injected header/payload EOF,
  read error, impossible over-report and reference-hash failure.
- Go post-policy deadline-removal gate waits for actual expiry/cancel callback;
  C injects expiry only after reference hashing. Both reject late publication.
- C callback chain synchronizes on a real blocked TLS read, frees pending in the
  callback, immediately starts another receive, then checks old receipt and fd.
- Independent final-handoff-fence mutations fail in Go and C. Missing read-count
  guard and missing old-timer cancellation have explicit ASan failure witnesses.
- Two additional owning-corpus mutations removing envelope reserved-byte and
  frame/request-association validation fail independently in Go and C.
- Twenty focused native/Linux sanitizer/race handoff/callback/timer rounds pass;
  native TSan extended receive gates pass. Corrected build targets pass every
  sanitizer shard natively (55.780/51.789/50.034/54.260 s after baseline/readiness/
  receive2 147.463/79.613/14.743 s) and Linux (19.529/19.969/19.679/19.890 s
  after 137.800/74.220/13.575 s). Ordinary target passes (14.368/14.060/14.052/
  14.164 s after 137.212/73.757/13.748 s). Broad native transport-package race
  passes (99.910 s), and complete guest C test passes, including real sandbox/
  cgroups. An initial shard-loop working-directory bug failed after one shard;
  absolute paths fixed the harness and the complete target was rerun successfully.

## Boundaries and remaining work

- The corpus is a finite shared deterministic set, not a proof against all future
  malformed input. Codec/fuzz coverage complements it; no endpoint is exposed.
- A refusal receipt does not send the separate v2 refusal reply. An accepted wire
  request does not establish peer acceptance, current lease or resource authority.
- The request-only phase deliberately rejects data/credit/EOF/drained/cancel/reply
  frames; it is not a multiplexed production connection owner.
- Current resource/lease postconditions, independent cleanup, release/reuse and
  host no-swap enforcement remain separate gates.
- Next: connection-bound immutable admission agreement, full-write and peer-
  confirmation fencing, client outstanding-admission/reply replay ownership,
  bounded byte/delivery/drain owners and actual authorized resource dispatch.
