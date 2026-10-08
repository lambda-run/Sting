# Revisioned context, executable plans and documentation gates

## Context manifests

Every invocation freezes a manifest before dispatch: instruction sources and roles; goal/task/plan/attempt revisions; model and adapter versions; tool schema digests; retrieved nodes and query receipts; conversation events; summaries and source links; attachments; rendering order; tokenizer or estimate policy; budget; explicit omissions; and the serialized application request artifact. Credentials and bearer grants stay outside replayable request payloads.

Context assembly is a query with tracked dependencies. A changed tool schema or policy can invalidate an assembly even if retrieved source text is unchanged. Changes after dispatch create a freshness event. The running invocation may continue as speculative work, be cancelled, or have its output rejected according to the changed dependency's class. It cannot silently complete the old goal against new acceptance criteria.

Use typed context items with separate origin, derivation, visibility and authority. A summary of untrusted Markdown remains untrusted information even if a trusted agent wrote the summary. Mixed-source summaries carry conservative labels and links. Promotion into policy requires a distinct authorized operation.

## Compaction

Keep obligations in structured durable records: active acceptance criteria, unresolved conflicts, outstanding effects, budget constraints, grants and human decisions. Summaries reference these records and source revisions. Lossy text compression may reduce optional evidence but cannot silently drop mandatory obligations. If mandatory material cannot fit, fail assembly or split the task using an explicit plan change.

Store a compaction manifest mapping included/excluded source ranges, summary nodes, reasons and renderer versions. Test retrieval under reordered evidence and new model versions; presence in the request does not guarantee model compliance. The inherited context research remains relevant [P01–P04/P14]; Go changes data structures and integration, not that limitation.

## Executable planning

Separate four entities: goal with acceptance specification; proposed method/plan; execution attempt; evidence/acceptance decision. A completed tool call or merged code change does not close its parent goal. Completion requires evidence bound to the accepted goal revision and candidate snapshot.

A plan node can be an action, choice, condition, parallel split, join, resource prerequisite, observation, acceptance check or recovery action. Conditions use typed query results; unknown is a wait/escalation branch, not false. Joins specify all, any, quorum or selected-alternative semantics and what happens to losing speculative attempts.

Replanning creates a new plan revision with correspondence to existing goals/attempts. Decide explicitly which attempts remain valid, which continue as speculation, which are cancelled, and which results are reusable. Already-dispatched effects retain their original settlement records even when their plan branch disappears.

Budget inheritance charges children to an ancestor reservation and prevents duplicate spend by branching. Resource prerequisites are executable admission conditions. Recovery steps have separate authority requirements; a failed implementation cannot expand its grants automatically.

## Markdown requirements

Tasks, plans and design documentation are rendered as managed Markdown with structural metadata and schema validation. Edits go through typed object/document operations. Direct raw-file writes may be unavailable for these classes. Importing external Markdown creates a proposal and validation report rather than replacing authoritative state.

Documentation is required by transition policy: changing a public contract selects affected documentation dependencies and requires update evidence or an explicit reviewed exception. Prompts tell the model what to maintain, while the harness verifies the required objects and evidence exist. Meaningful correctness still needs evaluation; an AST alone cannot prove prose accurately explains behavior.

## Human steering

Pause stops new ordinary dispatch while settlement remains active. Amend creates new goal/plan revisions and reuse decisions. Revoke changes authority generations and blocks future authorized dispatch/publication. Reject records the reviewed proposal digest and decision. Stop fences the run and triggers descendant cancellation while preserving unresolved effects.

Each command records exact human input, target IDs, observed revision, principal, authentication evidence, monotonic sequence and outcome. Publication races are resolved at a named ordering point; if an external effect already crossed its dispatch boundary, report that fact and possible compensating steps. Never rewrite history to pretend the stop preceded it.

Acceptance fixtures reconstruct an old request byte-for-byte where retention permits, reject stale completion after goal amendment, preserve untrusted labels through summaries, expose omitted evidence, and prevent a completed method from closing an unsatisfied goal.
