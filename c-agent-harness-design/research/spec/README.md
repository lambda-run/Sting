# Executable specification prototype

These are finite abstract protocol models, not a harness implementation. They use only Python's standard library. The C header is a declaration-only design sketch and has no linked implementation or stable ABI.

Run from this directory:

```sh
python3 explore.py
cc -std=c17 -Wall -Wextra -Werror -pedantic -fsyntax-only -x c contracts.h
```

The explorer rewrites [results.json](results.json). The checked run explored all reachable states in three correct finite models: **790 states and 2,229 transitions in total**, counting each model's state space separately. All scoped safety assertions held. Five deliberately faulty variants each produced a shortest counterexample. The header passed the shown C17 syntax check; that is not a test of ABI stability, ownership enforcement, or implementation correctness.

| Model | Bounds | Checked safety | Deliberate faults |
|---|---|---|---|
| Commit | Two proposals, one insertion each, one parser upgrade, one grant revocation, one cancellation each | No duplicate absent-base insertion; no stale-interpretation or ineligible publication | Omit predicate check; omit provider check; omit eligibility check |
| Retention | One object and one checkpoint | Retained checkpoint root never refers to reclaimed object | Omit preparation pin |
| Activation | One candidate, one promotion, at most two crashes | Promoted/active set has durable closure | Permit promotion based on volatile object write |

The commit model permits late candidate completion after cancellation. Cancellation and grant withdrawal are ordered independently of publication. Already committed work remains historical; later revocation does not retroactively make its earlier commit invalid. It models grant authority for publication, not retrieval confidentiality or external dispatch.

The retention model treats closure enumeration as reading references to existing objects, not copying all bytes into a separate failure domain. Its preparation pin protects those objects until a durable checkpoint root takes over. The faulty model demonstrates the interval between enumeration and root publication.

The activation model assumes a complete old set always exists. Blob persistence and activation-record persistence are abstract atomic events, and crash discards volatile state. It checks reference closure and selection ordering, not database recovery, partial-sector writes, signature verification, migration semantics, or runtime startup success.

Each model is explored independently. Their union is not a proof of the full composed system. Production work must combine their state variables, refine atomic actions to real adapters, and validate additional invariants from the [shared contract](../00-shared-contract.md). The models do not check unbounded liveness/fairness, C memory ordering, arbitrary AST semantics, remote effect settlement, billing, confidentiality, or malicious native code.

The false variants intentionally use the same safety oracles as the correct variants. A counterexample is expected and does not indicate the correct model failed. State counts for failing variants stop at the first violation; they are not exhaustive totals for those faulty graphs.

Primary research basis: P21, P26–P29 in the [reading ledger](../reading-ledger.md). The algorithms and examples here are original simplified specification code, not copies of those systems.
