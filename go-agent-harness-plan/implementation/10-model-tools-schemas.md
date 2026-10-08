# Model streams, tool schemas and effect settlement

Revision 2. **Design and deep todos; all implementation remains open.**

**Integration decision:** Wrap provider/MCP SDKs; implement one durable operation ledger and schema admission layer.

**API surface to qualify:** Provider retry options including WithMaxRetries; MCP sessions/tools/cancellation; jsonschema Compiler.AddResource/UseLoader; harness StreamAssembler and OperationLedger.

## Proposed design

Normalize provider events into an append-only stream with invocation ID, attempt generation, provider request ID when available, local sequence, event kind and raw artifact reference. Partial tool arguments are untrusted fragments. Assemble them under byte/depth/time limits and parse only when the provider declares the request complete. Syntax validation, schema validation, authority checks and dispatch are distinct states. A displayed fragment must never be interpreted as an executable request.

An operation moves through proposed, validated, admitted, dispatch-intent-recorded, dispatched, running, settling and terminal states. Terminal outcomes distinguish succeeded, failed-before-effect, cancelled-before-effect, effect-completed-after-cancel and unresolved. Provider/model response states are separate from tool effect states. A stopped model stream cannot prove that an already dispatched tool stopped. Store exact schemas, policy/configuration revisions and accepted arguments with each dispatch intent.

Choose one retry owner. Configure SDK retries explicitly; where the harness owns the retry budget, disable transparent retries using the supported option and document any transport behavior that remains. A network timeout may leave execution and billing unknown. Reuse provider idempotency keys only where the particular endpoint supports their documented semantics; otherwise reconcile or expose uncertainty. Charge retries, partial responses and speculative calls to the run's budget, with estimates distinguished from provider-confirmed usage.

JSON Schema compilation is also an input-loading operation. G84 exposes custom loaders/resources; use an allowlisted, revision-pinned resource store instead of ambient URI fetching. Record dialect, vocabulary, reference closure and format/content-assertion policy. Bound schema size, recursion and validation work using a qualified mechanism; a context argument alone is insufficient if the chosen evaluator cannot interrupt. Unsupported mandatory keywords fail qualification rather than silently weakening a tool contract.

MCP provides transport and tool interfaces, not the harness's effect settlement proof. Bind sessions to authority and generation, negotiate capabilities, and treat reconnects as new transport epochs. Late replies land in the original operation's evidence record. They may complete settlement, but cannot advance a superseded plan attempt. Artifact handles carry immutable revision, media type, size, visibility and retention; raw server URLs or paths are not automatically reusable capabilities.

The algorithms, harness types and acceptance rules above are proposed engineering contracts. Package observations are attributed to the source IDs; they do not establish that this integration already works.

## Implementation tasks

## GDX-055

**Implement bounded stream assembly** — status: open.

