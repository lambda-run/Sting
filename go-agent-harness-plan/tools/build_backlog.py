# Regenerate this revision-1 base, then run build_revision2.py for the complete current backlog.
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / 'go-agent-harness-plan'
OUT.joinpath('backlog').mkdir(exist_ok=True)
BASE = json.loads(OUT.joinpath('research/c-baseline-tasks.json').read_text())
GROUPS = {}
DETAILS = {}

def group(code, name, route, sources, papers, contract, lines):
    GROUPS[code] = dict(name=name, route=route, sources=sources.split(), papers=papers.split(), contract=contract)
    for i, line in enumerate(lines.strip().splitlines(), 1):
        parts = line.split(' | ')
        assert len(parts) == 3, (code, i, line)
        DETAILS[f'{code}-{i:02}'] = dict(steps=parts[:2], acceptance=parts[2])

group('REV','Revisioned objects, tasks and evidence','Custom Go revision protocol over qualified storage','G03 G21 G47 G48','P06 P09 P14 P20 P26',
'''Use private immutable Go values with canonical durable encodings. A pointer, Go map iteration order, token.Pos or provider-local handle cannot be a persistent identity. The commit coordinator owns head generations, authority checks and receipt validation. Git and UI state are projections. Evidence reuse compares complete input/configuration manifests and current acceptance policy; historical reproducibility never implies current authorization.''','''
Define typed ObjectID, RevisionID, SnapshotID and generation values; keep constructors and hash domains separate. | Write a canonical encoder with explicit absent/null and unknown-field handling; compare C and browser vectors. | Equal payloads may deduplicate without merging logical lineage; a moved object and a copied object remain distinguishable.
Model Goal, TaskDefinition, PlanRevision and Attempt as separate immutable Go records. | Store task descriptions as managed Markdown references and acceptance criteria as typed obligations. | Completing an attempt cannot close a goal whose current criteria differ.
Build input manifests from resolved module/toolchain/provider configuration and immutable source chunks. | Include environment allowlists, generated inputs, renderer versions and missing-dependency markers. | Changing build tags or a local module replacement changes the relevant input identity.
Implement an acceptance decision referencing exact goal, candidate, evaluator and evidence revisions. | Require current authority and documentation gates before recording satisfied status. | A successful test of an earlier candidate cannot complete a newer proposal.
Implement a short conditional publication transaction for coordinated heads and event records. | Compare head generations, receipt validity and authority epoch in the same commit boundary. | Concurrent task/document/code publication exposes either the complete accepted set or none of it.
Add reusable-evidence predicates based on dependency receipts and evaluator compatibility. | Return reusable, invalid, incomplete or review-required with reasons rather than a Boolean cache hit. | A source-preserving formatting edit can reuse type evidence but invalidates exact-byte evidence.
Split ReplayReader from LiveAuthorityResolver in the Go interfaces. | Prevent restoration of historical capability objects from registering live grants. | Replaying an old approved tool call produces history only and cannot dispatch it again.
Track durable roots for attempts, exports, worker leases, backups and checkpoints. | Couple pin creation/removal to owner generation and retention accounting. | GC cannot sweep a revision newly pinned by a checkpoint racing with collection.
Build Markdown import as a parsed proposal with stable task correspondence and source provenance. | Expose historical/current status separately through read-only projections. | Reimporting a reordered checklist preserves identities without accepting its unchecked claims.
Create a model-driven suite for stale evidence, generation ABA, duplicate completion and restored grants. | Run identical revision traces against Go and C contract implementations when available. | Every race has a named allowed outcome and no stale completion advances a current head.
''')

group('MD','Markdown documents and semantic retrieval','Goldmark candidate plus custom source/edit/knowledge layer','G08 G09 G47 G52','P09 P10 P14',
'''Freeze document dialect and extension schemas independently of renderer output. Preserve raw source alongside complete native node fields. Goldmark selection remains conditional on the required markdown-it fixture comparison; any missing behavior gets a port/extension decision. Knowledge nodes retain origin, visibility and revision-specific correspondence. Rendering and indexing are disposable projections, not policy authority.''','''
Define Go schemas for policy, plan, task, design, evidence and ordinary Markdown classes. | Specify front matter, links, tables, code fences, inline HTML and extension versioning. | A document class cannot be changed merely by editing its heading text.
Build a field-by-field Goldmark/native-source fixture inventory against pinned markdown-it plugins. | Classify every gap as extension, source metadata, printer, upstream patch or worker fallback. | The report identifies unsupported fields explicitly and includes malformed intermediate documents.
Retain source chunks, token/trivia spans and revision-local parser IDs behind durable lineage references. | Implement move/copy/split correspondence with ambiguous-match outcomes. | Duplicated headings and moved list items do not collapse into one persistent identity.
Extract typed links among documents, symbols, tasks, evidence and unresolved references. | Record scope/configuration and dependency receipts for resolved and missing links. | Adding a previously absent target invalidates the appropriate unresolved-link query.
Add prompt templates that enumerate required documentation objects and broker transition validators. | Prevent raw-file tools from bypassing protected document-class operations. | A model claiming documentation is complete cannot bypass missing structured evidence.
Implement structural operations on headings, paragraphs, links, lists and code regions with preimages. | Rebase selectors and validate scope/link effects before printing the combined candidate. | Two edits to different Markdown fields still conflict when one changes the other's reference target.
Map public-contract changes to documentation dependencies and required update evidence. | Define a reviewed no-change rationale as a revisioned exception rather than an implicit skip. | Signature changes cannot publish with stale mandatory examples unless policy explicitly permits it.
Index lexical text and typed graph facts under snapshot and visibility watermarks. | Include query coverage and omitted-node reasons in retrieval results. | An incomplete or unauthorized index cannot produce an authoritative no-document answer.
Separate native source export, sanitized HTML and browser node inspection APIs. | Keep raw HTML/URL policy outside semantic parsing and preserve source provenance in rendered links. | Script-bearing Markdown stays inert in views and its source remains inspectable.
Measure parse/edit/print/search on complete dialect and large-history fixtures. | Test Unicode offsets, line endings, concurrent readers and retained source buffers. | Report bytes per source byte and round-trip/edit failures without pruning difficult fixtures.
''')

group('OBJ','Constrained managed objects and Niwa-inspired views','Custom object authority and projection adapters','G21 G32 G41 G62','P07 P14 P25 P26',
'''The absence of a writable real file is an enforcement choice, not merely a virtual filesystem convenience. Managed classes expose typed operations to actors. Tools get sealed views or private overlays whose writes become proposals. The authoritative store is inaccessible to candidate processes. Niwa retrieval is currently blocked, so the first task requires an accessible pinned source snapshot before implementation comparisons or code ports.''','''
Obtain and pin an accessible Niwa source snapshot with license and architecture notes. | Compare actual constrained-resource APIs with the harness object classes; distinguish inspiration from copied code. | The comparison cites inspected source or remains explicitly blocked, with no invented Niwa behavior.
Assign each object class an authoritative store and permitted mutation operations. | Specify which classes have no writable file projection and which permit candidate overlays. | An actor cannot choose a lower-control write path for the same protected object.
Define object handles containing logical ID, revision, view authority and generation. | Return read receipts for fields, collections and absence predicates through every managed read. | A handle from an expired workspace view fails even if its content hash still exists.
Implement typed create/edit/delete/relate operations with bounded inputs and explicit preconditions. | Resolve references through the tracked reader and retain preimages for inverse proposals. | Invalid cross-class links and unauthorized policy edits fail before publication.
Combine schema, semantic, documentation and authority validation with conditional head publication. | Keep long analysis outside the SQL transaction and bind its evidence to the candidate digest. | A concurrent change between analysis and commit triggers revalidation or rejection.
Remove authoritative paths and raw database access from worker mounts and tool capability sets. | Audit shell, import, archive extraction, symlink and helper escape routes. | A hostile tool cannot mutate protected planning state through an alternate filesystem path.
Retain full C token/macro/source representation through the Clang worker in the Go app. | Preserve inactive-configuration limits and map object edits back to exact source preimages. | Choosing Go for the broker does not reduce C language fidelity or hide macro ambiguity.
Materialize content-addressed source/build views with explicit writable output areas. | Record export manifest, path mapping, permissions and build-tool dependency requests. | A build consumes one frozen snapshot even while live heads advance.
Make FUSE, directory overlays and browser views implement one revision-aware workspace port. | Define fsync/close/rename import boundaries and generation checks independently of OS callbacks. | A late close from an old view cannot publish into a replacement attempt.
Store actor edit sessions, draft operations and unresolved conflicts in durable frame references. | Restore them without reviving ephemeral parser pointers or old grants. | A worker crash leaves a reviewable proposal and conflict state rather than unexplained files.
Journal Git projection and recovery relationships from authoritative publication IDs. | Reconcile failed projections without duplicating object revisions or activation decisions. | Repair after Git failure produces the intended export while preserving the original commit identity.
Exercise protected plans/docs/code with real editor and model-tool workflows. | Include intentional raw-file bypass attempts and usability diagnostics for rejected operations. | Valid structural work remains possible while forbidden write paths are demonstrably denied.
''')

group('FND','Product scope, targets and budgets','Architecture decisions and measurable requirements','G01 G02 G04 G51 G53','P30',
'''Treat Go as an alternative implementation with the same complete product obligations. Define claims by execution profile and measure the complete dependency closure. Do not promise impossible breakage prevention; state recoverable failure classes and independent restore assumptions. Every architectural decision records evidence, uncertainty and a review trigger.''','''
Translate the conversation into Go requirement IDs without deleting C/provider/browser obligations. | Separate hard semantics, deployment goals and hypotheses that need measurement. | Every existing C task and user demo claim has a traceable Go disposition.
Choose a vertical slice combining a managed document edit, Go semantic change and acceptance evidence. | Include one cancellation race and one stale-read conflict in the first scenario. | The slice exercises real shared contracts rather than only a model chat loop.
Draw module/process boundaries for broker, supervisor, repair tool and language workers. | Record imports, authority, durable ownership and deployment closure for each. | No component can mutate another's authoritative state through an undocumented interface.
Record standard Go native and js/wasm targets, supported host OS/architectures and retained C dialect coverage. | Distinguish compiler target availability from database/provider/backend support. | Each supported profile has a capability matrix and unsupported cases fail explicitly.
Define distinct Go types and canonical encodings for logical, revision, operation and provider identities. | Forbid pointer/position-based persistent identity and separate content hashes from capabilities. | Cross-language fixtures preserve domain separation and reject malformed identities.
Define measurement methodology for RSS, total worker bytes, disk closure, build latency and useful throughput. | Set provisional experiments before choosing numerical product budgets. | No budget is presented as achieved until a versioned workload produces evidence.
Create Markdown ADR schemas with alternatives, source references, decision owner and reconsideration trigger. | Bind accepted decisions to compatible version sets and affected tasks. | Superseding a decision preserves the old rationale and invalidates dependent claims explicitly.
Use stable task IDs, dependencies, acceptance evidence and revisioned status projections. | Keep research-complete, design-proposed and implementation-verified as separate states. | This research package cannot accidentally mark production implementation tasks complete.
''')

group('REF','Comparison materials and failure reproduction','Pinned reference research; no unidentified-harness assumptions','G62 G01','P23 P30',
'''The exact DeepSeek harness/paper and Small Machines product must be identified before making a technical comparison. Preserve the C reference tasks and add Go-specific measurements using identical scenarios. A reported failure is an observation to reproduce, not evidence that every upstream design has the same weakness.''','''
Pin the exact DeepSeek paper/repository, Niwa revision and Small Machines API/product. | Record accessible evidence and unresolved identity instead of guessing similarly named projects. | Every comparison claim points to a specific inspected version or is marked unverified.
Map reference model/tool/actor/storage/upgrade lifecycles to the shared harness contracts. | Identify missing atomicity, authority and recovery boundaries independently of programming language. | The comparison distinguishes absent features from uninspected implementation details.
Reproduce the user-observed core breakage in a disposable reference environment. | Capture input, filesystem/database damage, surviving recovery tools and version history. | A deterministic or well-characterized failure artifact supports the proposed recovery requirement.
Compare Go and C profiles on complete AST access, revisions, isolation and update closure. | Include native workers, browser remote dependencies and licensing costs. | The matrix does not award zero dependencies to a broker that hides external compilers.
Freeze equivalent source corpora, model traces, concurrency schedules and failure injections. | Separate reference implementation performance from provider/network variability. | Every reported advantage names workload, hardware, version and confidence limits.
''')

