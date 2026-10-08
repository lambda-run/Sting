# Full Fidelity Language Representation

Status: required capability contract with proposed implementation structures. “Atomic” refers to granularity and addressability, not to a universal language-neutral tree.

## Representation layers

| Layer | Required information | Typical operations |
| --- | --- | --- |
| Source bytes | Exact encoding, byte ranges and original spelling | Slice, compare, retain unchanged regions and map edits |
| Lexical view | Tokens, trivia, comments, delimiters, escapes and inactive material where relevant | Inspect and replace exact lexical elements |
| Language-native syntax | Complete node kinds, named fields, ordering and extension payloads | Build, visit, match, replace, insert, move and remove |
| Binding and types | Scopes, declarations, references, overloads, types and constraints | Resolve, query, rename with binding checks and invalidate |
| Semantic analysis | Calls, effects, ownership facts, flow and configuration-dependent facts | Impact analysis and validation planning |
| Lowered forms and IR | Desugaring, generated forms, compiler IR and provenance | Inspect transformations and relate diagnostics to source |
| Runtime evidence | Executed artifacts, traces, observed calls and failures | Explain behavior against exact retained revisions |

All layers remain linked by typed revisioned correspondence. They have different completeness and validity conditions. A successful parse does not establish resolved semantics; a type check does not prove a behavior-preserving refactoring; a runtime observation does not enumerate all possible executions.

## Typed C-facing SDK

Expose language-native kinds and generated typed accessors/builders, visitors, field descriptors, child ordering, validation and source locations. Provide metadata that lets a client discover schema and extension versions. Generic graph traversal is useful, but must not become the only access path for information that exists in the native schema.

Handles include enough revision, provider and generation information to reject stale access. Specify owned versus borrowed views, arena lifetime, cross-thread access, serialization and disposal. Do not expose a provider pointer as a durable node identity. A worker restart invalidates ephemeral handles while immutable object references remain resolvable.

## Operations beyond reading a tree

The final tooling contract includes traversal control, path/context information, scope-aware operations, bindings, builders, replacements, insertion/removal, movement, cloning with explicit identity policy, validation, printing/source editing and source mapping. Language-specific modules may add transformations and analysis APIs without flattening their semantics into a lowest-common-denominator interface.

Specify list positions, optional fields, absent versus explicit null values, invalid intermediate nodes, precedence, associativity and parent/child ownership. Mutating a provider tree should occur inside a candidate context; it cannot silently modify a shared immutable snapshot.

## Source fidelity

Retain comments, whitespace, raw literal spellings, quote choices, delimiters and unaffected byte ranges. Define how comments attach during moves and deletions, where attachment is ambiguous, and how the user or recipe resolves ambiguity. Full regeneration is a separately declared operation with formatting consequences.

Source preservation requires an editing strategy that coordinates lexical information with semantic trees. Merely regenerating code from an AST may not satisfy byte preservation. Round-trip fixtures should distinguish unchanged-source identity, precise local transformations and intentionally reformatted output.

## Complete capability inventory

For every selected language/dialect/provider version, enumerate node kinds, all fields, tokens/trivia, extensions, inspection operations, mutation operations, source-preservation guarantees, semantic services and supported configurations. Record coverage separately for native and browser profiles.

Each inventory item needs a status and fixture. An opaque-preserved node is losslessly retained but not fully supported for typed editing. An unavailable semantic provider is explicit unavailable functionality. A prototype can cover a subset, but must keep the remainder open in the inventory.

## Invalid and incomplete source

Agent edits often pass through incomplete states. Preserve malformed text and diagnostics, error nodes and recovery information without pretending the recovered tree is authoritative semantics. Allow draft construction while restricting which operations and publication gates can run on incomplete inputs.

Unknown nodes and failed analysis must not disappear from search or conflict detection as if absent. Queries carry completeness and uncertainty. Conservative invalidation, broader validation or serialized edits are valid responses to uncertainty, provided they do not erase the final support requirement.

## Mixed languages and generated code

Support nested language regions, such as code fences, embedded expressions and templates, through explicit region identities and bidirectional mappings. Delimiter edits may change which parser owns a region. Generated wrappers and virtual documents need maps to the authoritative source and rules for whether edits can be projected back.

Cross-language edges include FFI, generated clients, schemas, RPC boundaries and build relationships. Use explicit adapters and evidence. Similar symbol names do not establish cross-language identity or compatibility.

## Acceptance laws

Require stable inspection of retained snapshots; exact unchanged-source round trips; schema-valid builder output; correct binding invalidation after edits; source-map consistency; explicit stale-handle failure; cancellation without leaked pins; and differential fixtures against pinned reference tooling where applicable. Cross-representation mappings must identify unmappable cases instead of fabricating precision.

Related: [C and IR](08-c-preprocessor-ast-and-ir.md), [language providers](09-multilanguage-tooling.md), [transformations](13-transformations-and-conflicts.md), [query engine](12-semantic-query-engine.md).
