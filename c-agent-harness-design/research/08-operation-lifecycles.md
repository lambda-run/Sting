# Model, tool, process, and service lifecycles

Research basis: P16, P18, P20–P22, and P26–P28 in the [reading ledger](reading-ledger.md). Tasks: [OPS-01](tasks/OPS-01.md), [OPS-02](tasks/OPS-02.md), [OPS-03](tasks/OPS-03.md), [OPS-04](tasks/OPS-04.md), [OPS-05](tasks/OPS-05.md), [OPS-06](tasks/OPS-06.md), [OPS-07](tasks/OPS-07.md).

## Independent state dimensions

```text
control: created -> admitted -> dispatch_intent -> dispatched
                                  -> streaming -> terminal
eligibility: current | cancelled | superseded | requires_revalidation
effect: none | possible | known_applied | known_not_applied
        | compensated | unknown
billing: estimate | confirmed | disputed | unknown
result: absent | partial | complete | invalid | unavailable
```

Not every Cartesian combination is legal; the transition table rejects impossible states. For example, a partial stream cannot authorize a tool call, but a cancelled attempt may legitimately have a known-applied external effect. Terminal local execution does not mean all effects are settled.

Every operation has a stable ID, request digest, attempt reference, owner incarnation, grant decision, external correlation, output artifacts, resource ownership, and transition history. Transport attempts are children of this logical operation, not new semantic commands.

## Streaming model calls

The adapter treats chunks as untrusted framed input. It handles partial UTF-8, multiple response items, fragmented arguments, duplicates, missing completion markers, and length limits. A tool request becomes dispatchable only after the provider-specific completion event, full schema validation, and current broker authorization. A parseable prefix is never enough.

Store partial output for inspection and diagnostics with its interrupted status. A provider timeout can leave execution or billing uncertain. Repeated prompts can produce different answers; retry records must retain that distinction. Provider schemas, framing, cancellation, idempotency, and cost reporting require version-pinned adapter qualification using official documentation during implementation.

## Dispatch, retries, and cancellation

Persist dispatch intent before attempting an external effect. Check authority and attempt eligibility at that decision. If the process crashes before the send is known, the effect may be unknown. A stable remote idempotency key or status lookup can resolve ambiguity only within the provider's documented contract. Otherwise reconciliation is required.

Cancellation first fences result eligibility and future dispatch, then propagates to owned descendants and cleans up. Completion may race with cancellation; one terminal delivery rule governs local callback ownership, while external settlement continues independently. Late replies attach to the original operation and can settle it without advancing a replacement attempt.

Local publication can offer transactional deduplication because its outcome record and effects share an atomic store contract. This does not imply exactly-once semantics for arbitrary external APIs.

## Terminal sessions and services

A session binds a working snapshot/overlay, executable/environment, containment handle, input mode, output streams, limits, and owner. Stdin data, EOF, resize, exit code, signal termination, and timeout have separate events. Output uses ordered artifact chunks with bounded inline excerpts and explicit truncation.

Process groups alone are not a universal descendant-containment guarantee. Each host adapter must qualify how descendants, inherited descriptors, background services, and escaped work are detected or contained. Cancellation reports unresolved processes/effects rather than declaring success when only the parent exited.

Background services have owned endpoint handles, health observations, expiration, authority scope, and cleanup state. Artifact completion and service shutdown are separate. Browser-only execution exposes unsupported local-process operations; a remote broker is explicit in the capability and cost model.

## Verification boundary

Controlled backends inject malformed streams, lost acknowledgements, duplicate replies, cancellation, output overflow, service leaks, and uncertain billing. Native/browser parity compares normalized supported semantics and records differences. The design does not freeze unverified platform syscalls or current provider behavior; those remain concrete qualification tasks, with no silent assumptions hidden behind a generic tool API.

