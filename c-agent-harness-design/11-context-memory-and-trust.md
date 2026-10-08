# Context Assembly Memory and Trust

Status: proposed subsystem added by the architecture audit. HST context limits are necessary but do not specify this subsystem.

## Context as an immutable execution input

Every model invocation should have a context manifest recording the exact instructions, role/authority ordering, task and plan revisions, conversation events, tool schemas, retrieved nodes, evidence, summaries, pending obligations and relevant policy versions. Include the model adapter and generation settings needed to interpret the request.

Separate the complete retained state from the subset selected for one invocation. Record ordering, rendering, truncation, omitted artifacts and budget decisions. The system should answer “what did this attempt actually see?” without reconstructing a hypothetical prompt from current heads.

## Proposed context item

A context item carries content or a reference, source revision, producer, role, trust provenance, sensitivity/visibility, validity conditions, token-accounting estimate, selection reason and dependencies. Summaries additionally identify covered inputs, omissions, unresolved disagreements and the summarization recipe.

Instruction authority is assigned by the harness's authenticated policy, not by strings such as “system” embedded in a tool result. Retrieved documents and subprocess output remain data. An authorized promotion of a document into policy is a separate managed operation with an auditable decision.

## Assembly sequence

1. Resolve current authority and a pinned task attempt.
2. Load mandatory obligations: scope, acceptance criteria, constraints, active capabilities and unresolved effect/conflict state.
3. Query relevant source and evidence under a coherent snapshot.
4. Select history and summaries according to a versioned packing policy.
5. Attach source references and explicit unknowns; prevent stale summaries from masking invalidated assumptions.
6. Apply size limits, record omissions, serialize the request and persist the manifest.
7. Start the model operation against that immutable input.

The exact packing algorithm remains open. It can rank relevance, recency, dependencies and cost, but must preserve mandatory task obligations and disclose what could not fit. If the mandatory set exceeds the budget, return a structured problem instead of silently dropping constraints.

## Memory classes

Separate event history, durable knowledge, compacted summaries, transient working notes and derived indexes. Durable knowledge includes provenance and revision validity. A model-produced conclusion is an assertion with evidence links, not automatically an accepted fact.

Use Markdown for human-readable summaries and handoffs. Store machine references and operation state in typed metadata so the next actor does not have to infer pending effects or exact revisions from prose. Private candidate hypotheses can coexist with accepted project knowledge without overwriting it.

## Compaction invariants

Preserve governing criteria, capability restrictions, unresolved questions, competing proposals, pending external effects, accepted decisions and their sources. Keep a path to rehydrate original evidence. Retain uncertainty and attribution: a source's claim must not become the harness's trusted instruction merely because a summary paraphrased it.

Compaction is itself a versioned transformation with inputs, outputs, policy and validation. Its output can be invalidated by a changed dependency. Record deleted or inaccessible evidence as such; a compacted statement should not imply that unavailable support was rechecked.

## Revision changes during a model call

A running invocation cannot retroactively see a newly committed revision. Decide whether its result remains usable by validating its input dependencies and proposed effects. Retain the original context manifest even if the result is rejected as stale.

For a follow-up invocation, rebuild affected context against the new snapshot or explicitly ask the actor to compare revisions. Do not merely append “something changed” while leaving contradictory old summaries presented as current. A stale completion should become a recorded rejected or reusable artifact, not an unexplained overwrite.

## Trust and confidentiality

Carry origin labels through search, summaries, handoffs and model/tool cycles. Enforce visibility before retrieval and serialization, including references that could reveal the existence of restricted objects. Credentials stay outside general context whenever a broker can act through a scoped reference.

Persisting a model request may retain sensitive source or user information. Define retention and redaction per deployment. A redacted manifest can still identify that some evidence is unavailable without pretending to support exact replay.

## Acceptance cases

Change criteria during a long model call; compact a thread with a pending external effect; retrieve an outdated API document; summarize malicious tool text; exceed the mandatory context budget; revoke visibility before a retry; and restore an actor after losing ephemeral memory. Each case should preserve exact history and prevent obsolete or unauthorized actions.

Related: [messages](05-actors-messages-and-scheduling.md), [Markdown](10-markdown-documentation-and-search.md), [model operations](15-model-and-tool-lifecycles.md), [security](16-security-and-isolation.md).