**Entry prerequisites:** [GO-OPS-01](../backlog/ops.md#go-ops-01), [GO-OPS-02](../backlog/ops.md#go-ops-02), [GDX-057](../implementation/10-model-tools-schemas.md#gdx-057).

**Implementation work:**

- [ ] Persist normalized provider events and assemble argument fragments with size, nesting, sequencing and timeout checks.
- [ ] Advance to a complete request only on the provider-specific completion event and retain malformed/interrupted fragments as evidence.

**Failure cases to exercise:** Repeated event, malformed UTF-8/JSON, interrupted arguments, completion without matching call ID.

**Acceptance gate:**

- [ ] Partial or duplicate stream fragments can never dispatch a tool.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G43 — OpenAI Go SDK](https://github.com/openai/openai-go): primary documentation inspected.
- [G44 — Anthropic Go SDK](https://github.com/anthropics/anthropic-sdk-go): primary documentation inspected.
- [G45 — Google GenAI Go SDK](https://github.com/googleapis/go-genai): primary documentation inspected.
- [G88 — OpenAI Go request options](https://github.com/openai/openai-go/blob/main/option/requestoption.go): primary API documentation inspected.

**Inherited theoretical basis:** [P04 — The Instruction Hierarchy: Training LLMs to Prioritize Privileged Instructions](https://arxiv.org/html/2404.13208v1), [P21 — Implementing Linearizability at Large Scale and Low Latency](https://web.stanford.edu/~ouster/cgi-bin/papers/rifl.pdf), [P22 — Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](https://www.usenix.org/system/files/osdi22-sethi.pdf), [P26 — Linearizability: A Correctness Condition for Concurrent Objects](https://www.cs.cmu.edu/~wing/publications/HerlihyWing90.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-056

**Implement a single retry and budget owner** — status: open.

**Entry prerequisites:** [GO-OPS-03](../backlog/ops.md#go-ops-03), [GO-PLN-03](../backlog/pln.md#go-pln-03), [GDX-055](../implementation/10-model-tools-schemas.md#gdx-055).

**Implementation work:**

- [ ] Audit SDK retry defaults/options and configure them explicitly for each provider route.
- [ ] Record retry decisions, idempotency support, local estimates and provider-confirmed usage separately.

**Failure cases to exercise:** Timeout after acceptance, hidden SDK retry, rate-limit loop, missing usage trailer.

**Acceptance gate:**

- [ ] A lost response cannot silently cause an unbounded retry or a false claim of no execution/no billing.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G43 — OpenAI Go SDK](https://github.com/openai/openai-go): primary documentation inspected.
- [G44 — Anthropic Go SDK](https://github.com/anthropics/anthropic-sdk-go): primary documentation inspected.
- [G45 — Google GenAI Go SDK](https://github.com/googleapis/go-genai): primary documentation inspected.
- [G88 — OpenAI Go request options](https://github.com/openai/openai-go/blob/main/option/requestoption.go): primary API documentation inspected.

**Inherited theoretical basis:** [P15 — Dominant Resource Fairness: Fair Allocation of Multiple Resource Types](https://www.usenix.org/events/nsdi11/tech/full_papers/Ghodsi.pdf), [P16 — Resource Containers: A New Facility for Resource Management in Server Systems](https://www.usenix.org/events/osdi99/full_papers/banga/banga.pdf), [P21 — Implementing Linearizability at Large Scale and Low Latency](https://web.stanford.edu/~ouster/cgi-bin/papers/rifl.pdf), [P25 — Macaroons: Cookies with Contextual Caveats for Decentralized Authorization in the Cloud](https://theory.stanford.edu/~ataly/Papers/macaroons.pdf), [P26 — Linearizability: A Correctness Condition for Concurrent Objects](https://www.cs.cmu.edu/~wing/publications/HerlihyWing90.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-057

**Implement sealed schema compilation** — status: open.

**Entry prerequisites:** [GO-CTR-03](../backlog/ctr.md#go-ctr-03), [GO-SEC-02](../backlog/sec.md#go-sec-02), [GDX-079](../implementation/14-policy-context-observability.md#gdx-079).

**Implementation work:**

- [ ] Load schema references from a versioned allowlist using AddResource/custom loaders and record dialect/vocabulary closure.
- [ ] Enforce compilation/validation limits and qualify format/content policies against adversarial schema fixtures.

**Failure cases to exercise:** Recursive reference, remote URI, pathological expression, unsupported keyword or format.

**Acceptance gate:**

- [ ] Schema evaluation cannot fetch arbitrary remote resources or accept a mandatory unsupported contract silently.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G84 — JSON Schema Go compiler](https://pkg.go.dev/github.com/santhosh-tekuri/jsonschema/v6): primary API documentation inspected.

**Inherited theoretical basis:** [P04 — The Instruction Hierarchy: Training LLMs to Prioritize Privileged Instructions](https://arxiv.org/html/2404.13208v1), [P10 — A Theory of Name Resolution](https://eelcovisser.org/publications/2015/NeronTVW15.pdf), [P12 — Verifying Semantic Conflict-Freedom in Three-Way Program Merges](https://arxiv.org/pdf/1802.06551), [P17 — Hazard Pointers: Safe Memory Reclamation for Lock-Free Objects](https://www.cs.otago.ac.nz/cosc440/readings/hazard-pointers.pdf), [P18 — CETS: Compiler-Enforced Temporal Safety for C](https://acg.cis.upenn.edu/papers/ismm10_cets.pdf), [P22 — Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](https://www.usenix.org/system/files/osdi22-sethi.pdf), [P25 — Macaroons: Cookies with Contextual Caveats for Decentralized Authorization in the Cloud](https://theory.stanford.edu/~ataly/Papers/macaroons.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-058

**Implement MCP session and cancellation fencing** — status: open.

**Entry prerequisites:** [GO-MSG-04](../backlog/msg.md#go-msg-04), [GO-OPS-06](../backlog/ops.md#go-ops-06), [GDX-055](../implementation/10-model-tools-schemas.md#gdx-055), [GDX-059](../implementation/10-model-tools-schemas.md#gdx-059).

**Implementation work:**

- [ ] Bind session capabilities and tool schemas to authority/revision and reject stale transport-generation requests.
- [ ] Persist dispatch/settlement independently of session reconnect and route cancellation as a request whose outcome is observed.

**Failure cases to exercise:** Disconnect after dispatch, server ignores cancel, changed schema on reconnect, duplicate late result.

**Acceptance gate:**

- [ ] Reconnection or cancellation acknowledgement cannot erase an unresolved effect.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G89 — MCP Go operation API](https://pkg.go.dev/github.com/modelcontextprotocol/go-sdk/mcp): primary API documentation inspected.

**Inherited theoretical basis:** [P14 — Provenance Semirings](https://www.cs.ucdavis.edu/~green/papers/pods07.pdf), [P18 — CETS: Compiler-Enforced Temporal Safety for C](https://acg.cis.upenn.edu/papers/ismm10_cets.pdf), [P21 — Implementing Linearizability at Large Scale and Low Latency](https://web.stanford.edu/~ouster/cgi-bin/papers/rifl.pdf), [P22 — Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](https://www.usenix.org/system/files/osdi22-sethi.pdf), [P26 — Linearizability: A Correctness Condition for Concurrent Objects](https://www.cs.cmu.edu/~wing/publications/HerlihyWing90.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-059

**Implement artifact and late-result destinations** — status: open.

**Entry prerequisites:** [GO-OPS-05](../backlog/ops.md#go-ops-05), [GO-CTX-04](../backlog/ctx.md#go-ctx-04), [GDX-002](../implementation/01-storage-publication.md#gdx-002).

**Implementation work:**

- [ ] Store late output under its original operation/attempt with provenance, retention and visibility labels.
- [ ] Expose immutable artifact handles through brokered reads and reject expired or mismatched generation references.

**Failure cases to exercise:** Reply after goal amendment, artifact GC race, mutable URL content, cross-run handle reuse.

**Acceptance gate:**

- [ ] A cancelled attempt can settle its effects without advancing a replacement attempt or leaking its output.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G89 — MCP Go operation API](https://pkg.go.dev/github.com/modelcontextprotocol/go-sdk/mcp): primary API documentation inspected.
- [G66 — database/sql lifecycle API](https://pkg.go.dev/database/sql): primary API documentation inspected.

**Inherited theoretical basis:** [P01 — MemGPT: Towards LLMs as Operating Systems](https://arxiv.org/html/2310.08560v2), [P14 — Provenance Semirings](https://www.cs.ucdavis.edu/~green/papers/pods07.pdf), [P16 — Resource Containers: A New Facility for Resource Management in Server Systems](https://www.usenix.org/events/osdi99/full_papers/banga/banga.pdf), [P20 — Venti: A New Approach to Archival Storage](https://www.usenix.org/legacy/events/fast02/quinlan/quinlan_html/), [P22 — Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](https://www.usenix.org/system/files/osdi22-sethi.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-060

**Exercise end-to-end operation state machines** — status: open.

**Entry prerequisites:** [GO-SPC-02](../backlog/spc.md#go-spc-02), [GO-OPS-07](../backlog/ops.md#go-ops-07), [GDX-055](../implementation/10-model-tools-schemas.md#gdx-055), [GDX-056](../implementation/10-model-tools-schemas.md#gdx-056), [GDX-057](../implementation/10-model-tools-schemas.md#gdx-057), [GDX-058](../implementation/10-model-tools-schemas.md#gdx-058), [GDX-059](../implementation/10-model-tools-schemas.md#gdx-059), [GDX-051](../implementation/09-actor-admission.md#gdx-051).

**Implementation work:**

- [ ] Generate traces covering stream interruption, cancellation, retry, dispatch, external completion and publication.
- [ ] Compare SDK adapters to the shared allowed-outcome model and retain provider-specific uncertainty cases.

**Failure cases to exercise:** Stop racing dispatch, duplicate success, crash between intent and send, late result after publication.

**Acceptance gate:**

- [ ] Every dispatched operation reaches a known terminal or explicitly unresolved state with an owner for reconciliation.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G56 — rapid](https://pkg.go.dev/pgregory.net/rapid): primary documentation inspected.
- [G88 — OpenAI Go request options](https://github.com/openai/openai-go/blob/main/option/requestoption.go): primary API documentation inspected.
- [G89 — MCP Go operation API](https://pkg.go.dev/github.com/modelcontextprotocol/go-sdk/mcp): primary API documentation inspected.

**Inherited theoretical basis:** [P22 — Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](https://www.usenix.org/system/files/osdi22-sethi.pdf), [P27 — Finding and Reproducing Heisenbugs in Concurrent Programs](https://www.usenix.org/events/osdi08/tech/full_papers/musuvathi/musuvathi.pdf), [P28 — FoundationDB: A Distributed Unbundled Transactional Key Value Store](https://www.foundationdb.org/files/fdb-paper.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.
