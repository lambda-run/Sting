# Revisioned context assembly

Research basis: P01–P04 and P14 in the [reading ledger](reading-ledger.md). Detailed obligations: [CTX-01](tasks/CTX-01.md), [CTX-02](tasks/CTX-02.md), [CTX-03](tasks/CTX-03.md), [CTX-04](tasks/CTX-04.md), [CTX-05](tasks/CTX-05.md), [CTX-06](tasks/CTX-06.md), [CTX-07](tasks/CTX-07.md). All decisions below are proposed harness contracts.

## The object being built

A context is a revisioned input program for one invocation: roles, ordering, schemas, instructions, evidence, obligations, and settings all affect its meaning. It is not just a list of retrieved chunks. Separate four artifacts: the selection plan; the immutable manifest; the exact serialized application request; and transport/provider observations. This distinction preserves what we controlled without pretending to know a provider's hidden processing.

```text
ContextManifest {
  invocation_id, attempt_ref, goal_ref, plan_ref,
  policy_bindings[], obligation_refs[], tool_schema_refs[],
  ordered_items[], omitted_items[], query_receipts[],
  renderer, tokenizer, adapter, model_settings,
  serialized_request_blob, input_artifacts[],
  visibility_scope, selection_policy_ref
}
ContextItem {
  source_ref, selector, derivation_ref, authority_class,
  confidentiality, validity_receipt, selected_reason,
  rendering_kind, exact_payload_ref
}
```

An omission record identifies what was considered, why excluded, whether it was truncated or unavailable, and whether exclusion affects completeness. Selection need not enumerate an infinite universe; it records the searched scopes and search receipts so the inspector can explain what was and was not examined.

## Assembly algorithm and state

The assembler moves through resolve, authorize, retrieve, reserve, pack, validate, freeze, and dispatch-ready states. Resolve mutable heads once. Authorize disclosure before fetching or rendering restricted content. Retrieve using QRY receipts, with negative and incomplete outcomes preserved. Reserve exact governing criteria, relevant human decisions, pending effects, conflict state, and required tool schemas before optional evidence. Pack optional material under a versioned policy. Validate required-record coverage, label preservation, schema references, and token accounting. Freeze the request before dispatch.

If mandatory input plus output reserve exceeds the model limit, return `MANDATORY_CONTEXT_OVERFLOW`. An authorized restructuring may create smaller attempts with explicit inherited obligations; it cannot simply summarize away the requirements that made the request too large. Exact obligation IDs remain durable even when prose explanations are shortened.

Provider request replay means reconstructing our submitted payload. It does not mean obtaining identical model output, identical billing, or identical hidden provider state. Retention-driven redaction can make byte replay unavailable; the manifest must say so rather than reconstruct plausible missing text.

## Compaction contract

Event history, working hypotheses, factual assertions, accepted decisions, and summaries have different types. A summary carries source closure, source selection, omitted scope, summarizer invocation, uncertainty, and contradictory claims. It cannot replace the machine-readable obligation set or increase authority. Derived confidentiality is conservative; a mixed-source summary cannot be exported merely because its new document is marked public.

Compaction acceptance checks structural preservation of required references and labels. Separate empirical evaluation checks whether the model still uses the retained information. Passing the structural check is necessary but insufficient for behavioral quality. Position-permutation tests, distracting documents, long histories, repeated summaries, and conflicting observations belong in the pinned-model evaluation corpus.

## Change while a model is running

The manifest never changes. Its current eligibility is a separate projection of receipts, task criteria, and authority. A relevant change may cancel expensive work; publication is independently fenced even if cancellation cannot stop the provider. An irrelevant change leaves the invocation usable if its dependency closure proves independence. A useful stale result can be adopted only through a new eligibility decision with renewed receipts.

For example, a model sees function `f` at revision R and proposes a call. Another agent changes its signature. The response remains a historical observation of R. Its transformation fails receipt validation, even if its prose confidently says the current API supports the call. A new attempt may reuse the explanation but must obtain current API evidence.

## Acceptance and unresolved work

Required evidence includes exact request reconstruction, authority-preserving compaction, oversized-obligation failure, stale-result fencing, and native/browser inspection parity. Open implementation choices include selection ranking, summary quality evaluation, tokenizer mismatch handling, and retention policy. The design does not require one model's memory mechanism or compression algorithm; those are replaceable optimizations beneath the same manifest and obligation contract.