group('BLD','Go builds, modules and reproducibility','Go toolchain plus isolated optional provider modules','G01 G02 G16 G26 G61','P06 P30',
'''Keep the core import graph small and optional native/provider dependencies outside it. Pin toolchains, modules, generators and payloads. Reproducibility includes environment, build tags, generated schemas, embedded UI and native artifacts. C interfaces remain where a provider or shared fixture requires them; Go ports use narrow consumer-owned interfaces.''','''
Create core, host-adapter and provider module boundaries with explicit dependency direction. | Establish go.mod/go.sum policy and a separate tools/generator closure without fetching at runtime. | A core-only build does not accidentally import optional VM, desktop or compiler packages.
Write small Go interfaces for storage, tracked reads, effect dispatch and provider leases. | Document slice/map aliasing, Close ownership, context behavior and typed errors. | A consumer can test each adapter with a fake without bypassing authority or durability.
Define native, browser js/wasm and optional Wasm-worker build profiles. | Bundle matching runtime support files and declare target-specific native exclusions. | Unsupported FFI imports cannot leak into a browser build through a transitive dependency.
Configure vet, race-enabled supported targets, fuzz entry points and debug symbol profiles. | Retain native sanitizer builds for C/Rust/FFI workers instead of treating Go as universal memory safety. | Debug/production variants preserve protocol compatibility and document instrumentation overhead.
Inventory Go modules, translated/generated code, native payloads, guest images and licenses. | Record source commits and maintenance owners beyond a simple go.sum listing. | The SBOM accounts for the actual linked and distributed closure.
Emit a manifest with toolchain, build tags, source revision, modules, generators and environment policy. | Include embedded asset and native payload digests in the release identity. | Two builds with different hidden compiler/provider inputs cannot share a declared manifest.
Separate dependency acquisition, cold compile, cached compile, link and packaging measurements. | Pin cache keys and test clean-host rebuilds with network disabled after acquisition. | Reproducibility failures identify the changing input rather than being hidden by a warm cache.
Build the supported profile matrix in CI and test schema/golden compatibility. | Fail on forbidden imports, missing notices, unpinned generators and target drift. | A dependency update cannot silently drop a supported browser or native profile.
''')

group('ACT','Actors and resumable frames','Custom durable-turn scheduler; framework comparison','G03 G04 G33 G34 G35 G55','P15 P16 P21 P22 P26',
'''Go channels and goroutines are execution mechanisms, not durable actors. Frames use explicit tagged continuations. Admission bounds messages and bytes before spawning work, with independent control capacity. One turn owns mutable frame state; all published payloads are immutable or copied. Framework adoption must preserve the same observable transition protocol.''','''
Define actor states, transition inputs and durable event outputs as typed Go records. | Specify panic, cancellation, stop and supervision outcomes without relying on goroutine disappearance. | Every accepted inbox event produces one durable transition or an explicit retryable failure.
Represent suspension points with frame tags and serialized local values/operation references. | Exclude closures, channels, mutexes, contexts and native pointers from durable frames. | Restart resumes a pending model/tool wait without serializing a Go stack.
Implement admission by message count and byte cost before mailbox insertion. | Reserve separate control messages and store large payloads as charged artifact references. | Oversized or saturated mailboxes reject/defer work while cancellation remains deliverable.
Compare bounded turn workers with goroutine-per-active-actor and framework adapters. | Measure fairness, runnable queue cost and wait-state memory under identical durable semantics. | The selected scheduler meets measured latency/resource bounds without starving low-volume actors.
Match completions to operation, attempt, snapshot and worker/owner generations. | Atomically record accepted, duplicate, late or superseded disposition. | A restarted worker's stale completion cannot advance an actor's new frame.
Propagate cancellation through operation trees with requested/stopped/settled states. | Escalate uncooperative work at process/backend boundaries and retain unknown effects. | Parent cancellation does not claim descendants stopped before their settlement evidence exists.
Charge frames, buffers, goroutines, native allocations and pinned revisions to owners. | Implement reservation release on turn completion, cancellation and fenced crash recovery. | Repeated actor restarts do not leak pins or evade ancestor budgets.
Add supervision policies with bounded restart intensity and child budget inheritance. | Distinguish logical subagent result acceptance from transport delivery and child exit. | A failing child cannot recursively spawn unlimited replacements or complete a stale parent goal.
Exercise concurrent producers, restart-before-send, cancellation storms and saturated workers. | Use race instrumentation plus deterministic protocol traces where possible. | No writable alias crosses a committed frame boundary and all resource reservations settle.
''')

group('MSG','Messages, delegation and conflict protocols','Custom revision envelope; standard transports','G03 G47 G48 G54','P14 P21 P22 P26',
'''Use the same causal envelope family for delegation, semantic overlap, reconciliation, steering and completion. Transport IDs, logical operation IDs and acceptance decisions remain distinct. Durable inbox/frame/outbox transitions prevent loss; logical dedup and external reconciliation govern retries. Canonical revision hashing stays separate from transport serialization.''','''
Define typed envelopes with schema, sender, recipient, causation, attempt revision and payload reference. | Enumerate delegation, query, conflict, steering and settlement variants with bounded decoding. | Unknown required variants fail negotiation rather than being silently ignored.
Resolve routes against current actor generations and capability scopes. | Preserve causal links and ordering domains without assuming global wall-clock order. | Reused actor names or remote reconnects cannot receive messages for an older authority generation.
Commit inbox consumption, frame update and outbox intents in one store operation. | Add sender retry and receiver dedup keyed by logical message identity. | Crash after commit but before send causes replay without duplicate logical acceptance.
Implement request/admit/start/propose-result/accept/cancel/settle exchanges for subagents. | Carry parent goal revision, delegated budget and result evidence dependencies. | A child result from a superseded plan is archived and explicitly reconsidered, not auto-accepted.
Encode edit intent, overlap notice, receipt comparison and reconciliation proposals as messages. | Bind every negotiation to exact candidate revisions and a bounded conflict owner lease. | Two agents cannot negotiate forever without consuming and exhausting a recorded budget.
Implement subscriptions with cursors, coalescing and per-subscriber byte limits. | Distinguish a dropped notification from authoritative state and offer resync snapshots. | A slow UI or model wakeup stream cannot block commits or lose the ability to resynchronize.
Generate Go tagged types, C-compatible wire schemas and validators from one versioned definition. | Separate transport encoding from canonical object hash encoding. | Golden fixtures reject duplicate fields, invalid tags and unsupported schema combinations.
Test reconnects, duplicate/out-of-order events, backpressure and transport loss. | Measure coordination bytes and durable writes per useful accepted edit. | Throughput reports include conflict/dedup overhead and no loss is hidden as a successful send.
''')

group('HST','Host interfaces and model adapters','Narrow Go ports wrapping official SDKs and transports','G41 G43 G44 G45 G46 G54','P21 P22 P25',
'''The host is the only route to processes, network, secrets and external effects. A context controls cooperative execution; durable authorization and generation fencing are separate. SDKs normalize transport, while the harness owns parsing, retries, budgets, tool execution and evidence. Fakes must exercise ambiguous outcomes rather than always returning clean failures.''','''
Define Go ports for model streams, tool effects, secrets, workspace views and process sessions. | Require request/attempt IDs, current grant and resource reservation on dispatch. | No adapter receives ambient unrestricted broker credentials or writable store access.
Wrap one official model SDK behind normalized streaming and terminal-state events. | Capture exact request artifact, provider request ID and usage settlement without live secrets. | Interrupted responses and tool fragments remain inspectable and cannot execute prematurely.
Implement bounded event/JSON decoding with explicit duplicate-key and argument-completion rules. | Retain raw-to-normalized event correspondence and reject malformed tool envelopes. | Truncated or reordered arguments never become a valid tool request by accident.
Validate tool schemas, authority, target snapshot and budget before recording effect intent. | Route filesystem mutations to managed operations and external effects to the journal. | An SDK-provided convenience runner cannot bypass the broker's validators.
Implement TLS/authenticated transport and browser origin/session policy at the host edge. | Separate connection identity, content provenance and per-operation permission. | Reconnecting an authenticated client does not restore expired grants.
Build a fake provider/tool service with lost acknowledgements, duplicate requests and delayed replies. | Log controllable transport and execution boundaries for deterministic schedules. | The test backend can represent executed-but-response-lost rather than only success/failure.
Implement revocation epochs, descendant cancellation and resource/secret cleanup. | Fence queued and late dispatch at the last host boundary. | A revoked tool waiting in a queue cannot execute after capacity becomes available.
Reserve model concurrency, context tokens and spend at ancestor attempt scope. | Reconcile actual usage and ambiguous billing separately from estimate release. | Retries and subagents cannot exceed a budget by dropping their parent's reservation link.
''')

group('STA','Durability, checkpoints and replay','Custom journal protocol over qualified Go storage adapter','G21 G23 G24 G47','P20 P21 P26 P29',
'''Durability is an explicit store guarantee tied to named commit boundaries. Go serialization and successful channel sends do not establish it. Checkpoints include actor frames, inbox/outbox positions, operation settlement and object roots. External effects require reconciliation; historical replay is observational unless current authority separately authorizes new work.''','''
Define versioned journal records with checksums, sequence domains and canonical payload references. | Separate durable state transitions from disposable diagnostic events. | Truncated, duplicate or unknown mandatory records have deterministic recovery outcomes.
Map append/flush/commit behavior to actual engine and filesystem guarantees. | Inject crashes around each return boundary and record acknowledged versus uncertain commits. | Recovery never loses a transition reported durable under the documented failure model.
Serialize frame variants, inbox cursors, outbox intents and pending operation references. | Restore only portable values and resolve native handles through new worker generations. | A checkpoint cannot revive a raw Go pointer, channel or expired host handle.
Persist external-effect intent before dispatch and settlement after verified outcome. | Keep unknown-outcome records pending reconciliation rather than marking timeout as failure. | Executed-but-unacknowledged operations are not blindly repeated after restart.
Implement durable dedup scopes and provider-specific reconciliation adapters. | Define retention windows and behavior when an idempotency record expires. | Duplicate delivery cannot produce duplicate logical acceptance within the promised scope.
Register checkpoint roots before collection and snapshot all coordinated state consistently. | Abort or retry if the closure cannot be captured under bounded resources. | GC during checkpoint creation cannot produce a backup missing referenced objects.
Version migration readers/writers and keep compatibility manifests with checkpoints. | Run migrations in isolated candidates with retained pre-migration state. | Failed migration leaves a usable prior checkpoint and precise error evidence.
Distinguish audit retention, replay closure, cache retention and effect-dedup retention. | Prevent policy-driven deletion from claiming exact replay remains available. | A pruned request is shown as redacted/unavailable rather than reconstructed from current heads.
''')

group('TDB','Turso Go storage integration','Wrap official Go driver; qualify native payload and alternatives','G21 G22 G23 G24 G25 G26 G27','P07 P20 P29',
'''Start with Turso Database's current Go route, not an assumed old module or libSQL replacement. Qualify engine, driver, ABI and platform artifacts as one version set. The adapter must prove the short optimistic publication protocol and handle ambiguous commits. Alternative SQLite engines are explicit profiles using the same conformance suite.''','''
Pin Turso Go driver, engine revision, native ABI and platform library checksums together. | Read current loader and transaction source; record unsupported targets and dependency closure. | The dossier distinguishes no-cgo compilation from native-library-free execution.
Implement a narrow Go storage port with connection ownership and explicit Close behavior. | Choose database/sql or direct API after testing transaction, cancellation and row-stream semantics. | A cancelled statement cannot leak a connection or be mistaken for a rolled-back commit.
Design tables/indexes for immutable objects, head generations, receipts, pins and provider facts. | Keep packed AST/source blocks separate from hot predicate indexes. | Full logical granularity does not force one SQL row per scalar field.
Route database work through bounded admission and short-lived leases. | Avoid blocking actor turns on long transactions; return fenced asynchronous completions. | Saturated database work still leaves cancellation and recovery capacity.
Implement expected-generation and receipt checks inside short commit transactions. | Revalidate authority at publication and expose conflict versus uncertain outcome distinctly. | Concurrent absent-export creators cannot both publish under one scope uniqueness contract.
Tie engine checkpoint/backup APIs to artifact closure and acknowledged durability policy. | Test process death, disk-full and partial-backup behavior on supported filesystems. | A restored store contains all objects referenced by every acknowledged published head.
Keep native Turso and browser persistence implementations behind the same logical port. | Advertise actual backend features and enforce authority outside remote sync/import. | Browser mode never attempts unsupported native FFI or silently delegates private data remotely.
Run transaction, cancellation, backup, sync and memory conformance across selected engine profiles. | Measure total native/Go RSS, installed payload, write amplification and crash recovery time. | Engine selection is based on retained evidence, not SQLite compatibility claims alone.
''')

