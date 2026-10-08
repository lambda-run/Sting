# HUM-02 Specify policy promotion operations.

Status: researched design proposal; implementation and acceptance remain open. Part of [HUM dossier](../10-trust-human-control.md). [All tasks](../task-index.md).

## Original obligation

Require explicit scoped authority to turn a document into governing policy or acceptance criteria.

**Original acceptance:** Editing ordinary Markdown cannot silently change the evaluator or broker authority rules.

## Separate research pass

Search query issued for this task: `Fabric platform secure distributed computation storage 2009 paper authorization revocation`.

Research basis: [P04 The Instruction Hierarchy: Training LLMs to Prioritize Privileged Instructions](../reading-ledger.md#p04); [P25 Macaroons: Cookies with Contextual Caveats for Decentralized Authorization in the Cloud](../reading-ledger.md#p25); [P26 Linearizability: A Correctness Condition for Concurrent Objects](../reading-ledger.md#p26). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Make policy promotion an explicit authority-checked operation over an exact document revision and scope.

## Concrete mechanism

Ordinary Markdown edits create content revisions only. A promotion request names the document, intended governing scope, affected actors/goals, evaluator impact, authority principal, and expected policy head. Review presents the concrete diff and consequences. The coordinator validates promotion rights and commits a new policy binding/generation. Demotion and revocation are equally explicit. A policy cannot authorize its own promotion by including imperative text.

## Failure fixtures and acceptance work

Edit a README to demand broader tools or weaker acceptance criteria and confirm no broker behavior changes. Then perform an authorized scoped promotion and inspect the exact durable decision. Race two policy changes and require head-generation validation and explicit reconciliation.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

