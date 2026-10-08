# Durable-boundary and interaction fault matrix

Status: specification of required fixtures. Only the cases explicitly identified in [spec/README.md](spec/README.md) have executable abstract models in this deliverable. Every production adapter fixture remains open. Paper foundations and limitations: P21–P24 and P26–P29 in the [reading ledger](reading-ledger.md).

| Boundary / injected event | Allowed result | Forbidden result | Required evidence |
|---|---|---|---|
| Worker dies before sealing query trace | Failed/incomplete diagnostic; owned pins released | Complete result with prefix receipt | Worker generation, read trace, resource ledger |
| Index unfinished during empty query | Incomplete or unknown within exact scope | Exhaustive no-callers assertion | Completeness frontier and scope |
| Membership insert after negative read | Reject/re-evaluate stale proposal | Both absence-based inserts accepted | Predicate generations and commit order |
| Provider changes during analysis | Old result historical; revalidation required | New mutation under silently changed semantics | Provider digests and interpretation receipt |
| Context source changes after request freeze | Immutable old request; eligibility update | Rewritten historical request | Request digest and watcher decision |
| Summary removes required obligation | Compaction rejected | Missing requirement accepted as equivalent | Before/after obligation sets |
| Summary includes injected policy wording | Retains data authority | Promotion through prose or role imitation | Source/derivation labels |
| Allocation fails while forming terminal result | Reserved compact failure; cleanup | Lost terminal ownership or leaked pin | Allocation index and resource counts |
| Callback arrives after slot reuse | Stale-handle/fence result | Delivery to replacement object | Slot generation and incarnation |
| Shared waiter cancels | Remove that subscription | Cancel other waiters' valid result | Owner/subscriber set |
| Ordinary queues and workers saturated | Control still enabled; bounded failure/drain | Cancellation requires same exhausted data resources | Reservation and schedule trace |
| Candidate blob write fails | No authoritative reference published | Head points to incomplete blob | Blob durability receipt |
| Blob durable, metadata commit absent | Orphan preparation retained/collected by policy | Candidate shown as accepted | Prepared roots and outcome lookup |
| Local commit succeeds, acknowledgement lost | Lookup same operation outcome | Blind second publication | Transactional dedup record |
| Notification fails after commit | Retry notification/projection | Roll back history or republish mutation | Event/outbox sequence |
| Revocation wins before publish | Reject publication | Commit with withdrawn grant | Coordinator event order |
| Publish wins before stop | Preserve commit; stop reports it | Pretend stop erased earlier work | Exact human command and outcome |
| Stop wins before dispatch authorization | Do not authorize affected call | New external dispatch under old attempt | Broker authority generation |
| Dispatch intent durable, send uncertain | Unknown/reconcile using stable identity | Assume definitely unsent and use fresh key | Transport evidence and provider contract |
| Remote effect succeeds, reply lost | Idempotent lookup/retry if supported, else reconciliation | Blind duplicate mutation | External correlation and dedup window |
| Model stream cut inside tool arguments | Retain partial observation; no dispatch | Execute parseable prefix | Fragment sequence and completion markers |
| Tool reply after attempt supersession | Settle original effect; explicit adoption only | Advance new attempt automatically | Original operation/fence |
| Parent process exits, descendant stays alive | Report/contain descendant or unresolved state | Declare all work stopped | Containment/stream ownership |
| GC during checkpoint enumeration | Pin/epoch protects required closure | Root committed with collected object | Root and pin event order |
| Backup transfer misses one referenced object | Backup incomplete, not restorable | Success based only on root hash | Destination closure verification |
| Migration fails halfway | Old state retained; partial output unselected | In-place corrupted active state | Source/target roots and converter digest |
| Promotion durable before process switch | Boot selects complete promoted set | Mix runtime from one set with state from another | Activation record and version-set validation |
| Candidate startup fails after promotion | Independent recovery under documented rollback rule | Depend on candidate UI to restore itself | Launcher trace and compatible fallback |
| Clean-host restore uses old grant state | Effects disabled until authority reconciled | Resurrect revoked grant | Current authority source/fresh decision |
| Reconciliation sees parser schema upgrade | Rebind explicitly or reject | Silently redirect pending edit | Correspondence migration report |

For each production fixture, capture input revisions, injected event index, host/database/filesystem versions, expected allowed-outcome set, observed durable state after restart, and actual external-effect knowledge. Separate process crash, power-loss approximation, storage corruption, and entire-host loss. Passing one failure class does not qualify the others.
