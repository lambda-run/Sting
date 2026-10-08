# Identity and correspondence across representations

Research basis: P09–P11, P14, P18–P20, and P24 in the [reading ledger](reading-ledger.md). Tasks: [IDN-01](tasks/IDN-01.md), [IDN-02](tasks/IDN-02.md), [IDN-03](tasks/IDN-03.md), [IDN-04](tasks/IDN-04.md), [IDN-05](tasks/IDN-05.md), [IDN-06](tasks/IDN-06.md), [IDN-07](tasks/IDN-07.md).

## Identity domains

| Domain | Identifies | Does not imply |
|---|---|---|
| Content digest | Canonically encoded bytes under a hash domain | Logical entity continuity |
| Logical object | A tracked entity under operation-defined lineage | Same source location forever |
| Occurrence | A particular source occurrence | Unique resolved symbol |
| Representation | Provider/schema/configuration-specific view | Universal language-neutral meaning |
| Symbol | Resolved semantic entity in an interpretation | One declaration or one occurrence |
| Revision | Immutable state of an object or graph | Current head |
| Head generation | A particular pointer transition | Novel content |
| Ephemeral handle | Live process-local slot incarnation | Durable identity |
| Evidence | A check or observation against exact inputs | Current truth or authority |

Typed APIs prevent accidental domain substitution. Digests include encoding and schema domains. Source bytes retain original spelling independently of canonical metadata. A symbol can have multiple declarations; one macro spelling can yield many expanded nodes; optimization can erase or merge IR instructions. These are ordinary relations in the model, not exceptional nullable fields on a universal node.

## Lineage rules

An explicit move can preserve logical identity while creating a new representation and location. A copy creates fresh identity with a copied-from edge. Split and merge retain all parent relationships and field/region mappings; neither is forced into a one-to-one map. Regeneration records generator identity and input closure. Deletion creates a retained tombstone where policy requires history.

Heuristic matching is useful for imported raw edits but produces candidates with evidence and ambiguity. It cannot silently redirect a pending transformation. Similar names, offsets, and hashes may suggest correspondence but do not establish it. An authorized resolution operation can choose a mapping, recorded separately from the algorithm's guess.

## Correspondence object

```text
Correspondence {
  from: [RepresentationRef], to: [RepresentationRef],
  kind, producer_ref, configuration_predicate,
  domain_selector, mapping_payload,
  status: exact | approximate | ambiguous | absent,
  evidence_refs[], reverse_edit_capability
}
```

Relations distinguish spelling, expansion, containment, declaration, resolution, lowering, optimization, generation, embedding, runtime observation, and documentation explanation. Direction matters. Navigation does not authorize inverse transformation. A reverse editor must declare its supported domain, retained complement/preimage, and validation rule.

For a macro argument expanded twice, renaming one expansion may have no source-level operation that changes only that instance. The correct result is an explicit mapping/operation limitation, followed by a deliberate source rewrite proposal if desired—not a guessed edit to the macro definition.

## Full language fidelity

The shared graph is an indexing and contract layer over complete native representations. It must retain tokens, trivia, invalid syntax, preprocessing, extension fields, provider payloads, and configuration-specific semantics. C-facing transport can carry detailed Babel, compiler, or other provider structures without rewriting their semantics into a lowest-common-denominator AST.

Embedded languages bind both host and guest revisions. Maps account for indentation removal, escapes, inserted wrappers, UTF-8 bytes versus code points, and generated regions. A changed fence or wrapper invalidates the map even when guest text is identical. FFI mappings require ABI and build evidence; name similarity is insufficient.

## Upgrades and validation

Provider upgrades create new views and a migration report with mapped, split, merged, ambiguous, invalidated, or unavailable outcomes. Old views remain interpretable under their retained decoder contract. Pending edits must either stay on the old snapshot or explicitly rebind and revalidate.

Acceptance fixtures include copies with identical bytes, header interpretations under different defines, token-paste macros, inlining, generated declarations, malformed embedded syntax, and parser schema changes during reconciliation. Canonical cross-host byte vectors qualify identity serialization separately from semantic correspondence. The unresolved work is substantial language-specific mapping and coverage, not a reason to reduce the logical model.

