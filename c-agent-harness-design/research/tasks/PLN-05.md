# PLN-05 Specify evidence reuse decisions.

Status: researched design proposal; implementation and acceptance remain open. Part of [PLN dossier](../05-executable-planning.md). [All tasks](../task-index.md).

## Original obligation

Define eligibility by check definition, dependencies, configuration, provider and policy; retain reuse rationale.

**Original acceptance:** Old native evidence can support a new native/browser task only through an explicit valid acceptance path.

## Separate research pass

Search query issued for this task: `Assumption based truth maintenance system de Kleer 1986 paper environments`.

Research basis: [P06 Build Systems à la Carte](../reading-ledger.md#p06); [P14 Provenance Semirings](../reading-ledger.md#p14). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Evidence reuse is a typed decision with a compatibility predicate, not a textual similarity score between tasks.

## Concrete mechanism

Match criterion definition, evaluator/tool version, input/candidate closure, configuration, host profile, authority, and observation freshness requirements. Deterministic build evidence can survive unrelated changes if its receipt remains valid; empirical performance evidence needs an explicit applicability policy. Historical acceptance stays immutable while current eligibility changes. Native and browser checks are different unless a proof or qualified equivalence rule covers the specific property.

## Failure fixtures and acceptance work

Reuse a syntax-only check across hosts when its inputs and provider are identical, but reject native process-isolation evidence for browser execution. Change an evaluator's pass threshold while keeping output bytes and require reevaluation. Store why reuse was permitted and which limitations still apply.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