group('LNG','Multilanguage rich providers','Versioned Go protocol around native-rich providers','G05 G06 G08 G10 G11 G13 G14 G17 G18 G19 G20','P09 P10 P11 P12',
'''The shared protocol preserves native node kinds and all required fields rather than reducing every language to a common outline. Provider workers carry source/configuration snapshots, schema manifests, leases and completeness. Go-native, FFI, Wasm and sidecar routes must pass the same logical coverage contract, with explicit execution-profile differences.''','''
Define Go provider interfaces for schema discovery, field traversal, facts, transformations and leases. | Preserve a C-compatible wire boundary for retained C providers and shared fixtures. | Unknown native fields survive export or cause explicit incompatibility, never silent dropping.
Create language-pack manifests containing grammar, schema, compiler, renderer, plugins and capabilities. | Bind cached results and durable artifacts to the exact pack revision. | A provider update cannot reuse incompatible AST or query caches unnoticed.
Build a Babel/Recast worker that exports full JS/TS structures through the Go provider protocol. | Add semantic compiler correspondence and source-preserving edit fixtures before optimizing embedding. | The adapter handles required plugin nodes and invalid syntax without falling back to outlines.
Define shared fact kinds while retaining provider-specific schemas and many-to-many relationships. | Keep source, declaration, symbol, expansion and IR identities separate. | A generated symbol may map to multiple source occurrences without arbitrary collapse.
Implement bounded reusable worker pools with snapshot leases and crash fences. | Charge native memory and isolate build scripts/macros from ordinary parsing. | Killing one worker invalidates its ephemeral handles and leaves other snapshots consistent.
Add LSP as an adjunct for diagnostics/navigation with negotiated capabilities and offset codecs. | Mark facts unavailable through LSP and use rich provider APIs for full AST access. | LSP success cannot satisfy an unimplemented full-field export requirement.
Evaluate Go tools, current TypeScript APIs, Clang, rust-analyzer and LibCST against language-specific coverage. | Choose helper, binding, fork or port with explicit maintenance and deployment evidence. | Each route has a rejected-alternatives record and a complete missing-capability list.
Model embedded regions, generated files, macros and source maps as typed provenance graphs. | Convert UTF-8/UTF-16/line offsets using tested per-revision maps. | An edit crossing a host/embedded-language boundary requires a valid composed transformation.
Implement recipes per language with preconditions, scope reads, source preimages and validation. | Retain unsupported-case diagnostics instead of applying only easy parts. | Rename/move fixtures detect capture and configuration-dependent breakage.
Build local-browser, browser-remote and native provider capability matrices. | Test actual package closure and data-disclosure paths for each execution route. | Missing browser tooling is visible and cannot trigger an undeclared remote upload.
Generate acceptance inventories from native schemas and hand-curated semantic cases. | Include every required node/field plus edits, invalid input and configuration variants. | No language is marked complete with untested required schema fields.
Measure parse/query/edit latency, retained memory, worker concurrency and cancellation. | Run provider upgrade and crash scenarios against pinned snapshots. | Performance results retain full fidelity and disclose remote/native runtime costs.
''')

group('CMP','C and Go compiler relationships','Rich compiler workers plus Go analysis provider','G05 G06 G07 G17 G18','P06 P09 P10 P12 P31',
'''Retain the C compiler workstream and add corresponding Go analysis; changing the broker language does not remove C macros or IR requirements. Compiler configuration is part of every fact's identity. Source, analysis SSA and optimizing compiler IR remain distinct, with conditional and ambiguous correspondence explicitly represented.''','''
Compare Clang C API versus LibTooling helper and Go packages/types/SSA boundaries. | Document full-field access, stability, crash isolation and compiler-version coupling. | A convenience binding is rejected where its missing detail violates the language contract.
Capture C compilation databases and Go module/workspace/build-tag configurations. | Resolve headers/modules/generated inputs through sealed snapshots and declared dependency requests. | An environment or include-path change invalidates affected facts even when source bytes match.
Export C spelling/expansion locations and Go token/directive/source spans. | Preserve inactive branches, generated regions and exact byte-to-position maps. | Diagnostics and edits never confuse macro expansion bytes with writable source bytes.
Build typed declarations, scopes, uses, overload/method relations and conditional symbols. | Assign stable harness identities independently of compiler object addresses. | Multiple configurations can produce distinct semantic entities from the same source occurrence.
Implement language-specific structural edits using typed selectors and retained preimages. | Reparse and validate the combined candidate with the appropriate compiler context. | A declaration move that changes visibility or capture is detected before publication.
Track build, include/import, symbol and predicate dependencies through query receipts. | Separate conservative impact from proven complete impact and record unknown edges. | Dynamic or unresolved dependencies cannot yield a definitive no-impact answer.
Export CFG/def-use and analysis IR with provider-versioned IDs and origin edges. | Keep Go x/tools SSA distinct from optimizing compiler IR and C lowering stages. | Optimized/generated instructions preserve many-to-many or absent source mappings honestly.
Bind crash/test traces to executable build IDs and exact source/toolchain manifests. | Resolve stack/inlining evidence through retained debug/source maps. | Diagnostics from an old binary cannot be attached as proof for a new source snapshot.
Implement configuration-aware invalidation and output-equivalence checks by analysis kind. | Preserve source-fidelity invalidation even where type results remain equivalent. | Comment edits can reuse appropriate type facts without reusing stale source spans.
Run compilers and procedural code under bounded worker/sandbox profiles. | Limit input size, CPU, memory, output and dependency acquisition. | A malicious or nonterminating build plugin cannot block the broker's emergency control path.
Prototype an explicit Go actor-frame generator and retain the C generator investigation. | Restrict the supported suspension syntax and version captured-state schemas. | Generated frames resume supported programs correctly and reject unsupported control flow.
Define IR transformation permissions, compiler-stage identity and required semantic evidence. | Keep arbitrary optimization rewrites outside ordinary AST edit authority. | An IR proposal cannot publish merely because it serializes or compiles successfully.
''')

group('CTR','Component ownership and effect contracts','Custom descriptors and analyzers; optional Gobra experiments','G03 G05 G06 G27 G57','P10 P12 P17 P18 P22',
'''Descriptors link source declarations to owned resources, effects and lifecycle states. Go's GC removes some manual deallocation hazards but not alias races, native-pointer lifetime errors or leaked pins/processes. Unknown analysis is a first-class outcome; static analysis complements runtime enforcement rather than replacing it.''','''
Define descriptors for actor, provider, store, tool and host components in a versioned schema. | Generate Go accessors and link descriptors to exact source declarations. | A descriptor from another source revision cannot certify the running component.
Specify immutable values, borrowed views, owned closers and transferred buffers per API. | Add targeted analyzers or assertions for escaping aliases and missing Close ownership. | Shared slice mutation or use after lease expiry is caught in representative fixtures.
Declare filesystem, network, process, database and authority effects separately. | Connect static effect estimates with the live capability broker's allowlist. | An unknown effect requires a conservative policy instead of implicit permission.
Track reactive reads through the query engine rather than ordinary untracked getters. | Reject or mark impure evaluators that read clocks, environment or host files without receipts. | Changing a hidden input cannot leave a supposedly valid memoized result.
Implement resource registries for connections, rows, PTYs, workers, pins and subscriptions. | Associate each with attempt/generation and idempotent release/expiry behavior. | Fenced owner failure releases or visibly quarantines every owned resource.
Bind descriptor checks and runtime traces to build/source/version-set evidence. | Preserve differences between inferred, declared and observed effects. | A passing declaration check cannot mask an observed forbidden host effect.
Define unknown, incomplete, unsupported and failed analysis results in component validation. | Require acceptance policy to state when uncertainty is permitted. | An incomplete call graph cannot certify that a dangerous capability is unused.
''')

group('GIT','Git projection and history interoperability','go-git candidate; git2go or controlled CLI alternatives','G29 G30 G31','P20 P26 P29',
'''Git is a derived representation of accepted snapshots and exchangeable source history. The harness journal owns coordinated publication and evidence. Test the exact required Git behavior rather than assuming feature parity. Git operations are bounded, authorized tools with their own native/process closure where applicable.''','''
Wrap go-git plumbing behind a Go projection interface and benchmark against libgit2/CLI alternatives. | Inspect required feature compatibility and exact module/license closure. | Selected operations pass reference Git fixtures or advertise an explicit unsupported result.
Define candidate, accepted, release and recovery namespaces with independent generation semantics. | Prevent mutable branch names from serving as immutable source identities. | Force-updating an export ref cannot rewrite authoritative harness history.
Create Git trees/commits from immutable candidate source manifests. | Include deterministic path/mode/content mapping and excluded-artifact policy. | A changing worktree cannot alter the candidate being evaluated.
Journal intended ref updates after authoritative publication and apply conditional ref changes. | Detect concurrent external Git edits and reconcile rather than overwriting them blindly. | Projection failure is repairable without repeating accepted semantic work.
Link build/evaluation artifacts by digest and manifests rather than stuffing every binary into Git. | Define export/import of evidence references and unavailable artifact markers. | A cloned source repository does not falsely claim complete replay evidence.
Retain known-good release refs alongside independent backup roots and decoder tools. | Treat Git reachability and harness retention as coordinated but distinct policies. | Git pruning cannot delete the only usable fallback closure.
Measure pack growth, object dedup, maintenance pauses and projected-history lag. | Run maintenance with pin-aware scheduling and bounded resources. | History cleanup preserves every retained snapshot and does not stall cancellation.
''')

group('TXN','Concurrent semantic transactions','Custom receipts and reconciliation over short commits','G03 G21 G36 G47','P07 P11 P12 P26',
'''Every edit reads a stable snapshot, accumulates positive/negative dependencies, and proposes a typed transformation. Validation covers the combined candidate and current authority. Conflict detection is conservative where semantic coverage is incomplete. Reconciliation consumes a bounded budget and has a documented escalation route.''','''
Define Begin/Read/Propose/Validate/Publish/Abort records with explicit snapshot and owner generation. | Separate preparation artifacts from the short durable publication boundary. | Aborted preparation cannot mutate accepted heads or erase its audit trail.
Issue snapshot leases and controlled overlays per actor attempt. | Preserve a stable tracked read view while live heads advance. | The same query within a snapshot cannot accidentally read a newer file from disk.
Capture object fields, collection membership, predicate absence and inferred semantic dependencies. | Attach completeness/configuration to each receipt. | Two absent-name readers conflict even though no existing node was returned.
Publish bounded edit-intent notifications keyed by semantic scope and candidate revision. | Keep notifications advisory and resynchronizable rather than authoritative locking. | Lost overlap notifications do not compromise final commit validation.
Implement textual, structural, name-resolution, effect and contract conflict classifiers. | Preserve unknown/ambiguous cases for reconciliation. | Scope capture is detected even when source ranges do not overlap.
Rebase selectors and receipts onto a new snapshot with explicit correspondence evidence. | Re-run affected analysis and compare head/authority generations at commit. | An ambiguous moved/copied node never receives a guessed automatic edit.
Create revisioned reconciliation tasks with competing intents, preimages and candidate evidence. | Separate proposal authorship from evaluator/acceptance authority. | A reconciliation agent cannot self-approve a policy change while merging code.
Bound retries, retained candidates and conflict ownership leases. | Escalate to narrow serialization or human choice with preserved alternatives. | Adversarial proposals cannot create an unlimited rebase/retry loop.
Build fixtures for absent exports, rename/move, macros, imports and documentation-link changes. | Compare expected accepted/rejected/uncertain outcomes under varied schedules. | A textually clean merge with changed semantic binding is rejected or explicitly reviewed.
''')

