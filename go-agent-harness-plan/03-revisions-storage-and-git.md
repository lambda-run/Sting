# Revisions, physical storage, Turso and Git

## Authoritative logical model

Keep logical object identity separate from immutable revision identity and content blob identity. A revision records schema, parents, producer, configuration and payload references. A snapshot binds named object heads and relevant configuration into an immutable root. A named head has a monotonically changing generation; returning to old content still advances that generation.

Use one authoritative transaction boundary for object heads, attempt state, receipt validation, actor transitions and effect intents that must change together. Git is a projection and exchange format, not a second independent authority. If a Git ref update fails after a harness commit, record a repairable projection lag. Never report the whole operation uncommitted and blindly rerun it.

## Turso qualification

The preferred investigation uses the current Turso Go route [G21/G22]. Its native payload and FFI remain explicit parts of deployment. The binding's availability does not establish the transaction isolation, cancellation or backup guarantees required by the harness.

Build a narrow adapter with `ReadSnapshot`, `ReadObject`, `AppendObjects`, `ValidateAndPublish`, `RegisterPin`, `Checkpoint`, `Backup` and recovery inspection operations. Those are contract names, not assumptions about exact driver methods. Map each to actual APIs in a qualification report.

Inspect connection pooling and driver behavior before selecting `database/sql` or a direct connection API. Transactions must stay on one connection. Bound open/idle connections, statement lifetime, row streams and busy waiting. Cancellation must identify whether the statement stopped, a commit might have succeeded, or the connection needs disposal. A timeout is not evidence of rollback.

A first valid optimistic protocol can use a serialized commit queue and short transactions. It checks expected head generations, receipt scope versions and authority epoch, writes immutable objects and publication record, and advances heads together. Do not claim general serializable snapshot isolation because a SQL engine is SQLite-compatible. Prove the harness conflict protocol against its actual access paths.

## Physical representation

Separate immutable source chunks, packed syntax blocks, typed field tables, semantic fact blocks, correspondence edges, query receipt records and searchable projections. Store byte spans into source chunks and typed field offsets into blocks. Use stable schema tags, explicit lengths and bounds checking. Deduplicate immutable blocks independently of logical lineage.

Compare chunk sizes on real source and document histories. A tiny edit should rewrite affected blocks and path/index nodes, not the entire project's AST. Avoid a SQL row per punctuation token by default; preserve addressability through `(revision, block, node, field, element)` selectors. Index hot predicates such as declaration name, scope membership, dependency closure and incoming correspondence edges. Keep complete native provider payloads available even when only selected facts are indexed.

For memory, compare packed integer arrays against pointer-rich native AST retention. Retain native objects only while a leased worker snapshot needs them; durable blocks are the portable representation. “Everything is a node” cannot excuse unbounded intern maps or one allocation per field.

## Alternative engines

Qualify modernc, ncruces and optionally zombiezen as separate SQLite profiles [G23–G25]. Keep a common conformance suite but permit explicit capability differences. Do not silently substitute libSQL for Turso Database or infer FTS, vector, extension, remote-sync or browser support from a shared SQL dialect.

Pebble [G49] is an optional disposable index/cache candidate. Introducing it as another authoritative store would require a cross-store durability protocol; avoid that initially. Full-text/vector indexes likewise rebuild from immutable authoritative objects. Their freshness watermark is part of query completeness.

## Canonical encoding and history

Choose a bounded canonical object subset using CBOR or a specified custom encoding [G47/G48]. Define field order, integer range, byte/string distinction, map duplicates, Unicode treatment, absent versus null, NaN/signed zero if allowed, unknown fields and hash domain tags. Never hash Go map iteration order or default transport serialization.

Maintain explicit snapshot/export/worker/attempt/backup pins. Go GC cannot release durable history roots. Retention traces the complete closure, including source, native schema descriptors, query receipts, tool artifacts, decoders and release manifests where replay requires them. A dropped pin is a durable event. A worker crash reclaims its leased pins after fencing, not by trusting a Go finalizer.

Git integration starts with go-git plumbing and required feature tests [G29/G30]; git2go or a controlled Git CLI remains an alternative [G31]. Candidate snapshots and object IDs must never be derived from mutable worktree files after validation. Cross-store projection repair is idempotent and tracked by publication ID.

## Acceptance evidence

Crash before/after object append, head publication, journal settlement and projection update. Recover one allowed state at each point. Run GC during checkpoint construction, restore from a clean host, and verify the published snapshot closure. Record total bytes, write amplification, live/dead history, connection retention and sync assumptions. Remote sync is optional and must not import remote authority without a separate authorization decision.

## Deeper implementation work

The [revision-2 dossier](implementation/01-storage-publication.md) specifies API-level integration, state transitions, failure fixtures and additional open tasks for this area. Its current source observations qualify the proposed adapter; they do not constitute implemented behavior.
