# VM channel window plans (local owning primitive)

Status: implemented local Go/C accounting only. **No channel wire protocol,
transport dispatcher, payload storage, current lease authority or exec enabled.**
This is not an alternative to trusted bootstrap, enforcement probes or resource
cleanup. The plan is trusted local input, not an unsolicited peer channel-open.

`ChannelWindows` / `st_vmwindows` copies one exact session/incarnation, target,
nonzero request ID and fixed list of nonzero channel IDs, local directions and
capacities. Missing/zero association, duplicate channel IDs (even in different
directions), unknown directions and default/empty plans fail. The constructor
either creates the entire plan or returns no owner; no partial plan escapes.
No mutable window pointers or borrowed plan/association views escape.

One plan has explicit bounds:

- 1..64 channels; each local direction is receive (1) or send (2).
- Each channel capacity is 1..1048576 bytes, initially granting zero credit.
- An explicit total capacity budget is 1..16777216 bytes. Sum all channel
  **capacities**, not current buffered usage or remaining credit, and check each
  addition before it happens. A low-usage plan cannot exceed its reservation.

The fixed registry and window counters allocate no payload-sized memory and
create no queues. The per-channel accounting contract is
`vm-channel-window.md`. Capacity remains reserved for the lifetime of the entire
plan. There is no per-lane removal, ID reuse, budget refresh or plan reset.

Every `Step` requires exact local association and channel ID. It dispatches one
typed action only to that channel's locally configured direction. Byte actions
require positive bytes; commit/EOF actions require zero. Wrong identity/ID,
direction, action, byte shape or underlying window misuse terminally aborts
**all** lanes. No auto-open, partial success, recovery or cross-lane adoption is
permitted. Subsequent steps and local-end queries cannot revive an aborted plan.

Local actions, identical numeric values in both implementations:

| Value | Action | Direction | Bytes |
| --- | --- | --- | --- |
| 1 | prepare credit grant | receive | positive |
| 2 | commit full credit write | receive | zero |
| 3 | reserve incoming data | receive | positive |
| 4 | release delivered data | receive | positive |
| 5 | receive peer EOF | receive | zero |
| 6 | accept peer credit | send | positive |
| 7 | prepare data write | send | positive |
| 8 | prepare EOF write | send | zero |
| 9 | commit full data/EOF write | send | zero |
| 10 | prepare drained acknowledgement | receive | zero |
| 11 | commit full drained-acknowledgement write | receive | zero |
| 12 | accept peer drained claim | send | zero |

These are **local APIs, not wire opcodes**. The future serialized transport must
own exact framing/sequence checks, full-write commit ordering, byte buffers,
pre-allocation reservations and actual delivery. Callers cannot substitute a
successful local accounting call for proof that a frame wrote or data drained.

`LocallyEnded` requires every receive lane to have drained buffered peer EOF and
every send lane to have fully written EOF. It is not remote drain/cancellation
acknowledgement, process exit, operation completion, established resource cleanup
or permission to reuse channel IDs. Abort/free closes no transport, kills no
process and acknowledges no remote cancellation. A separate local shared-budget
ledger now owns multiple plans and binds to one authenticated stream
(`vm-channel-admission.md`), but typed wire/resource lifecycle integration remains
pending. A caller must not
interpret this per-plan budget as a session-wide memory cap.

One serialized owner must operate the plan and its transport. Do not copy live
Go plan values or reuse transferred/freed C pointers. A trusted lifecycle owner
must bind the plan to the authenticated stream/current request, retain it until
remote channel settlement and resource postconditions are established, and fence
the transport on accounting errors. Those integration owners remain pending.

`ChannelsSettled` additionally requires all receive lanes' local drained
acknowledgements fully written and all send lanes' validated peer drained claims
accepted. It is separate from the unchanged `LocallyEnded` byte-EOF query. Early,
duplicate, wrong-direction or misassociated acknowledgement actions and later
credit fence the whole plan. Neither query proves peer honesty, process exit,
resource cleanup, lease authority or permission to release/reuse IDs or capacity.
These transitions remain local models, not transport-bound drain owners.

## Shared local traces

`vectors/vm-windows.tsv` columns are name, constructor key mode, request ID,
aggregate bytes, channel plan, actions and expected binary results. Default key
bytes are session 0x11, incarnation 0x22 and target 0x33, each 16 bytes. Modes
`session`, `incarnation`, `target` zero that field; `nil` omits the C key (Go uses
an invalid binding); `ok` leaves all fields intact.

Plan entries are `id/direction/capacity`, comma-separated; `-` is empty.
`@N` generates N alternating receive/send channels of capacity 1; `@N/C` uses
capacity C. IDs are 1..N. These are test abbreviations, not production parsers.

Actions are `channel:action:bytes[:key-change]`. Characters p/c/a/r/e mean local
receive prepare/commit/accept/release/EOF; g/d/f/w mean send grant/data/EOF/commit.
Unknown z exercises rejection. Optional b/i/t/q mutates session/incarnation/
target/request, while n omits the C step key (Go uses a mismatched binding).
Standalone s queries local end, x aborts, and o poisons the caller's original
plan/input objects after construction. The first result bit is constructor
success; subsequent bits are action success/true. Abort/poison actions return 1.
These traces are local accounting tests and contain no VM enforcement evidence.
Actions h/j/k mean receive prepare/commit acknowledgement and send accept peer
acknowledgement, respectively; standalone v queries `ChannelsSettled`. The shared
set now has 58 traces, including whole-plan acknowledgement/failure boundaries.
