# Incremental Semantic Query Engine

Status: proposed correctness-critical subsystem. REV and TXN name dependencies; this document specifies the deeper query contract required to make them usable.

## Query identity and result state

A query identity includes operation definition and version, normalized parameters, authorized scope, source snapshot, project configuration, provider/schema revision and relevant feature flags. A cached result is eligible only when its validity conditions still hold.

Represent success with complete data, success with partial data, unknown, failed, cancelled and still computing distinctly. Boolean false is a result only when the query's required scope and analysis are complete enough to establish it. Empty data from an unfinished index is not a proof of absence.

## Dependency graph

Queries can depend on source objects, named fields, directory membership, configuration, other query results, generated artifacts and external observations. Record declared, observed and inferred dependencies separately. Query execution should capture reads performed by trusted adapters; model-declared assumptions supplement rather than replace that record.

Support dynamic dependencies: a query may discover which includes or symbols matter while running. Publish its result and dependency set consistently. An interrupted execution must not publish a result with only the prefix of its true dependency set.

## Negative reads and membership

Examples include “no export named foo,” “there are no remaining callers,” “this directory has no generated headers,” and “all tasks with this label are complete.” These observations depend on a scope or predicate even when no object is returned.

A query receipt should identify the predicate, scope, configuration, snapshot/index generation, completeness and producer. At commit, either prove the scope unchanged or re-evaluate the relevant condition. A broad scope generation is conservative but correct; finer predicate tracking may reduce conflicts if its soundness is established.

Tracking returned node IDs alone fails when another actor inserts a new matching node. The same problem applies to globbed build inputs, child lists, search-based selection and absence of a policy exception.

## Incremental invalidation

When an input changes, mark dependent results dirty or invalid according to the query contract. Separate value equality from provenance equality: an unchanged answer may be reusable, but its receipt must reflect a valid proof under the new inputs. A cached “same result” must not hide a changed authority scope.

Use field-level dependencies where supported while preserving wider semantic dependencies. Renaming one token may invalidate scope and binding results for a larger region. A comment edit may affect documentation or code-generation annotations even when executable syntax is unchanged.

## Cycles and recursive analyses

Some dependency graphs contain cycles, such as recursive call relationships or mutually dependent analyses. Classify queries that use a defined fixed-point computation, those that require strongly connected component processing, and those for which a cycle is an error.

Define convergence, monotonicity assumptions, iteration budgets and incomplete-result behavior for each analysis. Never apply a generic fixed-point rule to arbitrary model reasoning. A budget-limited result remains explicitly incomplete and cannot satisfy a gate requiring exhaustive analysis.

## Concurrency and publication

Deduplicate identical in-flight work where it is safe to share results. Give waiters independent cancellation and lifetime rules; one cancelled client should not necessarily kill a job still needed by others. Worker generations fence late replies.

Publish result data, dependency receipts, completeness and provider identity together. Keep database transactions short and avoid holding them through analysis. Snapshot pins protect inputs while the job runs and must release on success, failure, cancellation or worker death.

## Query language and API

Define typed operations for field inspection, symbol resolution, reverse dependencies, graph traversal, pattern matching, scope membership and change impact. Bound traversal depth, result count, bytes and evaluation work. Support pagination tied to an immutable snapshot so later pages cannot silently mix revisions.

SQL, graph indexes or a dedicated evaluator may implement these operations. The external semantic contract should not be an accidental exposure of the physical database schema. Preserve language-native payloads and exact references for clients needing detail beyond normalized graph facts.

## Validation fixtures

Test concurrent insertion after an empty query, caller-set changes during signature edits, generated-file appearance after a glob, dynamic dependencies discovered late, cancelled shared queries, stale provider replies, recursive analyses, changed permissions and cache reuse after a schema upgrade. Show both correctness and the invalidation cost.

Related: [identities](03-identities-revisions-and-provenance.md), [storage](06-storage-turso-and-git.md), [transformations](13-transformations-and-conflicts.md), [protocol examples](26-protocol-examples-and-failure-cases.md).