group('VFS','Workspace projections and FUSE','Custom revision-aware workspace port; optional go-fuse','G32 G41 G51 G52','P25 P29',
'''A workspace view is a leased projection with declared read/write semantics. Filesystem callbacks never publish authoritative changes directly. FUSE, ordinary directories and browser views implement compatible object protocols but have different OS guarantees. Protected classes may intentionally have no writable real-file representation.''','''
Define snapshot read, private overlay write, materialize and import-proposal operations. | Include path identity, permissions, source mapping and lease generation. | Backend changes do not alter which object classes may be mutated.
Implement sealed input directories and private output/overlay directories for native workers. | Record all imported changes as proposed transformations with source preimages. | A tool's successful write cannot bypass acceptance or update a live head.
Prototype go-fuse with explicit platform prerequisites and mount ownership. | Map open/read/write/rename/fsync/release to the workspace contract. | Mount teardown and stale file handles cannot publish after view revocation.
Test editor atomic-save patterns, compiler temp files, mmap and file-watch behavior. | Define unsupported operations and cache invalidation responses. | Real tools either work correctly or receive a clear error without corrupting object history.
Enforce path boundaries against symlink, hardlink, traversal and race attacks. | Keep authoritative storage outside worker mounts and use race-resistant host operations. | String-prefix bypasses cannot escape a workspace capability.
Choose an explicit overlay checkpoint/import boundary and attach its manifest to a proposal. | Validate current lease, object schema and semantic receipts before publication. | A delayed fsync/close from an obsolete attempt becomes a rejected or archived proposal.
''')

group('RCV','Supervision, activation and repair','Independent Go or retained C bootstrap; staged process replacement','G41 G59 G60','P21 P23 P24 P26 P29',
'''Recovery must function when the broker or its current database cannot start. Keep the bootstrap dependency closure small and independent. Activation changes a durable generation record, not merely a process pointer. Old workers and effects are fenced at the host boundary. The supervisor's own update path retains a prior usable bootstrap.''','''
Build a minimal supervisor that verifies release manifests and starts a selected generation. | Keep its state readable without the main runtime's current database/schema. | A broker startup crash leaves emergency inspection and fallback selection available.
Define prepared, activated, health-confirmed and rollback activation records. | Identify the durable selection point and allowed outcomes for every crash interval. | At most one generation is authorized to dispatch after recovery.
Attach generation fences to tools, workers, connections and publication requests. | Validate at the last host/commit boundary, not only when work is queued. | An old process returning after activation cannot issue a newly authorized effect.
Implement safe points that persist frames, cursors and pending operation settlement. | Bound quiescence and define cancellation/escalation for stuck work. | Handoff neither loses an outbox intent nor repeats an already accepted inbox event.
Check runtime/frame/protocol/provider/database/evaluator compatibility as one version set. | Reject unsupported coexistence before touching the active state. | A candidate with a new frame schema cannot activate against an unreadable checkpoint.
Define health/evidence windows, bounded restart policy and fallback eligibility. | Preserve failed candidate diagnostics and allocate a new generation for rollback. | Rollback cannot revive stale worker ownership or pretend an external effect was undone.
Make repair operations inspectable, idempotent and safe under repeated invocation. | Record partial progress and verify objects before changing recovery selections. | Interrupting repair at any documented boundary permits a consistent retry.
Stage supervisor updates separately from ordinary runtime candidates. | Retain a compatible older bootstrap and verify the emergency command path. | A bad supervisor candidate cannot remove the last independent repair route.
State supported process/storage/backend failure classes and remaining host/key-loss assumptions. | Test clean-host restoration in addition to local rollback. | Recovery claims name their backup and authority prerequisites explicitly.
''')

group('EVO','Self-modification and experiments','Go semantic edits plus independent evaluator and activation','G05 G06 G07 G41 G59','P12 P23 P30',
'''Self-modification uses the same revisioned proposal and evidence contracts as ordinary edits. Candidate authors do not gain evaluator or activation authority. The core is modifiable, while an independent bootstrap and retained closure make specified failures recoverable. Experiments are bounded and preserve failed evidence.''','''
Expose exact runtime/source/build/version-set inspection through read-only provider APIs. | Map diagnostics and actor transitions to retained source revisions. | The agent can identify its running build without trusting mutable source paths.
Turn failure evidence into a typed diagnosis and edit proposal against a pinned snapshot. | Preserve uncertainty and alternative explanations rather than rewriting the failure record. | Proposed repairs reference the exact reproducer and affected contract.
Admit parallel candidates under shared CPU/memory/model/effect budgets. | Isolate candidate stores and forbid live-authority inheritance. | Speculative runs cannot publish or exceed parent reservations by branching.
Separate author, evaluator, policy owner and activator principals/capabilities. | Bind evaluation to candidate digest and immutable criteria. | A candidate that edits its own tests or policy cannot automatically certify itself.
Measure functional regressions, resource cost and supported-profile coverage on fixed workloads. | Retain failed and inconclusive results with evaluator version. | A faster candidate with reduced AST coverage cannot count as an improvement.
Use staged activation with stop rules for errors, resource regression and ambiguous effects. | Preserve fallback closure until the acceptance window is satisfied. | Repeated unhealthy candidates exhaust a budget instead of causing endless self-restarts.
Store experiment lineage, hypotheses, candidate revisions and acceptance/rejection reasons. | Link reused evidence to its dependency receipts and current evaluation decision. | Historical successful experiments remain distinguishable from the currently active version.
''')

group('SEC','Go and native security boundaries','Capability broker plus OS isolation and supply-chain controls','G03 G26 G27 G37 G38 G39 G40 G57 G60 G61','P04 P18 P25',
'''Go reduces some memory-corruption risks but does not contain arbitrary in-process code, data races, unsafe packages or native faults. Security is defined by attacker capabilities and enforced boundaries. Provider output and retrieved Markdown retain low authority through transformations. Supply-chain scope includes native payloads and generators as well as Go modules.''','''
Define trusted broker/supervisor boundaries and attackers controlling prompts, repositories, tools or providers. | Include native crashes, malicious build scripts and compromised package payloads. | Each security claim maps to a concrete boundary and testable adversary action.
Centralize capability grants, delegation, revocation and dispatch checks in the host broker. | Prevent worker adapters and UI code from importing direct authority mutation APIs. | A forged or historical grant reference fails current authorization checks.
Scope secrets and network destinations per operation with audited injection and redaction. | Distinguish stored request artifacts from secret-bearing live transport. | Replay/logging cannot reveal credentials or bypass destination restrictions.
Run candidate binaries, compilers, macros and generators in selected isolation profiles. | Fail admission when mandatory kernel/runtime protections are unavailable. | Sandbox startup failure never silently falls back to unrestricted execution.
Separate authoritative, release and backup stores from worker writable mounts. | Verify release/backup integrity and restrict deletion/retention authority. | A self-editing candidate cannot destroy both active state and independent recovery closure.
Translate C memory-safety tasks into Go race/alias/unsafe audits while retaining native sanitizer coverage. | Qualify FFI pointer/callback lifetimes and optional Gobra checks for the small ownership kernel. | Passing Go race tests is not reported as proof of native memory safety or whole-system correctness.
Pin modules/toolchains/payloads, generate complete SBOMs and define advisory/update response. | Test signed metadata, rollback resistance and replacement of vulnerable native helpers. | A release inventory includes translated C and embedded libraries absent from ordinary module listings.
''')

group('VM','Sandbox backends and actor placement','Firecracker/Podman adapters; explicit experimental comparisons','G28 G37 G38 G39 G40 G41','P16 P22 P30',
'''A sandbox backend implements capabilities and lifecycle, not just Start/Stop. The Go SDK controls external runtime components whose versions and host prerequisites remain explicit. Placement groups actors by trust, resource and latency policy; it must not imply one VM per actor unless measurements justify that choice.''','''
Define backend methods for prepare, start, exec, inspect, signal, snapshot, destroy and settlement. | Negotiate filesystem/network/device/resource features and explicit unsupported states. | A requested isolation guarantee cannot disappear behind a common interface.
Check KVM, namespaces, cgroups, privileges, kernel ABI and runtime versions before admission. | Record host facts in the execution manifest and distinguish unavailable from misconfigured. | Unsupported hosts receive a precise failure rather than an insecure automatic fallback.
Wrap the Firecracker SDK with VMM/jailer/guest artifact pinning and bounded boot/cleanup. | Restrict network/volume setup through a privileged host broker where required. | Crash or timeout during VM creation leaves no unowned tap, process, mount or disk lease.
Wrap current Podman bindings with restricted service access and exact API/runtime pairing. | Compare rootless containers, resource limits and descendant cleanup under the same workloads. | Container measurements include image/service closure and do not claim VM-equivalent isolation.
Identify the exact Small Machines product, API, license and execution assumptions. | Build a comparable backend only after the service/runtime contract is inspected. | No capability or footprint claim is inferred from the founder encounter or product name.
Define pooling and placement by trust domain, working-set size, compiler reuse and effect authority. | Compare per-actor, per-project and shared worker placement with isolation-aware quotas. | Cross-tenant reuse cannot leak source, credentials or stale snapshot state.
Test partial startup, orphan descendants, guest snapshots and restored network credentials. | Fence snapshot-restored generations before enabling any host effects. | Restoring a VM cannot resurrect a revoked grant or duplicate an unsettled operation.
''')

group('WEB','Browser-local Go execution and UI','Go js/wasm worker plus JS host and persistence bridges','G08 G16 G51 G52 G53 G54','P21 P22 P25 P29',
'''Browser-local execution and a browser client for a native broker are distinct supported profiles. The same revision/protocol semantics apply, but native process, FUSE and VM capabilities are unavailable locally. Every remote provider call declares its data path. Browser persistence and worker termination require their own durability evidence.''','''
Compile the Go core subset for js/wasm and run it in a dedicated worker. | Bundle the matching runtime script and keep heavy native/provider imports out of the graph. | A local actor performs real state transitions without a hidden native broker.
Implement typed asynchronous JS host requests with IDs, cancellation and generation checks. | Release callback handles and define buffer copy/transfer ownership. | Worker replacement rejects old completions and does not leak retained JS functions.
Choose direct-provider or broker-mediated authentication per profile with explicit secret exposure. | Enforce origins, sessions, current grants and disclosure policy. | A browser refresh or cached page cannot revive an expired capability.
Build a SQLite Wasm/OPFS or separately qualified persistence adapter and object-view bridge. | Test quotas, private mode, concurrent tabs and abrupt termination at commit boundaries. | Unsupported persistence states are visible and never misreported as durable storage.
Persist recoverable frames and mark in-flight operations uncertain on suspension/termination. | Reconcile on resume using new worker generation and current authority. | Tab closure cannot turn an unknown external outcome into a safe automatic retry.
Create a small inspector for actors, revisions, conflicts, operations and human controls. | Keep UI state as a projection and expose exact candidate/evidence IDs in review actions. | Clicking an old review view cannot approve a different current proposal silently.
Define browser candidate builds/asset activation with cache-version and state-schema compatibility. | Retain a recovery UI/manifest path independent of the newly loaded worker. | A bad Wasm candidate can be replaced without deleting the last compatible state export.
Run shared semantic fixtures locally and mark native-only capabilities explicitly. | Compare browser storage/cancellation/provider behavior rather than only matching method names. | Parity reports distinguish local, remote-assisted and unsupported operations.
''')

group('OBS','Inspection, tracing and replay','Standard Go diagnostics with optional telemetry exporter','G04 G06 G41 G65','P14 P26 P30',
'''The durable event log is authoritative; telemetry is a bounded projection. Correlation includes revision, operation, actor and generation without putting secrets or unbounded IDs into metric labels. Replay displays recorded decisions and does not redispatch live effects. Inspection must work under partial failure and disclose missing/redacted artifacts.''','''
Define structured event fields for causal IDs, revisions, generations, resource ownership and outcomes. | Separate low-cardinality metrics from detailed access-controlled trace artifacts. | Logs preserve correlation without leaking credentials or exploding metric cardinality.
Expose actor frames, mailbox budgets, wait-for edges and pending operations through read-only APIs. | Include native workers, database leases and snapshot pins in the same inspector. | A saturated or stuck system can identify which owner holds each scarce resource.
Render proposal, conflict, evidence, publication and activation events on one revision timeline. | Show human decisions and uncertain external effects at their actual ordering points. | A rollback does not erase the fact that an earlier generation dispatched an effect.
Bound trace buffers/export queues and apply visibility/redaction policy before export. | Drop or sample diagnostics explicitly while preserving required durable audit events. | Exporter failure cannot block cancellation or publication settlement.
Implement deterministic event playback against fakes without current host capabilities. | Label unavailable payloads and model nondeterminism rather than synthesizing history. | Replay cannot issue network/process effects or claim identical model output from request replay alone.
Map Go and provider diagnostics through build IDs, native schemas and source correspondences. | Retain ambiguous/inlined/generated mappings and exact toolchain context. | A stack frame never becomes unqualified evidence about a different source revision.
''')

