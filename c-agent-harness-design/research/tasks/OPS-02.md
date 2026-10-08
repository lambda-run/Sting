# OPS-02 Validate streamed model requests.

Status: researched design proposal; implementation and acceptance remain open. Part of [OPS dossier](../08-operation-lifecycles.md). [All tasks](../task-index.md).

## Original obligation

Handle partial framing, Unicode and arguments; gate dispatch on complete schema-valid authorized requests.

**Original acceptance:** Malformed or interrupted streams never execute a partial tool request.

## Separate research pass

Search query issued for this task: `Toolformer Language Models Can Teach Themselves to Use Tools paper limitations`.

Research basis: [P04 The Instruction Hierarchy: Training LLMs to Prioritize Privileged Instructions](../reading-ledger.md#p04); [P21 Implementing Linearizability at Large Scale and Low Latency](../reading-ledger.md#p21); [P22 Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures](../reading-ledger.md#p22). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Buffer and validate complete tool requests before dispatch. Stream fragments are observations, not executable commands.

## Concrete mechanism

The adapter incrementally decodes framing and UTF-8 with bounded buffers, associates fragments with provider response/item IDs, and validates a complete structured request against the exact tool schema. Require a provider-defined completion marker plus valid arguments; schema-valid prefix text alone is insufficient. Then create an operation ID, recheck authority and attempt eligibility, and enter normal dispatch. Treat provider-supplied IDs as correlation, not trusted globally unique authority.

## Failure fixtures and acceptance work

Split multibyte characters and JSON strings at every boundary, duplicate chunks, interleave tool items, truncate arguments, and deliver cancellation before the completion marker. No partial request executes. Record provider-specific framing capabilities rather than assuming all model APIs share one stream grammar.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

