# UPG-01 Specify compatible version-set manifests.

Status: researched design proposal; implementation and acceptance remain open. Part of [UPG dossier](../09-upgrades-restore.md). [All tasks](../task-index.md).

## Original obligation

Cover binaries, ABIs, frames, messages, storage, language/query schemas and governing policies.

**Original acceptance:** Activation rejects incompatible combinations before overwriting working state.

## Separate research pass

Search query issued for this task: `Kitsune Efficient General purpose Dynamic Software Updating C 2012 paper`.

Research basis: [P23 Kitsune: Efficient, General-purpose Dynamic Software Updating for C](../reading-ledger.md#p23); [P24 Online, Asynchronous Schema Change in F1](../reading-ledger.md#p24). The reading ledger records the inspected methods and their limits. These sources inform the proposal below; they do not establish that this harness already satisfies it.

## Decision and rationale

Activate complete compatible version sets, not independent component 'latest' versions.

## Concrete mechanism

The manifest binds launcher/runtime digests, C ABI, actor-frame schema, message protocol, durable encoding, database schema, language providers, query definitions, transformation recipes, evaluator/policy schemas, and host profile. Each component declares readable/writable versions, required features, migration edges, and coexistence constraints. Compatibility is directional: an old reader may inspect data that it must not write. Validate the entire set before preparing activation.

## Failure fixtures and acceptance work

Try individually valid components whose frame and query schemas disagree. Activation rejects the set with exact constraints. Test optional versus required features, browser/native ABI differences, and evaluator changes. A human-approved code change does not implicitly authorize a weaker acceptance policy.

## Disposition

The mechanism is specified for implementation. Completion requires the original acceptance condition plus the fixtures above, bound to exact code, configuration, and evidence revisions. The finite specification models cover only the scenarios named in their [scope](../spec/README.md); all remaining implementation, performance, host, and language qualification remains open.

