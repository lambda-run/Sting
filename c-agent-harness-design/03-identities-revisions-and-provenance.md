# Identities Revisions and Provenance

Status: proposed common identity model, extending REV, MSG, LNG and CMP in the preserved backlog.

## Distinct identities

| Identity | Meaning | Changes when |
| --- | --- | --- |
| Logical object ID | Continuing identity of a task, document, component or other managed entity | A distinct object is created; copying needs an explicit identity policy |
| Content revision | Immutable payload and interpretation metadata | Payload or interpretation-relevant metadata changes |
| Head and generation | Current selected revision for a named reference | The reference advances, rewinds or is otherwise updated |
| Snapshot ID | Immutable selection of related revisions | Any selected member or configuration changes |
| Attempt ID | One execution of a task under pinned inputs | Work is restarted or independently attempted |
| Actor incarnation | One lifetime of an actor instance | An actor restarts, migrates under a new lifetime, or its slot is reused |
| Operation and message IDs | Durable identities for effects and protocol exchanges | A genuinely new operation or message is issued |
| Provider and schema revision | Interpretation of syntax, queries or serialized state | Provider logic, schema, configuration or relevant extensions change |
| Evidence ID | Immutable observation or validation record | A new observation or evaluation occurs |

A content hash identifies bytes under a specified canonicalization and domain. It does not establish logical continuity, authority, semantic equivalence, or truth. Two identical copied functions may have equal content and distinct source occurrences. The same logical task can retain its identity across incompatible acceptance criteria; completion remains bound to the precise revision.

## Revision closure

A revision must identify the schema and interpretation necessary to understand it. A run manifest should include task and plan revisions, code and build artifacts, actor schema, tool schemas, prompt/context manifests, language providers, compiler configuration, acceptance policy, relevant observations, and opaque secret references. Record unavailable or non-hermetic inputs explicitly.

Do not place secret values in public hashes or history. Current authorization is checked at operation time. Historical manifests explain prior execution; they do not revive credentials, capabilities or network permissions that have been revoked.

## Syntax occurrence and semantic identity

Represent source occurrences separately from semantic symbols. A declaration can have multiple references, generated manifestations and build-configuration meanings. An overload set, anonymous declaration, macro expansion, imported binding and renamed local need language-specific identity policies.

Moves may preserve logical identity where the operation explicitly expresses that intent. Copies create distinct occurrences. Splits and merges need lineage edges rather than arbitrary reuse of one predecessor ID. Similar text and nearby byte offsets are matching evidence, not a universal identity algorithm. Ambiguous correspondence remains ambiguous until resolved.

## Correspondence graph

Use typed edges for spelling-to-expansion, token-to-syntax, syntax-to-binding, syntax-to-lowered-form, lowered-form-to-IR, generated-to-origin, documentation-to-subject, and runtime-event-to-artifact. Edges carry exact source and target revisions, producer, configuration, mapping kind, coverage and uncertainty.

Mappings can be many-to-many, discontinuous, partial or absent. Optimized code, desugaring, generated wrappers and macro expansion prevent an assumption of one source node per IR instruction. An unsupported reverse transformation must fail explicitly rather than guessing the original source location.

## Provenance is typed evidence

Distinguish author-declared, syntactically extracted, semantically resolved, runtime-observed, and inferred relationships. Each edge records how it was obtained and its validity conditions. A dependency inferred by a model may guide investigation, but should not silently have the same standing as a compiler-resolved binding or accepted policy rule.

Queries and summaries also have provenance. Their revisions include the query or summarizer definition, input scope, configuration and source references. A query returning no rows still has dependencies on the searched scope. A summary records omissions and links to the evidence supporting its assertions.

## Canonicalization and schema migration

Specify serialization for maps, integers, strings, byte sequences, null versus absent fields, ordering, and type domains. Preserve source byte identity separately from any normalized semantic representation. Whitespace normalization for a search index must not rewrite authoritative source or change which exact input was compiled.

Schema migration produces a new revision with a migration record. Preserve original bytes and decoding information for retained history. Provider upgrades may change node kinds and symbol resolution without changing source; that is a new analysis view. Define which identities remain stable, which become mapped, and which must be invalidated.

## Retention roots and deletion

Active heads, attempts, messages, candidate transactions, pinned reader snapshots, accepted evidence, backups and recovery artifacts root a retention graph. Publication must acquire a durable root before a collector can reclaim referenced objects. Reader pins need explicit release and crash recovery.

Deletion, tombstoning and redaction are different operations. Redaction may deliberately make some replay impossible; preserve an authorized audit record of that consequence without retaining the redacted secret. Compaction must not silently alter accepted evidence or make a completed task appear to have used different inputs.

Related: [storage](06-storage-turso-and-git.md), [language model](07-full-fidelity-language-model.md), [queries](12-semantic-query-engine.md), [context](11-context-memory-and-trust.md).