group('PRF','Footprint, builds and useful throughput','Reproducible profile benchmarks; no fabricated targets','G01 G04 G21 G26 G33 G34 G51 G53','P15 P16 P30',
'''Measure the same complete workload across C and Go profiles. Count native libraries, provider processes, browser runtime requirements, toolchains, caches and history. Separate model/network limits from scheduler/storage costs. Report distributions, saturation points, correctness failures and warm/cold conditions; throughput counts accepted useful work rather than speculative messages.''','''
Freeze hardware, OS, versions, corpora, traces, warmup and statistical procedure. | Record full capability/fidelity profile with each result. | Comparisons cannot hide a reduced analysis scope or different model workload.
Measure stripped/debug executables, compressed downloads and installed dependency closure. | Include native payloads, UI assets, worker runtimes, compilers and VM images separately. | A one-binary claim names exactly which runtime dependencies remain external.
Measure idle, runnable, waiting and saturated actor states with Go/native/worker memory accounting. | Track GC CPU/pause, stacks, heap retention, mapped pages and snapshot pins. | Memory numbers include high-water RSS and retained history-related working sets.
Measure source/AST expansion, index size, write amplification and retained revision growth. | Run edit/delete/GC/checkpoint workloads with identical retention policy. | Compact logical granularity preserves all fields while reporting physical overhead honestly.
Separate cold dependency acquisition, cold build, warm edit build, link, startup and activation. | Include provider regeneration and native linking where required. | Fast rebuild results cannot silently rely on an unreported prepopulated cache.
Measure accepted actor turns and semantic publications under varied contention and mailbox pressure. | Include fairness and p95/p99 latency, not only peak messages per second. | Throughput excludes rejected speculation and records starvation/timeout rates.
Use deterministic fake model/tool traces to isolate runtime costs, then real-provider profiles separately. | Report rate limits, retries and spend independently of scheduler capacity. | A provider bottleneck cannot be attributed to Go or C runtime overhead.
Measure parse/rebase/validate/commit/checkpoint/migrate/activate phases separately. | Include failed candidates and rollback cost in self-upgrade workloads. | Improvement claims account for the complete accepted update path.
Compare custom actors versus frameworks and native/container/VM/browser profiles under the same contracts. | Keep isolation level and deployment closure visible in result tables. | A faster but weaker backend is identified as a different profile.
Set regression budgets from measured baselines with uncertainty and review triggers. | Store benchmark evidence against exact candidate and evaluator revisions. | No task is marked performance-complete using an estimated or borrowed upstream number.
''')

group('VAL','Protocol, language and fault validation','Go fuzz/race/property tests plus shared state models','G03 G55 G56 G57 G58','P07 P12 P22 P26 P27 P28 P29 P31',
'''Use a shared transition specification with named atomicity points. Go race testing, synctest and property generators cover different risks and do not constitute a whole-system proof. Keep the existing bounded C-contract exploration as prior evidence only; a Go adapter needs its own correspondence and fault tests.''','''
Write invariants for authority, head generations, receipt validity, actor ownership and retention closure. | Map each invariant to transitions, adversarial schedules and observable evidence. | Every claimed guarantee names its assumptions and at least one failing mutant.
Test mailbox limits, actor turn ownership, cancellation trees and supervision budgets. | Combine race instrumentation, fake clocks and explicit scheduler traces. | Cancellation under saturation settles resources without relying on fortunate goroutine scheduling.
Test complete native-schema coverage, configuration variants and semantic edit preconditions. | Include generated/embedded code, invalid input and ambiguous correspondence. | Unsupported semantics remain explicit rather than passing a reduced test corpus.
Explore concurrent positive/negative reads and conditional publications against a reference model. | Test generation ABA, predicate membership and stale authority races. | No schedule permits two mutually invalid candidates to publish under the stated isolation contract.
Inject faults around append, head commit, checkpoint pin, migration and activation records. | Exercise disk-full and lost acknowledgements as well as process crashes. | Recovery reaches a specified allowed state with no missing acknowledged object closure.
Fuzz canonical decoders, stream parsers, path adapters, schema exporters and transformation selectors. | Bound inputs and retain minimized cases with versioned provider configuration. | Malformed data cannot produce unchecked allocations, hangs or unauthorized operations.
Use a fake external service that can execute then lose the response or duplicate replies. | Test idempotency expiry, late settlement and cancelled attempts. | Recovery does not confuse transport failure with nonexecution.
Run containment tests on actual supported host kernels and backend versions. | Probe mount/network/process limits and cleanup after partial startup. | Passing interface mocks is never reported as proof of real isolation.
Run a complete failed self-edit, rejected candidate, fallback and clean-host restore scenario. | Verify current authority, evidence links and unsettled effects after recovery. | The recovered harness remains inspectable and cannot revive historical permissions.
''')

group('REL','Packaging, operations and contributor docs','Profile manifests, small CLI and independent repair distribution','G01 G51 G59 G60 G61','P20 P24 P29 P30',
'''Release profiles state their entire runtime/development closure and compatibility set. Installation and repair must work from explicit manifests, including offline cases. Documentation is managed Markdown with revisioned examples and recovery evidence. Publishing a package or release remains a separate future action, not performed by this planning task.''','''
Package broker-only, development, isolated Linux, browser-local and browser-client profiles separately. | Include exact provider/native/UI artifacts and supported capability manifests. | Users can tell which operations work offline and which require external runtimes.
Design CLI commands for run, inspect, pause, cancel, proposals, versions, backup and repair. | Make destructive/authority-changing operations target exact IDs and return decision receipts. | Stale CLI views cannot approve or activate a different candidate implicitly.
Write installation and compatibility tables with toolchain/kernel/browser prerequisites. | Distinguish optional accelerators from mandatory runtime dependencies. | A clean-host installation follows declared inputs without hidden downloads.
Publish an offline recovery runbook and include independent verification/restore tools. | Exercise missing database, corrupt current binary and incomplete backup cases. | The documented repair path works without starting the failed harness.
Define signed release metadata, SBOM/native provenance and upgrade/rollback eligibility. | Separate distribution authenticity from harness acceptance authority. | A correctly signed but incompatible version set is rejected before activation.
Document module boundaries, ownership, provider schemas and contribution qualification gates. | Generate API/schema examples from pinned fixtures and require documentation impact review. | A contributor can add a provider without weakening full-fidelity or authority contracts.
''')

group('DEM','Evidence-backed demonstrations','Complete scenarios tied to immutable benchmark manifests','G01 G04 G51 G52','P12 P22 P26 P30',
'''Demos are acceptance scenarios, not edited narratives. Each declares profile, source/build/evaluator versions, full dependency closure and measured outcomes. Show rejected/uncertain operations as well as successful ones. Do not claim impossible-to-break behavior; demonstrate the exact containment and recovery guarantees exercised.''','''
Show a browser-local actor performing a managed edit with persistent revision history. | Label any remote model/compiler call and reload the worker mid-scenario. | The demo proves local state execution and honest persistence/recovery behavior.
Show cold/warm build and installed/RSS measurements for a named full profile. | Include compiler/native/guest closure alongside the broker binary. | The small-footprint claim is reproducible from retained workload and manifest data.
Run many actors with bounded admission, fair progress and control-plane reserve. | Report accepted work, memory and cancellation latency as load rises. | Concurrency numbers do not count idle identities or dropped/rejected work as throughput.
Run rename/move and absent-export races with full semantic receipts. | Display compatible composition, rejected conflict and bounded reconciliation evidence. | The demo catches a conflict invisible to textual overlap detection.
Activate a deliberately faulty candidate under independent supervision, then recover. | Show preserved experiment history, generation fences and valid fallback closure. | Recovery succeeds without granting the candidate authority over its own evaluator.
Attempt a forbidden raw-file/policy mutation and show the authorized structural path. | Inspect effect and publication history after containment and restore. | The demonstration preserves exact human decisions and does not resurrect old grants.
''')

group('CTX','Revisioned model context assembly','Custom Go assembler and provenance ledger','G43 G44 G45 G47','P01 P02 P03 P04 P14 P26',
'''Use the existing seven context research dossiers as the semantic baseline. The Go assembler freezes typed items and actual application request bytes before dispatch. Role, origin, visibility and authority remain separate metadata. Compaction preserves structured obligations and source links; token budgets alone cannot establish completeness or model compliance.''','''
Define a Go ContextManifest with exact task/plan/tool/provider/rendering revisions and ordered item references. | Persist serialized application request bytes before dispatch with explicit redaction/replay limits. | Reconstruct the same request after mutable heads and renderer defaults change.
Implement typed instruction, evidence, conversation, summary and omission items with private immutable payloads. | Derive visibility and authority conservatively across source transformations. | Untrusted retrieved text cannot become policy by being copied into a summary.
Build mandatory-obligation and optional-evidence budget regions with a pinned tokenizer/estimate policy. | Include framing, schemas and output reserve and record every omission reason. | Mandatory overflow fails or replans explicitly instead of silently dropping obligations.
Version summaries and memory entries with source spans, derivation edges and retained obligation references. | Distinguish summary validity from the current relevance of its sources. | A changed source invalidates dependent summary claims without erasing the historical artifact.
Validate compaction against outstanding effects, conflicts, acceptance criteria and human decisions. | Require source coverage metadata and forbid compression-driven authority promotion. | Repeated compaction cannot make an unresolved cancellation or revoked grant disappear.
Classify dependency changes during model execution as cancel, speculative or still-valid. | Fence output acceptance against the current goal and authority revisions. | A model reply from an obsolete plan cannot complete its replacement automatically.
Expose item ordering, token estimates, omitted evidence and source links in an inspector. | Compare C/Go/browser assembly on shared canonical fixtures. | Users can explain what each invocation saw and what it omitted.
''')

group('QRY','Incremental semantic query engine','Custom Go memo/receipt engine; algorithmic references','G03 G21 G36 G47','P05 P06 P07 P08 P09 P26',
'''A query is a versioned computation over a snapshot/configuration/authority view with explicit result completeness. The custom engine records dynamic dependencies and absence predicates, supports bounded shared execution, and validates receipts at publication. Salsa-inspired reuse must be adapted to branching snapshots; no package was established as satisfying the whole contract.''','''
Define query recipe and execution IDs plus separate lifecycle, truth and completeness fields. | Canonicalize parameters and include rule/provider/configuration/visibility versions. | Failed, computing and incomplete-empty results cannot be mistaken for complete false.
Expose a tracked reader that records field, object, query and external-evidence dependencies. | Prevent ordinary filesystem/database reads inside certified pure evaluators. | A changed hidden input is detected or the query is explicitly marked untracked/nonreusable.
Implement scope membership generations and predicate/range receipts for negative answers. | Include searched universe, configuration coverage and index completeness watermark. | Two no-export observations detect conflicting creation even with empty node read sets.
Build memo validation, reverse dependency indexes and output-equivalence policies. | Separate semantic equality from source-byte/span equality. | Reuse preserves comments/source mappings while avoiding unnecessary downstream type recomputation.
Classify query cycles as forbidden or supported monotone fixed-point components. | Define lattice, iteration budget, cancellation and incomplete convergence outcomes. | Recursive analysis never returns a convenient empty value to break a cycle.
Coalesce identical in-flight queries with per-subscriber ownership and cancellation. | Bound fanout, queue bytes, retained snapshots and worker reservations. | Cancelling one subscriber cannot destroy another's still-owned shared result.
Bind query receipts to transformation validation and context assembly manifests. | Revalidate required generations at the short publication boundary. | A stale or visibility-scoped negative result cannot authorize a global edit.
''')

