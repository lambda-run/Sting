# Concrete Go interface and protocol sketches

These are proposed contract sketches, not compiled implementation or selected third-party APIs. Wire DTOs shown with exported fields must be validated and copied/frozen at boundaries; production immutable objects keep mutable backing data private.

## Identity and operation ownership

```go
type ObjectID [16]byte
type Digest [32]byte
type RevisionID struct {
    EncodingVersion uint16
    HashAlgorithm   uint16
    Digest          Digest
}
type SnapshotID RevisionID
type AttemptID [16]byte
type OperationID [16]byte
type Generation uint64

type Owner struct {
    Attempt    AttemptID
    Generation Generation
}
type ObjectRef struct {
    Object   ObjectID
    Revision RevisionID
}
```

The encoding specifies byte order, domain tags and lengths separately from these memory layouts. An ObjectID allocation strategy remains a design decision; fixed width here is illustrative. SnapshotID has a separate hash domain even if its storage width matches RevisionID. An owner generation is checked against current durable ownership before accepting work.

## Tracked reads and negative receipts

```go
type QueryRequest struct {
    RuleVersion RevisionID
    Parameters  RevisionID
    Snapshot    SnapshotID
    Config      RevisionID
    ViewPolicy  RevisionID
}
type ReceiptRef struct { Revision RevisionID }
type QueryCompletion struct {
    Execution   OperationID
    Result      RevisionID
    Receipt     ReceiptRef
    Coverage    RevisionID
    Diagnostics RevisionID
}
```

Lifecycle and truth/completeness are separate validated tagged records. A complete Boolean false, incomplete collection, unsupported analysis, failed execution and still-running operation must have different encodings. The object referred to by Coverage lists analyzed configurations, missing inputs and index/provider watermarks.

A negative receipt contains: predicate rule/version; canonical arguments; searched scope or collection; source snapshot; configuration universe; visibility view; completeness watermark; relevant membership/range versions; and dependencies used to establish completeness. Example predicate: `exports(scope=S, name="foo") is empty`. Commit validation checks that changes since the observed snapshot cannot change that predicate. Begin with a coarse scope-generation check; finer predicate indexing is an optimization requiring a sound invalidation proof.

## Actor transition

```go
type TurnInput struct {
    Owner    Owner
    Frame    RevisionID
    Message  RevisionID
    Snapshot SnapshotID
}
type TurnProposal struct {
    NewFrame       RevisionID
    ConsumedEvent  RevisionID
    Outbox         []RevisionID
    EffectIntents  []RevisionID
    ResourceDelta  RevisionID
}
```

The transition code returns immutable references; it does not send effects. The coordinator validates ownership, then commits new frame, consumed event and outgoing intents together. Outbox dispatch follows the commit and records attempts/acknowledgements. A repeated inbox event resolves to the existing committed transition. External exactly-once behavior still depends on external protocols.

## Store and publication port

```go
type CommitKind uint8
const (
    CommitInvalid CommitKind = iota
    CommitAccepted
    CommitConflict
    CommitRejected
    CommitOutcomeUnknown
)
type CommitOutcome struct {
    Kind        CommitKind
    Publication RevisionID
    Diagnostics RevisionID
}
type Store interface {
    Read(ctx context.Context, ref ObjectRef) (ReadLease, error)
    Publish(ctx context.Context, proposal RevisionID) (CommitOutcome, error)
    InspectPublication(ctx context.Context, id RevisionID) (CommitOutcome, error)
}
type ReadLease interface {
    CopyPayload() ([]byte, error)
    Close() error
}
```

`error` describes local/transport failure; `CommitOutcomeUnknown` preserves uncertainty about a durable outcome. Callers must inspect/reconcile rather than infer rollback from an error. CopyPayload makes ownership obvious for the baseline. A zero-copy accessor would be a separate contract with lease-bound lifetime and alias restrictions.

Publication algorithm: load prepared candidate/evidence; verify candidate digest; enter short store transaction; compare required head generations and authority epoch; validate positive/negative receipts against current scope versions; append publication and coordinated head changes; commit; return accepted only after the configured durability point. If acknowledgement is lost, InspectPublication uses the stable publication identity. Long compiler work happens before this transaction and its evidence binds the prepared candidate exactly.

## Host dispatch and human races

The host request contains operation ID, owner, argument artifact, grant reference, resource reservation and workspace view. Immediately before dispatch, the broker checks current authority and generation and records the decision. A revocation ordered before this point prevents dispatch. A revocation ordered afterward stops further work and begins cancellation/settlement; it cannot erase an effect already sent.

Human decisions similarly name command ID, principal, exact target digest, observed revision/generation, action and retained human input. Duplicate command delivery returns the recorded outcome. A stale approval never retargets itself to the newest candidate.

## Provider lease protocol

OpenSnapshot returns a lease containing provider version, schema, source snapshot, worker instance and generation. Traverse/Query/Transform accept that lease and bounded selectors. Responses include completeness and diagnostics. Close is idempotent and releases provider memory/pins. A worker crash fences all of its ephemeral handles; durable AST blocks remain addressable through harness revisions.

These sketches feed GO-BLD-02, GO-MSG-07, GO-TDB-02, GO-QRY-01/03, GO-ACT-02/05, GO-HUM-03/04 and GEX-07/GEX-44. Their acceptance tests, wire validators and exact APIs remain implementation work.
