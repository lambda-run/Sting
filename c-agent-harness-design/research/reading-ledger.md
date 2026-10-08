# Primary-paper reading ledger

Research date: 2026-10-07. This ledger records the specific full-text sections inspected. It does not claim every proof or experiment was independently reproduced. Search queries were issued separately for all 77 audit tasks; relevant papers are reused across tasks where the contracts overlap. The source observations below are distinct from the proposed harness design in the task notes and dossiers. No abstract-only candidate is used as a substantive foundation.

<a id="p01"></a>

## P01 MemGPT: Towards LLMs as Operating Systems

Packer et al.; arXiv:2310.08560v2, 2024. [Primary paper](https://arxiv.org/html/2310.08560v2).

**Inspected:** §2.1–2.4; §3 conversation and document experiments.

**Finding and scope:** Tiered memory, paging, and recursive summaries offer an explicit context-management mechanism. Evaluated retrieval and conversation behavior depend on the model; an evicted message surviving in recall does not ensure it influences a later answer.

**Application and limit:** Use paging as an optimization; add immutable manifests and separate obligation storage. This paper does not establish transactional freshness, authority preservation, or lossless summarization.

<a id="p02"></a>

## P02 Lost in the Middle: How Language Models Use Long Contexts

Liu et al.; TACL 2024. [Primary paper](https://aclanthology.org/2024.tacl-1.9.pdf).

**Inspected:** Experimental setup and relevant-document position tests; query-aware contextualization and discussion.

**Finding and scope:** Controlled question-answering and key-value experiments reveal sensitivity to relevant-information position and context length. The tested models and tasks bound the result; the paper does not provide a universal utilization guarantee for future models.

**Application and limit:** Use position-permutation and obligation-recall evaluations for each pinned model. Do not derive a universal safe token limit or assert that mandatory text was obeyed merely because it was included.

<a id="p03"></a>

## P03 LLMLingua: Compressing Prompts for Accelerated Inference of Large Language Models

Jiang et al.; EMNLP 2023. [Primary paper](https://aclanthology.org/2023.emnlp-main.825.pdf).

**Inspected:** §3 problem formulation and budget controller; coarse and iterative compression methods.

**Finding and scope:** Compression balances a target budget with output-distribution preservation, using component budgets and iterative token selection. Empirical task performance is not a proof that every requirement or qualification survives.

**Application and limit:** Allow optional compression of selected evidence payloads, retain their originals, and exclude authoritative criteria and pending effects from lossy compaction.

<a id="p04"></a>

## P04 The Instruction Hierarchy: Training LLMs to Prioritize Privileged Instructions

Wallace et al.; arXiv:2404.13208v1, 2024. [Primary paper](https://arxiv.org/html/2404.13208v1).

**Inspected:** Training methodology, held-out attack evaluation, overrefusals, §5 limitations.

**Finding and scope:** Training distinguishes instruction priorities and tests resistance to lower-priority malicious instructions. Results are empirical and model-specific; the discussion treats system defenses as complementary.

**Application and limit:** Keep provenance labels and broker authorization outside the model. A model-generated summary never inherits governing authority from its wording or channel alone.

<a id="p05"></a>

## P05 Adapton: Composable, Demand-Driven Incremental Computation

Hammer et al.; author-hosted 2013 technical draft associated with PLDI 2014 work. [Primary paper](https://www.cs.umd.edu/~mwh/papers/adapton-submit.pdf).

**Inspected:** §5.1 implementation of demanded computation graph; dirtying, forcing, and trace reconstruction.

**Finding and scope:** Ordered dependency edges retain observations. Changes dirty dependents; demand rechecks dependencies and recomputes when observed values differ. This acyclic computation mechanism assumes controlled reads; its garbage-collected implementation is not a C reclamation design.

**Application and limit:** Use trusted read instrumentation and atomic publication of value plus receipt. Treat cyclic semantic analyses and nondeterministic model observations separately.

<a id="p06"></a>

## P06 Build Systems à la Carte

Mokhov, Mitchell, Peyton Jones; ICFP 2018. [Primary paper](https://www.microsoft.com/en-us/research/wp-content/uploads/2018/03/build-systems-final.pdf).

**Inspected:** §4.2–4.3 traces and caching; scheduler/rebuilder decomposition.

**Finding and scope:** The framework separates scheduling from rebuilding and compares verifying and constructive traces. Deep traces and reuse rely on task semantics, including determinism; value reuse and provenance are distinct concerns.

**Application and limit:** Use explicit query definitions and fresh validation receipts. Store model outputs as observations rather than assuming a repeated prompt deterministically rebuilds an identical result.

<a id="p07"></a>

## P07 Serializable Snapshot Isolation in PostgreSQL

Ports and Grittner; VLDB 2012. [Primary paper](https://arxiv.org/pdf/1208.4179).

**Inspected:** Snapshot-isolation anomaly examples; predicate locking; §5 implementation and memory management.

**Finding and scope:** Snapshot isolation admits write skew. SSI tracks read/write antidependencies, including predicates, using nonblocking read records and conservative coarsening. Retention and index changes matter to detection.

**Application and limit:** Use conservative predicate generations at the harness publication boundary. This proposal does not implement SSI and does not assume Turso supplies PostgreSQL's isolation semantics.

<a id="p08"></a>

## P08 Differential Dataflow

McSherry, Murray, Isaacs, Isard; CIDR 2013. [Primary paper](https://www.cidrdb.org/cidr2013/Papers/CIDR13_Paper111.pdf).

**Inspected:** §3.2–3.4 partially ordered changes, iteration, and consolidation.

**Finding and scope:** Changes indexed by partially ordered times support incremental iterative computations. Epoch and iteration dimensions distinguish progress; compaction must respect which future updates remain possible.

**Application and limit:** Make fixed-point analysis an explicit provider contract with a completeness frontier. An exhausted iteration budget is incomplete, not an empty or negative answer.

<a id="p09"></a>

## P09 Incremental Computation with Names

Hammer et al.; OOPSLA 2015 author PDF with proof supplement. [Primary paper](https://research.cs.queensu.ca/home/jana/papers/noma/Hammer15_names.pdf).

**Inspected:** Names and namespaces; §4 operational semantics; Theorem B.13 assumptions.

**Finding and scope:** Programmer-chosen names and namespaces control reuse across incremental executions. From-scratch consistency is conditional on the formal graph/derivation requirements, not an unrestricted identity theorem.

**Application and limit:** Distinguish stable allocation names from semantic symbol identity. Only explicit operations or justified correspondence may preserve logical identity through edits.

<a id="p10"></a>

## P10 A Theory of Name Resolution

Néron, Tolmach, Visser, Wachsmuth; ESOP 2015. [Primary paper](https://eelcovisser.org/publications/2015/NeronTVW15.pdf).

**Inspected:** §2 scope graphs, resolution paths, specificity; overview of §5–6.

**Finding and scope:** Language-specific syntax maps into scope graphs; resolution considers visibility and path specificity, with undefined and ambiguous references representable. The mappings themselves require language-specific semantics.

**Application and limit:** Maintain binding edges separately from tree containment. A rename or move must validate affected resolution paths rather than rely on nonoverlapping syntax fields.

<a id="p11"></a>

## P11 Combinators for Bi-Directional Tree Transformations

Foster et al.; author-hosted POPL 2005 paper. [Primary paper](https://www.cs.cornell.edu/~jnfoster/papers/lenses.pdf).

**Inspected:** §3 semantic foundations and GetPut/PutGet; optional PutPut.

**Finding and scope:** Partial lenses relate a view with its original source. GetPut and PutGet express distinct consistency obligations; PutPut is an additional law not required of every combinator in this paper.

**Application and limit:** Use bounded, declared-domain source/view editors and retained complements. Arbitrary lowered IR and source code are not assumed mutually invertible.

<a id="p12"></a>

## P12 Verifying Semantic Conflict-Freedom in Three-Way Program Merges

Sousa, Dillig, Lahiri; arXiv:1802.06551, 2018 preprint. [Primary paper](https://arxiv.org/pdf/1802.06551).

**Inspected:** §4 Definition 4.4; §5 verification algorithm.

**Finding and scope:** The semantic merge condition compares changed observable outputs of base, variants, and merge. Syntactically disjoint edits can conflict; the formal condition quantifies over executions where the programs terminate.

**Application and limit:** Use the distinction to define candidate validation tiers. Do not present a passing build or this restricted verification method as a universal proof for arbitrary C, concurrency, undefined behavior, or external effects.

<a id="p13"></a>

## P13 SHOP2: An HTN Planning System

Nau et al.; JAIR 2003. [Primary paper](https://www.cs.umd.edu/~nau/papers/nau2003shop2.pdf).

**Inspected:** §3.1 operators/methods; §3.3 branch-and-bound, domain correctness, anti-interleaving.

**Finding and scope:** Methods decompose tasks under preconditions into ordered or partially ordered subtasks. Search correctness is relative to the modeled domain; the paper describes incorrect hand-written domains yielding incorrect competition solutions.

**Application and limit:** Separate desired outcomes from methods and real-world evidence. A planner's completed decomposition is insufficient to accept a harness goal.

<a id="p14"></a>

## P14 Provenance Semirings

Green, Karvounarakis, Tannen; PODS 2007. [Primary paper](https://www.cs.ucdavis.edu/~green/papers/pods07.pdf).

**Inspected:** §3 positive relational algebra; §4 provenance polynomials.

**Finding and scope:** Alternative derivations and joint contributions have different algebraic structure. A flat set of contributing inputs can lose how a result was obtained. The treatment inspected is positive relational algebra, not unrestricted negation or epistemic truth.

**Application and limit:** Store typed derivation graphs; retain predicate receipts separately for absence. Provenance indicates origin and dependence, not that a claim is correct or authorized.

<a id="p15"></a>

## P15 Dominant Resource Fairness: Fair Allocation of Multiple Resource Types

Ghodsi et al.; NSDI 2011. [Primary paper](https://www.usenix.org/events/nsdi11/tech/full_papers/Ghodsi.pdf).

**Inspected:** §4 computation model and Algorithm 1; demand-vector examples.

**Finding and scope:** Allocation considers each user's dominant share across resource types. Task demand vectors and available capacity govern admission. These allocation properties do not by themselves eliminate dependency deadlocks or bound uncooperative task duration.

**Application and limit:** Track multi-resource reservations per principal. Combine fairness accounting with explicit acquisition rules, cancellation reserves, and killable workers.

<a id="p16"></a>

## P16 Resource Containers: A New Facility for Resource Management in Server Systems

Banga, Druschel, Mogul; OSDI 1999. [Primary paper](https://www.usenix.org/events/osdi99/full_papers/banga/banga.pdf).

**Inspected:** §3 resource principals, protection domains, and network work accounting.

**Finding and scope:** The unit charged for an activity can differ from its process or thread: work may cross protection domains or share one process. Accounting tied only to execution containers misses associated work.

**Application and limit:** Charge a goal's parsers, model calls, stored history, and descendants to a shared budget lineage. Isolation and accounting remain separate contracts.

<a id="p17"></a>

## P17 Hazard Pointers: Safe Memory Reclamation for Lock-Free Objects

Michael; IEEE TPDS 2004, university-hosted paper copy. [Primary paper](https://www.cs.otago.ac.nz/cosc440/readings/hazard-pointers.pdf).

**Inspected:** §3 hazard records, retired lists and scanning; ABA assumptions.

**Finding and scope:** Readers publish protected references before reclamation; retired nodes are reused only when absent from the relevant protection set. The algorithm has explicit reader discipline and ABA assumptions.

**Application and limit:** Do not mix ad hoc lock-free access with ordinary freeing. Begin with owner-thread mutation and retained immutable snapshots; require a separate memory-ordering proof before adopting hazard pointers.

<a id="p18"></a>

## P18 CETS: Compiler-Enforced Temporal Safety for C

Nagarakatte et al.; ISMM 2010. [Primary paper](https://acg.cis.upenn.edu/papers/ismm10_cets.pdf).

**Inspected:** §2.3–2.4 design tradeoffs; §3 lock/key checking.

**Finding and scope:** Allocation identity distinguishes an old pointer from a new allocation at the same address. CETS propagates pointer metadata and checks lock/key validity; its temporal guarantee also requires spatial safety.

**Application and limit:** Generation-checked API handles address stale handle reuse only. They do not make arbitrary C pointers memory safe or remove the need for bounds checks and sanitizers.

<a id="p19"></a>

## P19 RRB-Trees: Efficient Immutable Vectors

Bagwell and Rompf; author paper, technical-report version hosted as a 2012 reference copy. [Primary paper](https://rtheunissen.github.io/bst/docs/references/2012_bagwell_rompf.pdf).

**Inspected:** §2 relaxed radix indexing, range arrays, concatenation.

**Finding and scope:** Range metadata supports indexed immutable sequences with relaxed tree shapes and structural reuse. Locality and node size affect performance; the paper's measurements do not establish optimal chunk sizing for semantic graphs.

**Application and limit:** Prototype child vectors and source chunks independently of logical field granularity. Preserve complete language payloads and measure edits, sharing, and retained-history cost on harness workloads.

<a id="p20"></a>

## P20 Venti: A New Approach to Archival Storage

Quinlan and Dorward; FAST 2002. [Primary paper](https://www.usenix.org/legacy/events/fast02/quinlan/quinlan_html/).

**Inspected:** §3 block addressing; §4.1 Vac and §4.2 physical-backup proposal.

**Finding and scope:** Content-addressed immutable blocks enable deduplication and tree-root archives; restoration still needs reachable underlying blocks. The physical-backup discussion includes a proposal, not a completed implementation.

**Application and limit:** Separate content identity from logical identity and validate the entire backup closure. Do not adopt the paper's historical SHA-1 choice; select and version a current digest policy independently.

<a id="p21"></a>

## P21 Implementing Linearizability at Large Scale and Low Latency

Lee et al.; SOSP 2015, RIFL. [Primary paper](https://web.stanford.edu/~ouster/cgi-bin/papers/rifl.pdf).

**Inspected:** §3 leases and ambiguity; §4.1 RPC lifetime and durable completion records.

**Finding and scope:** Retry identity and completion records suppress duplicate execution. Completion records must become durable atomically with effects; lease expiry constrains safe retry and reclamation. Some outcomes can still be reported as ambiguous.

**Application and limit:** Use transactional deduplication for local publication. External APIs without compatible atomicity or idempotency guarantees require reconciliation rather than a claim of exactly-once execution.

<a id="p22"></a>

## P22 Cancellation in Systems: An Empirical Study of Task Cancellation Patterns and Failures

Sethi et al.; OSDI 2022. [Primary paper](https://www.usenix.org/system/files/osdi22-sethi.pdf).

**Inspected:** §5 initiation/propagation/fulfillment failures; §5.3 cleanup taxonomy.

**Finding and scope:** Cancellation can fail at initiation, propagation, checking, and cleanup. The empirical systems studied include several managed-language mechanisms, so the results are a failure taxonomy rather than a C implementation guarantee.

**Application and limit:** Use durable cancellation intent, descendant ownership, cleanup outcomes, and late-result fencing. Define result eligibility independently from external-effect settlement.

<a id="p23"></a>

## P23 Kitsune: Efficient, General-purpose Dynamic Software Updating for C

Hayden et al.; OOPSLA 2012. [Primary paper](https://www.cs.umd.edu/~mwh/papers/kitsune.pdf).

**Inspected:** §2 API and example, update points, control/data migration.

**Finding and scope:** Programmers introduce update points and migration logic; a new version resumes appropriate control with converted state. Quiescence is explicit and application-dependent.

**Application and limit:** Use actor safe points and versioned durable frames; initially prefer checkpoint/restart over arbitrary in-process patching. Independent disaster restore is an additional requirement, not supplied by dynamic updating.

<a id="p24"></a>

## P24 Online, Asynchronous Schema Change in F1

Rae et al.; VLDB 2013. [Primary paper](https://www.vldb.org/pvldb/vol6/p1045-rae.pdf).

**Inspected:** §3.1 intermediate schema states; §3.2 consistency and coexistence restriction.

**Finding and scope:** Intermediate absent/delete-only/write-only/public states make certain schema transitions safe. The protocol restricts concurrent schema versions to adjacent versions and specifies consistency obligations.

**Application and limit:** Use explicit reader/writer compatibility states and fence incompatible old writers. General harness upgrades require a version-set manifest beyond a database schema number.

<a id="p25"></a>

## P25 Macaroons: Cookies with Contextual Caveats for Decentralized Authorization in the Cloud

Birgisson et al.; IEEE S&P 2014. [Primary paper](https://theory.stanford.edu/~ataly/Papers/macaroons.pdf).

**Inspected:** §II caveats and attenuation; §III concrete construction.

**Finding and scope:** Derived authority is restricted by caveats evaluated for each request; third-party discharges can add conditions such as revocation checks. Bearer credentials still require careful handling and deployment policy.

**Application and limit:** Represent narrowed grants and check current authority at the broker. Do not expose credentials to model context or infer immediate global revocation from token expiry alone.

<a id="p26"></a>

## P26 Linearizability: A Correctness Condition for Concurrent Objects

Herlihy and Wing; ACM TOPLAS 1990. [Primary paper](https://www.cs.cmu.edu/~wing/publications/HerlihyWing90.pdf).

**Inspected:** §2 histories and definition; overlapping invocation/response examples.

**Finding and scope:** Concurrent histories are related to legal sequential object behavior while preserving real-time precedence. A pending call is not equivalent to a known failure; object semantics determine allowed outcomes.

**Application and limit:** Name local commit, revocation, dispatch authorization, and activation points separately. No single local atomic point can retroactively stop an external effect already dispatched.

<a id="p27"></a>

## P27 Finding and Reproducing Heisenbugs in Concurrent Programs

Musuvathi et al.; OSDI 2008, CHESS. [Primary paper](https://www.usenix.org/events/osdi08/tech/full_papers/musuvathi/musuvathi.pdf).

**Inspected:** §3.2 abstraction layer; §3.3 happens-before scheduling and replay.

**Finding and scope:** Controlled scheduling depends on modeling the relevant synchronization APIs; callbacks can be independent schedulable tasks. Reproduction depends on inputs and exposed nondeterminism.

**Application and limit:** Make time, I/O, model streams, worker replies, and durable boundaries explicit test events. Bounded exploration covers only the modeled state space.

<a id="p28"></a>

## P28 FoundationDB: A Distributed Unbundled Transactional Key Value Store

Zhou et al.; SIGMOD 2021. [Primary paper](https://www.foundationdb.org/files/fdb-paper.pdf).

**Inspected:** §4 deterministic simulation, oracles, and fault injection.

**Finding and scope:** The production system was designed to abstract nondeterministic inputs for deterministic simulation. Fault injection, assertions, and coverage tuning are integrated, including recovery after environmental failures cease.

**Application and limit:** Build host ports for both real and simulated backends from the start. The accompanying Python model is a specification prototype, not equivalent to simulation of production C.

<a id="p29"></a>

## P29 All File Systems Are Not Created Equal: On the Complexity of Crafting Crash-Consistent Applications

Pillai et al.; OSDI 2014. [Primary paper](https://www.usenix.org/system/files/conference/osdi14/osdi14-paper-pillai.pdf).

**Inspected:** §2 persistence properties and BOB; §3 ALICE motivation.

**Finding and scope:** Observed ordering and atomicity vary across filesystems and configurations. Crash exploration can find violating states, but absence of a discovered counterexample is not a universal proof.

**Application and limit:** Specify durability requirements per host adapter and inject faults at cross-store boundaries. Do not assume rename or successful write alone implies a durable multi-object checkpoint.

<a id="p30"></a>

## P30 Scientific Benchmarking of Parallel Computing Systems: Twelve Ways to Tell the Masses When Reporting Performance Results

Hoefler and Belli; SC 2015. [Primary paper](https://htor.ethz.ch/publications/img/hoefler-scientific-benchmarking.pdf).

**Inspected:** §3.2 statistical comparison and quantiles; §4 experimental design.

**Finding and scope:** Variation, effect size, workload control, and percentile choice affect conclusions. Mean or median can hide differences relevant to tail latency.

**Application and limit:** Bind every claim to workload and configuration revisions, raw samples, failures, and a declared analysis procedure. No harness footprint or throughput number is established by this research.

<a id="p31"></a>

## P31 Finding and Understanding Bugs in C Compilers

Yang, Chen, Eide, Regehr; PLDI 2011. [Primary paper](https://users.cs.utah.edu/~regehr/papers/pldi11-preprint.pdf).

**Inspected:** §2.3 program generation and safety filters; stated language exclusions.

**Finding and scope:** Csmith generates programs with grammar and semantic checks to support compiler testing while avoiding confounding invalid behavior. The inspected version explicitly excludes some language constructs.

**Application and limit:** Combine generated defined-behavior fixtures with a separate full language coverage ledger. A fuzz generator's supported subset never defines the harness's promised language scope.