group('IDN','Identity and cross-representation correspondence','Custom domain-tagged identities and typed lineage graph','G05 G06 G08 G10 G17 G18 G19 G47','P09 P10 P14',
'''Go pointers, compiler object identities and parser positions are ephemeral. Preserve distinct domains for source occurrences, declarations, semantic entities, expansions and IR. Correspondence may be conditional, ambiguous or many-to-many. Content deduplication is independent from logical identity and authorization.''','''
Create domain-specific Go ID types and constructors with schema/hash tags. | Reject accidental interchange between source node, symbol, operation and revision identities. | Equal numeric/payload values in different identity domains never alias.
Define transformation-declared move, copy, split, merge and regeneration lineage records. | Require evidence for preserved identity and retain ambiguity when matching is uncertain. | Copying a declaration creates a new logical entity even when bytes are identical.
Implement typed correspondence edges with cardinality, configuration, evidence and uncertainty. | Support source-to-expansion-to-IR paths without requiring a single target. | A macro-generated instruction can retain several origins without arbitrary selection.
Include build tags, target, module/crate graph and provider schema in semantic identity scope. | Keep source identity stable while allowing configuration-dependent semantic entities. | The same source occurrence under two configurations cannot share incompatible type facts.
Specify canonical encoding for IDs, lineage edges and extension fields. | Test byte equality across C, Go and browser representations with hostile decoder cases. | Hashes remain stable across Go map order and transport serializer changes.
Version provider/schema correspondence migrations with retained old decoders and source references. | Rebuild uncertain mappings rather than assigning old IDs blindly to new parser nodes. | A parser upgrade cannot silently redirect a pending edit to another occurrence.
Test embedded-language offsets, generated code, macros and copy/split/merge histories. | Include Unicode encodings and source-map ambiguity. | Every accepted mapping states its snapshot, coordinate system and confidence/coverage.
''')

group('XFM','Transformation composition and reconciliation','Custom typed operation algebra and validation','G05 G07 G10 G11 G17 G36','P07 P11 P12 P26',
'''Rich syntax access supplies material for editing; the harness defines legal operations and their composition. Records include preconditions, positive/negative reads, semantic writes, intended effects, preimages and evidence. Combined-candidate validation precedes conditional publication. Inversion creates new history and cannot retract external effects.''','''
Define typed Go operation records with selectors, receipts, preconditions, effects and invalidation sets. | Separate source patches from semantic intent and attach required evidence policy. | A syntactically valid patch without required semantic preconditions cannot publish.
Specify commutativity/composition per operation family with observable equivalence criteria. | Use disjoint byte ranges only as a conservative optimization, not a general proof. | Rename-plus-move tests catch changed scope/import binding in one composition order.
Retain source/field preimages and lineage needed to construct inverse proposals. | Validate inverses against current state rather than rewinding heads or deleting history. | Undo after intervening edits either produces a valid new candidate or a conflict.
Build the combined candidate and run language/contract/documentation validation on its digest. | Keep long compiler work outside the short commit transaction. | Passing independent candidate tests cannot certify an invalid combined program.
Persist negotiation state, competing intents, selected owner and accepted/rejected alternatives. | Fence replies by reconciliation generation and parent proposal revisions. | A late compromise proposal cannot overwrite a newer human decision.
Charge retries and candidate storage to conflict budgets and ancestor resource reservations. | Escalate to narrow serialization or review after bounded attempts. | Restarting or spawning a reconciler cannot reset an exhausted conflict budget.
Explore publication versus revocation, cancellation, parser upgrade and stale-evidence schedules. | Validate authority and head generations at the actual commit point. | No schedule publishes a candidate whose required authorization was already withdrawn.
''')

group('PLN','Executable planning and evidence-bound completion','Custom revisioned Go plan interpreter','G03 G47','P06 P13 P14 P26',
'''Plans are executable control structures with alternative branches, joins, observations, resource prerequisites and recovery steps. Goals, methods, attempts and acceptance evidence remain separate objects. Replanning classifies existing attempts and results rather than deleting them. Markdown provides inspectable managed documentation of this state.''','''
Define separate Goal, Method, PlanNode, Attempt, Evidence and Acceptance records. | Bind each status projection to its exact definition revision. | Completed implementation work cannot imply an unverified parent goal is satisfied.
Implement typed conditional, choice, parallel and join nodes with explicit unknown branches. | Define loser cancellation and effect settlement for speculative alternatives. | An any-join cannot abandon an already dispatched child effect without tracking it.
Reserve resource and spend budgets at ancestor scope with explicit child allocations. | Treat resource prerequisites as executable admission conditions. | Parallel branches cannot oversubscribe by copying a budget value.
Create new plan revisions with correspondence and validity decisions for running attempts. | Distinguish continued, speculative, cancelled and reusable work. | Replanning never silently changes the goal of an already running attempt.
Implement evidence reuse based on input receipts, evaluator version and current criteria. | Record reuse decisions separately from the historical evidence object. | Old passing evidence is rejected when its required configuration or goal changed.
Enforce acceptance and documentation gates in the plan transition interpreter. | Allow only authorized explicit exceptions with retained rationale. | Checking a Markdown box cannot bypass missing candidate/evaluator evidence.
Build historical and current projections from events and revision references. | Test branch replacement, rejected results and incomplete observations. | The UI explains why past completion differs from current goal status.
''')

group('LIV','System-wide liveness and resource ownership','Custom admission/wait model around Go workers and adapters','G03 G04 G35 G41 G55 G58','P15 P16 P22 P26 P27',
'''Local bounded queues do not guarantee global progress. Model resources shared across actor turns, queries, compiler workers, database connections, pins and commit queues. Admission, acquisition order, control reserves and victim selection are protocol rules. Report fairness and liveness under explicit assumptions, including unresponsive external services.''','''
Inventory every scarce resource and build owner/wait edges with attempt generations. | Include retained snapshots and commit capacity as resources, not only goroutines. | A deadlock trace identifies the actual cross-component wait cycle.
Define acquire-all or ordered staged reservations with release-before-wait rules. | Prohibit holding database transactions or exclusive worker slots across model waits. | A parent/child nested operation cannot deadlock by consuming the only required slot.
Reserve independent queue/memory/execution capacity for cancel, revoke, expiry and recovery. | Define pressure modes that shed speculation and disposable caches first. | Cancellation still progresses when ordinary work reaches every configured limit.
Implement weighted fair admission using measured CPU/memory/I/O reservations. | Charge failed speculation and retries to the same owner budget. | High-volume actors cannot indefinitely starve small admitted work.
Reclaim resources after fenced owner crash or lease expiry with idempotent cleanup. | Quarantine uncertain external/native resources until settlement is known. | A crashed worker's pins and slots cannot remain permanently charged without visibility.
Bound restart intensity, conflict retries, reindex storms and self-upgrade loops. | Preserve escalation counters across actor/process restarts. | Repeated failure reaches a stable stopped/review state instead of an infinite recovery loop.
Explore saturated mailbox/database/compiler/pin scenarios in a finite model and real adapters. | Record control latency and resources released under each victim policy. | Every explored nonterminal state has a permitted progress/recovery transition under its assumptions.
''')

group('MEM','Go ownership and physical representation','GC-aware compact storage; explicit leases and native lifetimes','G03 G04 G20 G26 G27 G47','P17 P18 P19 P20',
'''Translate the C ownership obligations instead of deleting them. Go GC handles reachable Go memory, while aliasing, foreign allocations, resource handles and durable pins need explicit contracts. Logical field granularity is preserved through packed blocks and selectors. Unsafe optimizations require evidence and do not define the durable format.''','''
Publish an ownership table for values, slices/maps, borrowed views, pooled buffers and closers. | Keep immutable backing storage private and copy at untrusted boundaries. | A caller cannot mutate published state through a retained slice alias.
Use generation-checked handles containing owner, snapshot and local index. | Invalidate worker/view handles on Close, restart and schema replacement. | Reusing an index cannot make a stale handle refer to a new object.
Compare packed node arrays, source chunks, interning and copy-on-write block trees. | Measure pointer scanning, allocation count, small-slice retention and history amplification. | Complete schema fields remain addressable while physical overhead is measured honestly.
Start with simple lock/ownership rules and GC-managed immutable blocks. | Audit any pool, unsafe layout, mmap or native reclamation scheme against lease lifetimes. | Optimization cannot return a buffer to reuse while an async reader still owns it.
Charge every snapshot/export/query/worker pin to an owner and retention reason. | Make release durable and reclaim fenced leases after crashes. | A forgotten Go reference cannot silently preserve unlimited durable history.
Encode portable object blocks with explicit widths, tags and bounds. | Keep Go struct layout, pointers and compiler padding out of persistent data. | C/Go/browser readers agree on golden objects across architectures.
Test allocation pressure, native OOM, worker death, pool misuse and decoder size attacks. | Reserve recovery capacity and kill isolated unresponsive workers when needed. | The system does not claim recover can handle every fatal runtime/native memory failure.
''')

group('OPS','Complete model and tool operation lifecycles','Custom journal/fences around SDK, process and PTY adapters','G41 G42 G43 G44 G45 G46','P21 P22 P25 P26',
'''Operation state is more precise than an error return. Distinguish prepared, dispatched, streaming, completed, cancelled and outcome-unknown, with separate effect settlement. SDK retries, subprocess descendants, background services and artifact handles participate in the same durable ownership protocol. Late results remain attributable without advancing superseded attempts.''','''
Define normalized operation transitions and named dispatch/settlement points for models and tools. | Store attempt/generation, argument artifact, grant decision and resource reservation. | Timeout, cancellation and provider rejection remain distinct observable states.
Accumulate bounded stream fragments into complete tool requests with schema validation. | Keep raw/normalized correspondence and reject duplicates or malformed argument envelopes. | Partial arguments cannot execute and interrupted responses remain inspectable.
Inspect SDK retry defaults and classify each retry by idempotency and reconciliation support. | Retain provider request IDs and possible duplicate billing/execution uncertainty. | A lost acknowledgement cannot trigger an unqualified exactly-once claim.
Implement Unix process groups/PTYs and a separate Windows job/ConPTY adapter plan. | Define stdin, resize, signals, output drain limits and descendant cancellation escalation. | A grandchild holding stdout cannot keep the operation unbounded after cancellation.
Give background services and artifacts leases, owners, health states and cleanup policies. | Separate output-file completion from process completion and verify artifact manifests. | An abandoned service cannot survive indefinitely with unowned ports or credentials.
Validate operation and owner generations when accepting every async result. | Archive stale replies and require explicit reuse under a new attempt. | Restoring a frame cannot make a pre-cancellation reply advance current state.
Extend fake backends with streaming truncation, execute-then-disconnect and delayed descendant exit. | Run the same lifecycle traces on native and browser adapters where supported. | Adapter parity reports include unsupported states and uncertain outcomes explicitly.
''')

group('UPG','Version-set compatibility and disaster restore','Independent bootstrap plus retained decoders and backup closure','G21 G47 G59 G60','P20 P23 P24 P26 P29',
'''Self-modification can alter every schema and evaluator, so compatibility is a graph over the full version set. Retain old readers or usable restore tooling for history. Local rollback is not disaster recovery. Clean-host restoration reestablishes current authority and reconciles pending external effects before new dispatch.''','''
Define version-set manifests covering runtime, frames, wire, AST, query, database and evaluator. | Specify reader/writer/coexistence compatibility and migration prerequisites. | Individually valid component versions can still be rejected as an incompatible combination.
Record prepare, checkpoint, activation-generation and health-confirmation boundaries durably. | Define crash recovery outcome for every interval. | A crash between durable commit and process startup cannot authorize two active owners.
Fence old workers and dispatchers during mixed-version coexistence. | Negotiate protocol capabilities and isolate incompatible provider/schema caches. | An old process cannot publish using a newer generation's authority.
Retain migration binaries, old decoders and format compatibility evidence with history. | Test forward/rollback paths without rewriting original evidence semantics. | An upgraded physical database format cannot strand the only fallback runtime.
Build a repair/verification executable independent of the main database startup path. | Keep its dependency closure and manifest format small and versioned. | Corrupt broker code or schema still leaves a usable restore interface.
Specify all authoritative roots, release artifacts, schema readers and unsettled effects in backups. | Separate encrypted secret recovery and verify closure before pruning predecessors. | A backup can be validated as complete without trusting the failed harness.
Restore onto a clean host with empty caches and no live historical grants. | Reauthenticate, select compatible versions and reconcile unknown external effects. | Successful restore proves more than copying a local database file back into place.
''')

