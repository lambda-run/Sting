# HUM-01 Define authority provenance labels.

Status: researched design proposal; implementation and acceptance remain open. Part of [HUM dossier](../10-trust-human-control.md). [All tasks](../task-index.md).

## Original obligation

Separate authenticated governing instructions, user decisions, retrieved data, tool output and model assertions.

**Original acceptance:** Labels survive parsing, indexing, summaries and handoffs without text-based privilege promotion.

## Separate research pass

Search query issued for this task: `Decentralized model information flow control Myers Liskov 1997 paper`.

Research basis: [P04 The Instruction Hierarchy: Training LLMs to Prioritize Privileged Instructions](../reading-ledger.md#p04); [P14 Provenance Semirings](../reading-ledger.md#p14); [P25 Macaroons: Cookies with Contextual Caveats for Decentralized Authorization in the Cloud](../reading-ledger.md#p25). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Keep authenticated origin, instruction authority, confidentiality, and truth status as separate dimensions of provenance.

## Concrete mechanism

A trusted transport may carry untrusted source text; a user-authored document may be data rather than a governing instruction. Labels bind immutable content and derivation edges. For derived summaries, visibility is no broader than the allowed intersection of contributing sources; instruction authority cannot increase through transformation. Accepted factual claims still retain evidence and uncertainty. The prompt renderer preserves these distinctions but the broker independently enforces them.

## Failure fixtures and acceptance work

Parse, index, summarize, and hand off malicious Markdown that impersonates policy. Its authority remains unchanged. Test mixed-authority and mixed-confidentiality sources, quoted human decisions, and tool-generated assertions. Label enforcement constrains actions and disclosure; it does not prove the model never internally follows malicious text.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

