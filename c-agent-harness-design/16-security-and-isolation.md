# Security Authority and Isolation

Status: required threat model and enforcement design. Concrete sandbox defaults depend on measured backend evaluations.

## Threat and failure model

Cover buggy or adversarial generated code, malformed parser input, compromised tools, instruction injection through retrieved content, accidental secret disclosure, resource exhaustion, stale authority, corrupt state and host failures. Distinguish a cooperative agent making mistakes from arbitrary code execution inside its failure domain.

State which deployment is single-user, which shares infrastructure, and which requires tenant separation. C memory safety failures can cross logical actor boundaries within one process. A process, container, microVM and browser worker each has different isolation assumptions; none should inherit another profile's claim.

## Capability model

Grants identify issuer, subject/incarnation, permitted operation, object/resource scope, limits, delegation rules and revocation state. Check authority at meaningful effect and publication boundaries. Historical grants explain prior actions but do not authorize restored actors today.

Separate source-edit authority, publication authority, activation authority, evaluator-policy authority, recovery-store access and supervisor upgrades. An agent may propose a change to a protected component without gaining permission to install or execute it as the governing authority.

## Enforced managed objects

Keep backing stores outside ordinary tool mounts and process access. Test inherited descriptors, aliases, links, path traversal, alternative APIs and privileged helper paths. A filesystem projection should not carry writable handles into the authoritative store.

The broker validates authenticated identity and current scope. Never trust model-supplied role names, node IDs or claims that a change was already approved. Typed operations reduce ambiguity but still require authorization and semantic validation.

## Isolation backend contract

Standardize create, launch, exec, stop, filesystem attachment, network policy, accounting, cleanup and optional checkpoint/restore. Record platform prerequisites and supported host configurations.

Evaluate Firecracker, Podman and the provisionally identified smol machines against the same workloads. Measure total guest/runtime costs, startup, branching, checkpoint behavior, failure cleanup and limitations. Decide actor placement: many actors per trusted process for efficiency, or stronger boundaries for untrusted candidate code and tools.

## Secrets and egress

Use scoped credential references and host-mediated access where possible. Keep long-lived provider keys out of browser artifacts and ordinary model context. Apply explicit egress policy, log redaction, snapshot handling and revocation. Hashing a low-entropy secret is not safe public redaction.

Backups and retained execution records can contain sensitive material. Define who can decrypt or access them, how revoked authority behaves on restore, and how deletion/redaction affects replay. Do not promise both irreversible erasure and perfect historical reproduction of the erased content.

## Trust through knowledge pipelines

Track source authority through documents, search results, summaries and handoffs. A source can be useful evidence without being permitted to instruct the harness. Only authorized operations promote content into governing policy or acceptance criteria.

Prompts can guide behavior, but enforcement belongs in capability checks, object validation, sandbox boundaries and evaluator authority. The documentation format requirement uses both prompting and mechanical gates for the same reason.

## C hardening and provider containment

Define allocation ownership, checked lengths, bounded decoding, integer-overflow handling, generation-checked handles and cleanup rules. Use compiler diagnostics, sanitizers, fuzzing and appropriate static analysis for high-risk native boundaries. These checks improve evidence; they are not a proof of universal security.

Run large parsers, plugins, build tools and candidate binaries with bounded resources in suitable failure domains. Cancellation and worker death must release pins and handles without permitting stale callbacks to touch reclaimed memory.

## Recovery authority

Protect retained versions, activation records and evaluation policy from candidate write authority. An external launcher must be able to stop a failed candidate and select a known working runtime. The launcher's own update process needs a separate fallback and integrity policy.

If the host kernel, recovery authority or all backups are compromised or destroyed, the ordinary rollback guarantee does not apply. Name those limits in the product claim and test the recoverable cases rigorously.

## Acceptance evidence

Demonstrate denied file and network capabilities, revoked grants during execution, malformed payload containment, candidate crashes, resource exhaustion, protected evaluator criteria, safe browser credential routing and cleanup after abandoned sandboxes. Measure the actual configured boundary, not a backend's name alone.

Related: [managed workspaces](04-managed-objects-and-workspaces.md), [recovery](17-self-modification-and-recovery.md), [browser profiles](18-browser-and-deployment-profiles.md), [build provenance](19-builds-dependencies-and-packaging.md).