group('HUM','Trust provenance and human control','Custom authority protocol and review receipts','G43 G46 G47 G54','P04 P14 P25 P26',
'''Origin, authenticity, confidentiality and authority are independent labels. Parsed Markdown, tool outputs and summaries retain those labels through derivation. Human actions target exact revisions and have explicit ordering relative to commit/dispatch. Emergency control remains independent of saturated actor work and failed candidate code.''','''
Define provenance labels and conservative derivation rules for source, tools and summaries. | Keep transport authentication separate from instruction authority and visibility. | A signed tool response containing hostile instructions remains data rather than policy.
Implement policy promotion as a distinct authorized operation on an exact document revision. | Record approver, scope, rationale and invalidated grants/contexts. | Editing a policy-looking Markdown heading cannot change effective permissions.
Define pause, amend, revoke, reject and stop command schemas with target revision/generation. | Persist exact human input and the resulting decision receipt. | Ambiguous stale commands are rejected or explicitly reconciled, never retargeted silently.
Order human decisions against publication and external dispatch at named broker boundaries. | Report effects already dispatched and possible compensation separately. | Stop cannot retroactively erase an external action that crossed its boundary first.
Provide an independent emergency channel with reserved execution and authentication. | Permit inspection, generation stop and fallback selection while the main broker is unhealthy. | A full mailbox or broken candidate cannot prevent the operator from stopping new effects.
Render exact candidate diffs, evidence, permissions, omissions and unresolved effects for review. | Bind approval to displayed digests and invalidate stale review sessions. | A user cannot approve one artifact and accidentally activate another.
Test confidentiality filtering through retrieval, summaries, exports, backups and restore. | Recompute current access decisions after restoration and cache reuse. | Previously visible data or historical grants cannot leak through stale derived indexes.
''')

group('SPC','Executable combined-system specifications','Shared transition model plus Go adapter correspondence','G03 G55 G56 G57 G58','P26 P27 P28 P29 P30',
'''Keep the existing bounded model results as prior evidence, not proof of a Go implementation. Extend a deterministic event engine with explicit clocks, random choices, I/O completions, failures and scheduling. Synctest helps with time and blocking but is not exhaustive scheduling. Model extraction/proof experiments remain scoped to supported semantics.''','''
Define safety and conditional progress invariants over actors, authority, heads, pins and operations. | Name each atomic transition and its durable/external boundary. | Every requirement maps to a model property and an observable implementation trace.
Build an explicit scheduler for transition choices with fake clock, I/O and randomness. | Use synctest only where its blocking model applies and keep real I/O outside deterministic claims. | A saved seed/choice trace reproduces the same modeled interleaving.
Explore bounded state spaces with symmetry/partial-order reductions only when justified. | Retain counterexamples, explored bounds and invariant-breaking mutants. | Passing finite exploration is reported with its bound rather than as universal proof.
Enumerate faults before/after commit, activation, checkpoint root and effect dispatch points. | Map each cut to allowed durable state and recovery action. | Crashes between commit and activation or GC and checkpoint creation have specified outcomes.
Generate language-schema coverage fixtures and hand-authored semantic conflict cases. | Include parser upgrades, embedded offsets, macro lineage and invalid source. | A coverage report lists every required field/operation and unresolved gap.
Run cancellation/publication, parser/rebase, GC/checkpoint and restore/authority scenarios end to end. | Compare implementation traces with the reference transition model. | The Go adapters satisfy the same allowed outcomes rather than merely passing unit mocks.
Attach demo and benchmark results to exact workload, build, evaluator and capability revisions. | Reject stale or reduced-scope evidence for current claims. | Every advertised property can be traced to reproducible acceptance artifacts.
''')

EXTRA_ROWS = '''
Pin the Go compatibility baseline | Record exact compiler/archive digest, minimum module language version and approved toolchain-update policy. | Exercise supported native and js/wasm builds with GOTOOLCHAIN auto-download disabled in hermetic jobs. | A clean environment uses only declared toolchain artifacts and rejects an unavailable required version. | GO-BLD-01 GO-FND-04
Audit transitive native closure | Traverse selected modules and inspect generated/embedded binaries beyond go list module output. | Classify cgo, purego, translated C, shared libraries, helper executables and system services per profile. | Every shipped executable/library has provenance, license, target and loader policy. | GO-BLD-05 GO-TDB-01
Qualify major-version migrations | Record current Turso, Goldmark, go-git, Podman and UI module paths as candidate observations. | Pin actual go.mod versions and compare API/schema changes before adding dependencies. | Archived paths and old README assumptions cannot enter a release manifest without explicit qualification. | GO-BLD-05
Separate optional module graphs | Prototype provider/backend submodules or build-tag packages without circular core imports. | Compare core binary/dependency closure with every optional adapter enabled independently. | Core/browser builds exclude unavailable native adapters and still satisfy declared capabilities. | GO-BLD-01 GO-BLD-03
Generate a native-aware SBOM | Merge module, generator, translated-code, embedded-payload and guest-image inventories. | Track licenses/notices for copied runtime code and ports, not only top-level modules. | SBOM contents match the actual release archive and identify out-of-band payload checksums. | GO-BLD-05 GO-REL-01
Make provider code generation reproducible | Pin schema generators, source inputs and formatting tools in a tools closure. | Rebuild generated Go/C/JS readers in a clean environment and compare outputs. | Provider schema evolution produces reviewable changes and no hidden network fetch. | GO-MSG-07 GO-BLD-07
Verify canonical bytes across runtimes | Build independent C/Go/browser encoders for the chosen bounded object schema. | Test map order, unknown fields, signed zero if allowed, Unicode, absent/null and integer limits. | All approved encoders produce identical digest inputs or reject the same unsupported value. | GO-IDN-05 GO-MEM-06
Qualify SDK transport behavior | Inspect exact model SDK retry, timeout, streaming-buffer and error-wrapping source. | Disable implicit retries where outcomes are ambiguous and map request/usage IDs into operation records. | Lost-response fixtures produce the intended settlement and billing-uncertainty state. | GO-HST-02 GO-OPS-03
Inventory every Go AST field | Generate a schema inventory from the pinned go/ast version and enumerate token/comment/directive gaps. | Add native-field preservation and source-chunk selectors without reducing nodes to shared generic facts. | Every required Go syntax field appears in the coverage report and survives no-op serialization. | GO-LNG-11 GO-CMP-03
Qualify Go module and workspace loading | Exercise go.mod/go.work, vendor mode, replace directives, local dependencies and test variants. | Capture go/packages driver invocations and supply declared overlays/materialized inputs under network denial. | A changed local replacement or workspace file invalidates the correct package universe. | GO-CMP-02 GO-LNG-07
Specify Go semantic identity across loads | Map types.Object, package IDs, instantiated types and method selections to harness identities. | Preserve separate universes for tests, build tags and toolchain/provider changes. | Two independent loads neither alias unrelated symbols nor lose justified correspondence. | GO-IDN-01 GO-CMP-04
Preserve Go directives and formatting | Build fixtures for go:embed, go:generate, build constraints, cgo preambles, line directives and compiler comments. | Compare dst-based printing, go/format and local source patches with explicit formatting intent. | Untouched regions retain required bytes and semantic directives remain attached correctly. | GO-CMP-03 GO-CMP-05
Qualify Go generics and analysis SSA | Cover type parameters, constraints, instantiation, interfaces, closures and incomplete packages. | Export SSA origins and conservative call/effect unknowns separately from optimization IR. | Unsupported reflection/unsafe/assembly behavior cannot certify complete no-call/no-effect results. | GO-CMP-07 GO-CTR-07
Design Go actor-frame generation subset | Specify supported suspension statements and captured durable value types before generating code. | Reject arbitrary stack capture, unbounded closure state and unsupported defer/control-flow semantics. | Generated transitions match handwritten reference traces across restart and schema migration. | GO-ACT-02 GO-CMP-11
Inspect current TypeScript native APIs | Obtain current release source and supported API documentation rather than archived staging-roadmap claims. | Compare public protocol, helper exporter and maintained internal-API fork with a Babel fidelity reference. | The chosen route has pinned fixtures, lifecycle rules and no unsupported stable-Go-API claim. | GO-LNG-03 GO-LNG-07
Evaluate incremental Go loading | Measure full go/packages reload versus retained worker/package snapshots after local and configuration edits. | Use dependency receipts and provider-generation fences around cache reuse. | Reuse yields equivalent required facts and reports memory retained by old package universes. | GO-CMP-09 GO-QRY-04
Audit Turso loader and ABI | Inspect platform payload resolution, extraction path, library permissions and ABI version checking. | Test missing/corrupt/wrong-architecture libraries and fail closed before opening authoritative state. | A hostile search path cannot substitute a library and unsupported targets fail explicitly. | GO-TDB-01 GO-TDB-02
Audit FFI pointer and callback ownership | Specify copied bytes, pinned buffers, opaque handles, callbacks and foreign-thread entry for every binding. | Compare purego and cgo behavior using exact supported targets and native sanitizer fixtures. | No native code retains invalid Go memory or calls a released callback after cancellation. | GO-CTR-02 GO-SEC-06
Qualify FFI cancellation and blocking | Interrupt long queries/parses through supported native APIs or killable worker boundaries. | Track thread/connection state after cancellation and prohibit reuse until safe settlement. | A blocked native call cannot consume all control/recovery capacity indefinitely. | GO-TDB-04 GO-OPS-06
Compare FFI with sidecar failure containment | Run the same parser/database workload in-process and behind a worker protocol. | Measure serialization, startup, crash blast radius and total RSS including workers. | The route decision names required security and recovery properties, not only call overhead. | GO-LNG-05 GO-PRF-09
Build full Clang exporter coverage | Enumerate required tokens, macro records, template/type facts, CFG and source/IR mappings. | Implement missing exporter fields in a pinned C++ helper with generated Go readers. | A libclang-only route is accepted only if it actually covers the required inventory. | GO-CMP-01 GO-LNG-11
Build Rust helper compatibility ledger | Pin rust-analyzer syntax/HIR APIs, schema mappings, cfg inputs and proc-macro protocol. | Import upstream fixtures and isolate procedural macro/build-script execution. | An upstream upgrade cannot silently change identity or reduce macro/source coverage. | GO-LNG-07 GO-IDN-06
Build Python syntax/semantic correspondence | Pair LibCST snapshots with a qualified type-analysis provider under a pinned Python/import environment. | Map provider-local copied nodes to durable source occurrences and label dynamic uncertainty. | CST metadata is never presented as proof of all runtime bindings or call targets. | GO-LNG-07 GO-IDN-03
Qualify embedded Babel/Markdown runtimes | Bundle the exact required packages for Goja and Sobek and retain Node/browser reference outputs. | Test module/host APIs, interruption, plugin node coverage, printer behavior and memory exhaustion. | Embedded JS is adopted only after the full package corpus passes and containment limits are explicit. | GO-LNG-03 GO-MD-02
Measure GC cost of the rich graph | Compare pointer-rich AST retention with packed integer-index blocks and leased native snapshots. | Capture heap, allocation, stack and GC profiles over many revisions and concurrent queries. | Any compact representation preserves full logical fields and reports retained bytes after release. | GO-MEM-03 GO-PRF-03
Prevent slice and pool alias leaks | Review every async boundary for subslices, shared maps, pooled buffers and captured closures. | Add targeted mutation/reuse fixtures and charge full backing capacity when borrowed. | Publishing a message/frame freezes its logical value despite sender buffer reuse. | GO-MEM-01 GO-ACT-05
Account for memory outside Go | Aggregate native allocations, mmap regions, child RSS, guest memory and browser linear memory. | Compare runtime metrics with OS/backend measurements under representative peaks. | Resource admission does not rely on GOMEMLIMIT as a total-process hard limit. | GO-ACT-07 GO-PRF-03
Bound timers and goroutine lifetimes | Track contexts, timers, channels and spawned workers by owner/generation. | Stress cancelled waits, closed streams, abandoned subscriptions and restart loops. | Quiescence returns counts to declared baselines without relying only on process exit. | GO-ACT-06 GO-CTR-05
Design explicit resource leases | Give rows, connections, provider snapshots, files, PTYs and JS callbacks idempotent Close/release contracts. | Add ownership-transfer records and crash expiry where resources cross process boundaries. | GC/finalizers are not required for correctness or bounded recovery of scarce resources. | GO-MEM-05 GO-OPS-05
Benchmark actor runtime integration | Implement the same durable turn fixture using custom scheduling and candidate frameworks. | Measure bytes, fairness, cancellation and inbox/outbox persistence rather than upstream microbenchmarks. | A framework is selected only when it preserves the harness protocol without hidden unbounded queues. | GO-ACT-04 GO-PRF-06
Check scheduler reproducibility boundaries | Separate deterministic transition ordering from ordinary Go runtime scheduling. | Build fake I/O/time sources and record scheduler choices; use synctest for supported blocking tests. | A deterministic-test claim states which external/native behaviors remain outside the model. | GO-SPC-02 GO-LIV-07
Evaluate small-kernel verification | Select authority dispatch, ownership transfer or generation-fence functions for Gobra/behavioral-model experiments. | Document supported Go subset, trusted adapters and correspondence to executable code. | Verification results are scoped and do not imply proof of FFI, runtime or the entire harness. | GO-SPC-01 GO-CTR-02
Qualify the js/wasm module graph | Compile the intended browser core with real dependencies and enumerate unsupported imports. | Pin compiler/runtime JS pair and test worker startup across supported browsers. | Browser support is based on actual builds and behavior rather than pure-Go labels. | GO-WEB-01 GO-BLD-03
Specify JS callback and buffer lifetime | Wrap syscall/js handles behind a registry with generation, ownership and explicit release. | Define structured-clone versus transferable-buffer semantics and reject stale callbacks. | Worker replacement/cancellation cannot leak callback roots or reuse detached buffers. | GO-WEB-02 GO-MEM-01
Qualify browser database atomicity | Test selected SQLite Wasm VFS/OPFS mode under two tabs, quota pressure and forced termination. | Record worker requirements, locking, storage persistence grants and unsupported browser modes. | A reported durable publication survives the stated failure model or is honestly scoped weaker. | GO-WEB-04 GO-TDB-07
Design offline authority semantics | Separate offline proposal creation from permission to perform remote effects after reconnect. | Revalidate grants, plan revisions and unresolved operations against the current broker epoch. | Restored browser state cannot redispatch an old privileged operation automatically. | GO-WEB-05 GO-HUM-07
Measure browser-local language closure | Build required Markdown/JS/Go provider fixtures in actual browser workers where feasible. | List remote-only operations, toolchain/export-data needs and explicit source disclosure. | Browser demos distinguish local execution from remote-assisted analysis per operation. | GO-LNG-10 GO-WEB-08
Qualify TinyGo as a separate experiment | Pin a current TinyGo release and compile the exact reduced candidate package graph. | Execute encoding, cancellation, reflection and provider fixtures rather than relying on old support tables. | Unsupported semantics remain visible and cannot redefine the standard Go profile's completion criteria. | GO-WEB-01 GO-PRF-02
Design UI-to-broker review binding | Bind every diff/approval/stop action to exact object digests, revisions and authenticated command IDs. | Support stale-view refresh, reconnect cursors and complete decision receipts. | An old browser tab cannot approve a changed proposal or lose a stop request silently. | GO-WEB-06 GO-HUM-06
Qualify desktop and terminal shells | Compare embedded web UI, Bubble Tea and optional Wails using explicit host/runtime closure. | Keep all durable state and authority in the broker regardless of UI framework. | The chosen UI adds measured value without hiding webview/system dependencies or weakening review semantics. | GO-REL-02 GO-WEB-06
Define Go executable activation handoff | Build candidate process manifests and supervised socket/port ownership transfer. | Coordinate checkpoint, generation selection, readiness and rollback without in-process plugin mutation. | A crash at every handoff point leaves one authorized generation and a usable fallback. | GO-RCV-02 GO-UPG-02
Preserve independent repair compatibility | Define a minimal backup/activation manifest readable by an older retained repair binary. | Test restoring current state using retained decoders without loading optional provider SDKs. | Main-runtime/database startup failure cannot disable backup verification and version selection. | GO-UPG-05 GO-REL-04
Qualify update metadata and trust rotation | Evaluate go-tuf v2 against offline, expired, rollback and compromised-repository cases. | Keep release authenticity distinct from candidate acceptance and live capability authority. | A signed but incompatible or unauthorized self-update is rejected. | GO-REL-05 GO-HUM-02
Test cross-language protocol conformance | Run C/Go/JS codecs and transition adapters against shared malformed and valid message fixtures. | Preserve unknown optional fields and reject unsupported mandatory features during coexistence. | A Go rewrite can interoperate without reinterpreting historical identities or acceptance records. | GO-MSG-07 GO-UPG-03
Audit storage alternatives as named profiles | Compare Turso, modernc and ncruces with identical transaction/backup/cancellation fixtures. | Record actual backend changes, licenses, native closure, target support and memory costs. | Selection never treats all SQLite-compatible engines as behaviorally interchangeable. | GO-TDB-08 GO-PRF-09
Keep search indexes disposable and scoped | Evaluate lexical storage first, then optional vector routes with full native dependency accounting. | Enforce visibility and freshness filtering before results enter context or negative queries. | Index lag or ACL filtering cannot create an authoritative global absence claim. | GO-MD-08 GO-QRY-03
Create package qualification evidence records | Store documented, source-inspected, compiled, behavior-tested, fault-tested and measured statuses separately. | Link each package/profile decision to exact versions, test artifacts and a maintenance owner. | A successful documentation lookup cannot be mistaken for an installed or production-qualified dependency. | GO-BLD-05 GO-VAL-01
Run the C-versus-Go decision gate | Execute one complete constrained-edit/cancellation/conflict/update/browser scenario on equivalent contracts. | Publish full fidelity, dependency, resource and recovery results with uncertainty and unresolved gaps. | The language choice is supported by retained evidence rather than assumed compile-time or footprint advantages. | GO-DEM-01 GO-DEM-04 GO-DEM-05 GO-PRF-09
'''

