# Policy, context, planning and durable evidence

Revision 2. **Design and deep todos; all implementation remains open.**

**Integration decision:** Use CEL/telemetry libraries behind narrow adapters; implement authority, context and evidence semantics.

**API surface to qualify:** cel-go checked programs/ContextEval/CostLimit; receipt-bearing immutable evaluation inputs; context manifests; durable audit ledger distinct from sampled telemetry.

## Proposed design

An authorization evaluator consumes an immutable policy revision, explicit principal/grant epoch, action, object visibility and tracked environment facts. CEL [G85](https://pkg.go.dev/github.com/google/cel-go/cel) is a candidate expression evaluator. Its cost controls do not replace memory, host-call or external-effect limits. Admit only reviewed functions; make query-backed facts explicit receipt-bearing inputs. A policy helper must not silently perform arbitrary network or filesystem access. Unknown/incomplete facts have policy-specific deny/defer semantics and never coerce to success.

Policy changes are authority-checked operations with exact preimage, decision, reason and scope. They increment affected authority epochs and fence relevant not-yet-dispatched operations or not-yet-accepted proposals. Human pause, stop, grant withdrawal, goal amendment and rejection are different commands. Persist the exact command and its accepted ordering point. If an external effect has already crossed its dispatch point, report that fact and settle it; do not pretend a later stop retroactively prevented it.

Every model invocation stores a context manifest: instruction layers and their authority, task/plan revisions, conversation event range, tool schemas, retrieved fact/source revisions, query receipts, budget allocation, selected fragments, omissions and compaction lineage. A summary may quote untrusted instructions only with their provenance; it cannot promote them to policy. Compaction emits coverage of obligations and links to retained source ranges, with unresolved ambiguity explicit. Context invalidation is selective but sound: changed grants, task goals and required evidence may force rebuilding before dispatch.

Planning distinguishes goal, method, attempt and satisfaction evidence. Joins consume typed attempt outcomes; implementation completion is not goal proof. Conditional branches depend on qualified query values/coverage. Replanning carries over a result only when its receipts, authority and acceptance criteria still validate. Documentation is Markdown with native syntax detail plus typed obligations and links, so a stale 'done' sentence cannot override task evidence. Search visibility/freshness is itself a receipt-bearing input.

Operational telemetry can be sampled and lossy within its declared purpose. Acceptance records, authority changes, dispatch intents, publication outcomes and recovery decisions cannot depend on sampled traces being present. Persist the minimal critical audit record before the corresponding atomicity point and export telemetry asynchronously. Redact sensitive payloads according to visibility while retaining digest/reference evidence. Reconstruct causality from durable IDs and revisions, not wall-clock ordering alone.

The algorithms, harness types and acceptance rules above are proposed engineering contracts. Package observations are attributed to the source IDs; they do not establish that this integration already works.

## Implementation tasks

## GDX-079

**Implement bounded receipt-bearing policy evaluation** — status: open.

**Entry prerequisites:** [GO-HUM-01](../backlog/hum.md#go-hum-01), [GO-SEC-02](../backlog/sec.md#go-sec-02), [GDX-043](../implementation/08-query-receipt-engine.md#gdx-043).

**Implementation work:**

- [ ] Compile pinned CEL policies with an allowlist of functions and explicit immutable inputs/coverage.
- [ ] Apply qualified execution limits and record the exact policy, input receipts and decision, including unknown/defer outcomes.

**Failure cases to exercise:** Unknown fact coerced to true, stale grant epoch, custom function I/O, cost limit mistaken for memory limit.

**Acceptance gate:**

- [ ] Missing facts or an unbounded host callback cannot silently grant authority.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G85 — CEL-Go evaluation API](https://pkg.go.dev/github.com/google/cel-go/cel): primary API documentation inspected.

**Inherited theoretical basis:** [P04 — The Instruction Hierarchy: Training LLMs to Prioritize Privileged Instructions](https://arxiv.org/html/2404.13208v1), [P14 — Provenance Semirings](https://www.cs.ucdavis.edu/~green/papers/pods07.pdf), [P18 — CETS: Compiler-Enforced Temporal Safety for C](https://acg.cis.upenn.edu/papers/ismm10_cets.pdf), [P25 — Macaroons: Cookies with Contextual Caveats for Decentralized Authorization in the Cloud](https://theory.stanford.edu/~ataly/Papers/macaroons.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-080

**Implement authority-checked policy amendments** — status: open.

**Entry prerequisites:** [GO-HUM-02](../backlog/hum.md#go-hum-02), [GO-HUM-04](../backlog/hum.md#go-hum-04), [GDX-079](../implementation/14-policy-context-observability.md#gdx-079), [GDX-004](../implementation/01-storage-publication.md#gdx-004).

**Implementation work:**

- [ ] Require a valid higher/equivalent authorized change operation with policy preimage, scope and exact human/agent decision provenance.
- [ ] Update authority epochs and fence affected preparation, dispatch and publication paths at named atomicity points.

**Failure cases to exercise:** Concurrent grant withdrawal, policy text injection, stale approval, amendment after dispatch.

**Acceptance gate:**

- [ ] Editing policy Markdown alone cannot increase a run's authority.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G85 — CEL-Go evaluation API](https://pkg.go.dev/github.com/google/cel-go/cel): primary API documentation inspected.
- [G67 — Turso v0.8.2 driver implementation](https://github.com/tursodatabase/turso/blob/bindings/go/v0.8.2/bindings/go/driver_db.go): pinned implementation sections inspected.

**Inherited theoretical basis:** [P04 — The Instruction Hierarchy: Training LLMs to Prioritize Privileged Instructions](https://arxiv.org/html/2404.13208v1), [P21 — Implementing Linearizability at Large Scale and Low Latency](https://web.stanford.edu/~ouster/cgi-bin/papers/rifl.pdf), [P22 — Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](https://www.usenix.org/system/files/osdi22-sethi.pdf), [P25 — Macaroons: Cookies with Contextual Caveats for Decentralized Authorization in the Cloud](https://theory.stanford.edu/~ataly/Papers/macaroons.pdf), [P26 — Linearizability: A Correctness Condition for Concurrent Objects](https://www.cs.cmu.edu/~wing/publications/HerlihyWing90.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-081

**Implement inspectable context manifests** — status: open.

**Entry prerequisites:** [GO-CTX-01](../backlog/ctx.md#go-ctx-01), [GO-CTX-03](../backlog/ctx.md#go-ctx-03), [GDX-043](../implementation/08-query-receipt-engine.md#gdx-043), [GDX-048](../implementation/08-query-receipt-engine.md#gdx-048).

**Implementation work:**

- [ ] Persist exact instruction/task/schema/source selections, receipts, omissions and budget decisions before model dispatch.
- [ ] Validate required dependencies and authority epochs when reusing or rebuilding an invocation context.

**Failure cases to exercise:** Stale retrieved node, changed task goal, missing tool schema, invisible omission.

**Acceptance gate:**

- [ ] A model response can be traced to the actual accepted inputs and missing context cannot be silently represented as complete.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G36 — Salsa algorithm](https://salsa-rs.github.io/salsa/reference/algorithm.html): primary documentation inspected.
- [G84 — JSON Schema Go compiler](https://pkg.go.dev/github.com/santhosh-tekuri/jsonschema/v6): primary API documentation inspected.

**Inherited theoretical basis:** [P01 — MemGPT: Towards LLMs as Operating Systems](https://arxiv.org/html/2310.08560v2), [P02 — Lost in the Middle: How Language Models Use Long Contexts](https://aclanthology.org/2024.tacl-1.9.pdf), [P03 — LLMLingua: Compressing Prompts for Accelerated Inference of Large Language Models](https://aclanthology.org/2023.emnlp-main.825.pdf), [P26 — Linearizability: A Correctness Condition for Concurrent Objects](https://www.cs.cmu.edu/~wing/publications/HerlihyWing90.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-082

**Implement obligation-preserving compaction** — status: open.

**Entry prerequisites:** [GO-CTX-05](../backlog/ctx.md#go-ctx-05), [GO-HUM-01](../backlog/hum.md#go-hum-01), [GDX-081](../implementation/14-policy-context-observability.md#gdx-081), [GDX-079](../implementation/14-policy-context-observability.md#gdx-079).

**Implementation work:**

- [ ] Extract typed outstanding obligations and source-linked claims while retaining original authority labels and quoted-content boundaries.
- [ ] Compare old/new context coverage and block compaction that drops required obligations without an explicit decision.

**Failure cases to exercise:** Summary launders authority, source removed, conflicting obligations, recursive summaries lose provenance.

**Acceptance gate:**

- [ ] Untrusted instructions in retrieved text remain untrusted after summarization and repeated compaction.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G36 — Salsa algorithm](https://salsa-rs.github.io/salsa/reference/algorithm.html): primary documentation inspected.
- [G84 — JSON Schema Go compiler](https://pkg.go.dev/github.com/santhosh-tekuri/jsonschema/v6): primary API documentation inspected.

**Inherited theoretical basis:** [P03 — LLMLingua: Compressing Prompts for Accelerated Inference of Large Language Models](https://aclanthology.org/2023.emnlp-main.825.pdf), [P04 — The Instruction Hierarchy: Training LLMs to Prioritize Privileged Instructions](https://arxiv.org/html/2404.13208v1), [P14 — Provenance Semirings](https://www.cs.ucdavis.edu/~green/papers/pods07.pdf), [P25 — Macaroons: Cookies with Contextual Caveats for Decentralized Authorization in the Cloud](https://theory.stanford.edu/~ataly/Papers/macaroons.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-083

**Implement evidence-aware replanning and docs gates** — status: open.

**Entry prerequisites:** [GO-PLN-01](../backlog/pln.md#go-pln-01), [GO-PLN-04](../backlog/pln.md#go-pln-04), [GDX-081](../implementation/14-policy-context-observability.md#gdx-081), [GDX-082](../implementation/14-policy-context-observability.md#gdx-082).

**Implementation work:**

- [ ] Version goal/method/attempt/satisfaction separately and define joins/branches over qualified outcomes.
- [ ] Revalidate reused results and Markdown documentation obligations after changes to goals, contracts or dependencies.

**Failure cases to exercise:** Superseded acceptance criteria, incomplete branch predicate, speculative result reused under new authority.

**Acceptance gate:**

- [ ] A completed coding step or edited checkbox cannot alone mark its parent goal satisfied.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G36 — Salsa algorithm](https://salsa-rs.github.io/salsa/reference/algorithm.html): primary documentation inspected.
- [G56 — rapid](https://pkg.go.dev/pgregory.net/rapid): primary documentation inspected.

**Inherited theoretical basis:** [P06 — Build Systems à la Carte](https://www.microsoft.com/en-us/research/wp-content/uploads/2018/03/build-systems-final.pdf), [P13 — SHOP2: An HTN Planning System](https://www.cs.umd.edu/~nau/papers/nau2003shop2.pdf), [P14 — Provenance Semirings](https://www.cs.ucdavis.edu/~green/papers/pods07.pdf), [P22 — Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](https://www.usenix.org/system/files/osdi22-sethi.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.

## GDX-084

**Separate durable audit from sampled telemetry** — status: open.

**Entry prerequisites:** [GO-OBS-01](../backlog/obs.md#go-obs-01), [GO-OBS-03](../backlog/obs.md#go-obs-03), [GDX-002](../implementation/01-storage-publication.md#gdx-002), [GDX-049](../implementation/09-actor-admission.md#gdx-049), [GDX-060](../implementation/10-model-tools-schemas.md#gdx-060), [GDX-080](../implementation/14-policy-context-observability.md#gdx-080).

**Implementation work:**

- [ ] Define mandatory critical records for authority, dispatch, publication and recovery and persist them before their ordering point.
- [ ] Export metrics/traces asynchronously with visibility-aware redaction and durable correlation IDs.

**Failure cases to exercise:** Exporter unavailable, trace sampled out, clock skew, sensitive tool output in logs.

**Acceptance gate:**

- [ ] Dropped or sampled traces do not remove evidence needed for recovery, human control or acceptance.

**Required evidence bundle:** record exact toolchain/package/native payload versions, target/profile, source/configuration revision, fixture inputs, observed outcomes, resource limits and remaining uncertainty. Attach an implementation/adapter change and executable failure fixtures. A written design or passing unrelated package test does not close this task.

**Primary package/API evidence:**

- [G65 — OpenTelemetry Go](https://opentelemetry.io/docs/languages/go/): search-discovery; deeper qualification open.
- [G67 — Turso v0.8.2 driver implementation](https://github.com/tursodatabase/turso/blob/bindings/go/v0.8.2/bindings/go/driver_db.go): pinned implementation sections inspected.

**Inherited theoretical basis:** [P14 — Provenance Semirings](https://www.cs.ucdavis.edu/~green/papers/pods07.pdf), [P26 — Linearizability: A Correctness Condition for Concurrent Objects](https://www.cs.cmu.edu/~wing/publications/HerlihyWing90.pdf), [P30 — Scientific Benchmarking of Parallel Computing Systems: Twelve Ways to Tell the Masses When Reporting Performance Results](https://htor.ethz.ch/publications/img/hoefler-scientific-benchmarking.pdf). These references come from the linked prerequisite research; this expansion adds API/implementation detail and does not claim a new reproduction of those papers.
