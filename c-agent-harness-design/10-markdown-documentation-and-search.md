# Markdown Documentation and Semantic Search

Status: required knowledge format and enforcement model. The exact dialect, provider and extension inventory remain decisions.

## Persisted human-readable knowledge

Use Markdown payloads for plans, task descriptions, specifications, architecture notes, decisions, runbooks, handoffs, memory summaries and reports. Retain the original source and expose detailed structural nodes through the C-facing language SDK. Binary artifacts, machine envelopes and executable source retain their own representations and link into the same revision graph.

Choose one pinned dialect with explicit extension versions and compatibility rules. CommonMark-based behavior, tables and task lists were proposed starting points; the final inventory must include every selected extension and associated operation. A parser's ability to render a document is not sufficient evidence of granular editing support.

## Granular Markdown model

Represent blocks and inline elements, marker spelling, delimiter runs, nesting, indentation, whitespace, reference definitions, links, images, code fences, info strings, escapes and extension-specific fields. Preserve source spans and raw spelling alongside interpreted values. Distinguish a task-list marker's displayed state from an authoritative task completion record.

Support operations on named fields and child sequences: move a section, edit one list item's text, change a link destination, update a reference definition, replace a code region, or revise a task criterion. Reparse the combined document after edits; disjoint byte changes can affect one shared Markdown structure.

## Document class contracts

Define contracts by class rather than requiring every document to have an identical template. A decision records context, options, choice, rationale, authority and consequences. A runbook records prerequisites, procedure, failure handling and recovery validation. A task records intent, scope, dependencies and acceptance criteria. A report links claims to the evidence and snapshot it describes.

Version prompts and templates that guide authors. Enforce required structure and typed fields through broker validation and task-completion checks. A prompt is assistance, not the sole enforcement mechanism. Failures should identify missing or invalid sections and the governing contract revision.

## Typed relationships

Relationships such as documents, implements, depends-on, validates, supersedes and generated-from identify exact object or node revisions and their provenance. Some links are author declarations, some are extracted, and some are inferred. Preserve those distinctions.

A Markdown link is not automatically a verified semantic dependency. A code mention may be ambiguous across configurations or revisions. Resolution should return exact targets or explicit ambiguity. Generated outlines, backlinks and search indexes are derived views and must not become conflicting sources of truth.

## Enforced documentation changes

Classify code and contract changes by documentation obligations. A public API change may require updated usage examples and a migration note; an internal implementation change may require a reasoned no-impact decision. The authorized policy decides which obligations apply.

Publish coupled code and documentation in one intended snapshot where consistency requires it. A candidate cannot satisfy the gate by creating an empty Markdown file or changing its own acceptance policy. Schema-valid prose still needs evidence and review appropriate to its claims; format enforcement does not prove accuracy.

## Retrieval architecture

Combine lexical search, typed graph traversal and optional embeddings over exact document and code revisions. Embeddings are derived search aids; record model/configuration and source revision. A relevant vector result does not establish that the source is current, authorized, complete or correct.

Filter retrieval by allowed snapshot, authority and document validity. Results include exact node references, source snippets, relationship paths and completeness. Mixed-revision search must be an explicit mode with each result labeled. The context assembler records which results actually became model input.

## Change impact and stale knowledge

When a documented API, task criterion or dependency changes, invalidate affected summaries and documentation claims according to typed edges and query receipts. Do not mark all prose invalid merely because a nearby file changed; also do not assume a document remains accurate because its own bytes are unchanged.

Allow a tracked review decision that a change has no impact. The decision records the changed inputs, reviewer authority, rationale and validation. Reusing old completion evidence requires an explicit compatibility decision under current policy.

## Rendering and tool safety

Markdown content remains data. Rendering HTML, following external resources, executing fenced examples and applying linked instructions are separate capabilities. Sanitize or disable unsafe rendering features according to the host policy. Preserve trust provenance through retrieval and summarization.

The browser and native inspector should expose outline, source, node identities, relationships, document validity and history. Exports identify their snapshot. Imports become broker candidates with a known base revision rather than direct edits to the authoritative store.

## Fixtures

Test nested lists, tables, references, delimiter changes, duplicate headings, fences with embedded languages, extension nodes, source round trips, section moves, concurrent edits, stale task checkboxes, missing required sections, unsafe rendering and native/browser parity. Search fixtures must return the exact accepted snapshot and show the supporting nodes.

Related: [context](11-context-memory-and-trust.md), [query engine](12-semantic-query-engine.md), [tasks](14-plans-tasks-and-completion.md), [language packs](09-multilanguage-tooling.md).