TITLE_OVERRIDES = {
'FND-04':'Record supported Go targets and retained C language coverage.',
'BLD-02':'Create small explicit Go interfaces and shared wire contracts.',
'MSG-07':'Generate Go message types and cross-language protocol validators.',
'TDB-01':'Pin the Turso engine, Go driver and native ABI closure.',
'TDB-02':'Implement a narrow Go storage adapter.',
'LNG-01':'Define the shared Go analysis port and C-compatible protocol.',
'LNG-03':'Prototype rich JS tooling behind the Go provider interface.',
'GIT-01':'Qualify Go Git integration behind a narrow projection interface.',
'SEC-06':'Apply Go ownership/race checks and native memory-safety verification.',
'WEB-01':'Run the Go core in a Web Worker.',
}

def render():
    base_ids = {t['id'] for t in BASE}
    assert base_ids == set(DETAILS), (base_ids-set(DETAILS), set(DETAILS)-base_ids)
    existing = json.loads(ROOT.joinpath('c-agent-harness-design/research/task-dispositions.json').read_text())
    existing = {t['id']:t for t in existing['tasks']}
    tasks = []
    for t in BASE:
        code = t['id'].split('-')[0]
        g = GROUPS[code]
        d = DETAILS[t['id']]
        tid = 'GO-'+t['id']
        if t['id']=='FND-01': deps=[]
        elif t['id']=='BLD-01': deps=['GO-FND-01']
        elif t['id']=='REV-01': deps=['GO-BLD-01']
        elif t['id'].endswith('-01'): deps=['GO-REV-01'] if code!='FND' else ['GO-FND-01']
        else: deps=['GO-'+code+'-01']
        rec = dict(id=tid, original_id=t['id'], title=TITLE_OVERRIDES.get(t['id'],t['title']),
                   status='open', workstream=code, original_requirement=t['body'],
                   route=g['route'], prerequisites=deps, steps=d['steps'], acceptance=d['acceptance'],
                   source_ids=g['sources'], paper_ids=existing.get(t['id'],{}).get('papers',g['papers']),
                   file=f'backlog/{code.lower()}.md', evidence_required=True)
        tasks.append(rec)
    extra = []
    source_sets = ['G01 G02 G21 G22 G43 G47 G48 G61','G05 G06 G07 G12 G13','G14 G15 G17 G18 G19 G20 G21 G26 G27','G03 G04 G33 G34 G55 G57 G58','G51 G52 G53 G54 G63 G64','G21 G23 G24 G48 G50 G59 G60']
    for i,line in enumerate(EXTRA_ROWS.strip().splitlines(),1):
        title,a,b,test,deps=line.split(' | ')
        extra.append(dict(id=f'GEX-{i:02}',title=title,status='open',workstream='GEX',
                          route='Go-specific qualification or implementation',prerequisites=deps.split(),
                          steps=[a,b],acceptance=test,source_ids=source_sets[(i-1)//8].split(),
                          paper_ids=[],file='backlog/go-specific.md',evidence_required=True))
    assert len(extra)==48
    all_tasks=tasks+extra
    all_ids={t['id'] for t in all_tasks}
    for t in all_tasks:
        assert set(t['prerequisites']) <= all_ids
    def body(t):
        s=f"## {t['id']}\n\n**{t['title']}**\n\nStatus: **open**. Route: {t['route']}.\n\n"
        if t.get('original_id'):
            s+=f"C trace: `{t['original_id']}`. The original obligation is retained below; the Go work explicitly replaces language-specific mechanics where necessary.\n\n> "+t['original_requirement'].replace('\n','\n> ')+"\n\n"
        s+='Prerequisites: '+(', '.join('`'+x+'`' for x in t['prerequisites']) or 'requirements baseline; no implementation prerequisite')+'. These are minimum entry dependencies; the original contract and named acceptance gates still apply.\n\n'
        s+='Go implementation work:\n\n'+''.join('- [ ] '+x+'\n' for x in t['steps'])
        s+='\nAcceptance evidence to produce:\n\n- [ ] '+t['acceptance']+'\n'
        s+=f"\nDeliverable: a versioned design/implementation change and evidence record keyed by `{t['id']}`, including exact candidate, provider/toolchain profile, fixture inputs, observed outcomes and unresolved limits. Research alone does not satisfy this gate.\n\n"
        s+='Package/source inputs: '+', '.join('['+x+'](../research/package-catalog.md)' for x in t['source_ids'])+'.\n'
        if t['paper_ids']:
            s+='Inherited theory: '+', '.join(t['paper_ids'])+' in the [C reading ledger](../../c-agent-harness-design/research/reading-ledger.md).\n'
        if t.get('original_id') in existing:
            s+=f"Task-specific prior research: [{t['original_id']}](../../c-agent-harness-design/research/tasks/{t['original_id']}.md).\n"
        return s+'\n'
    for code,g in GROUPS.items():
        ts=[t for t in tasks if t['workstream']==code]
        s=f"# {g['name']}\n\n{len(ts)} Go counterparts; all implementation work remains open.\n\n## Workstream contract\n\n{g['contract']}\n\n"
        s+='Package routes and current observations: [catalog](../research/package-catalog.md). Architectural contracts: [module boundaries](../01-modules-and-contracts.md), [implementation order](../14-implementation-order.md).\n\n'
        s+=''.join(body(t) for t in ts)
        OUT.joinpath(f'backlog/{code.lower()}.md').write_text(s)
    OUT.joinpath('backlog/go-specific.md').write_text('# Additional Go-specific deep todos\n\n48 new tasks beyond the 299 C counterparts. All are open. These isolate Go runtime, tooling, FFI, browser and package-qualification risks rather than claiming an existing library resolves them.\n\n'+''.join(body(t) for t in extra))
    OUT.joinpath('backlog/tasks.json').write_text(json.dumps(dict(design_revision=1,research_date='2026-10-07',status='proposed; implementation open',tasks=all_tasks),indent=2)+'\n')
    idx='# Go implementation backlog\n\n**347 open tasks: 299 explicit C counterparts and 48 additional Go tasks.** Each contains retained scope, Go work, minimum prerequisites, acceptance evidence and research references. Dependencies below are entry prerequisites, not permission to omit later semantic acceptance gates.\n\n'
    idx+='| Workstream | Tasks | File |\n|---|---:|---|\n'
    for code,g in GROUPS.items():
        n=sum(t['workstream']==code for t in tasks)
        idx+=f"| {code} — {g['name']} | {n} | [{code.lower()}.md]({code.lower()}.md) |\n"
    idx+='| GEX — Additional Go-specific work | 48 | [go-specific.md](go-specific.md) |\n\n'
    idx+='## Task index\n\n| Go task | C obligation | Title |\n|---|---|---|\n'
    for t in all_tasks:
        file=t['file'].split('/')[-1]
        idx+=f"| [{t['id']}]({file}#{t['id'].lower()}) | {t.get('original_id','new Go task')} | {t['title']} |\n"
    OUT.joinpath('backlog/README.md').write_text(idx)
    trace={'baseline_count':len(BASE),'go_counterparts':len(tasks),'additional_go_tasks':len(extra),
           'missing_baseline_ids':sorted(base_ids-{t['original_id'] for t in tasks}),
           'mapping':[{'c_id':t['original_id'],'go_id':t['id'],'file':t['file']} for t in tasks]}
    OUT.joinpath('backlog/coverage.json').write_text(json.dumps(trace,indent=2)+'\n')
    print(json.dumps({'counterparts':len(tasks),'additional':len(extra),'workstreams':len(GROUPS)}))

if __name__=='__main__':
    render()
