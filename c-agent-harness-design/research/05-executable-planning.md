# Executable planning and goal acceptance

Research basis: P06, P13–P16, P21–P22, and P25–P26 in the [reading ledger](reading-ledger.md). Tasks: [PLN-01](tasks/PLN-01.md), [PLN-02](tasks/PLN-02.md), [PLN-03](tasks/PLN-03.md), [PLN-04](tasks/PLN-04.md), [PLN-05](tasks/PLN-05.md), [PLN-06](tasks/PLN-06.md), [PLN-07](tasks/PLN-07.md).

## Distinct objects and meanings

```text
Goal       = outcome criteria + authority + revision
Method     = proposed decomposition + assumptions + effects
Plan       = selected methods + control flow + revision
Attempt    = immutable inputs + lifecycle + resources + outputs
Evidence   = check/observation + dependencies + scope + limitations
Acceptance = authorized decision + criterion revision + evidence closure
```

The planner proposes methods; the executor schedules attempts; the evaluator checks evidence; the coordinator records acceptance. They can be implemented as cooperating actors but cannot collapse these meanings into one mutable status field. A task checklist is a human projection of this state, not its authority.

## Control-flow semantics

| Construct | Enabling rule | Completion rule | Failure/uncertainty |
|---|---|---|---|
| Sequence | Predecessor's declared gate satisfied | Final required gate satisfied | Preserve partial evidence and effects |
| All-of | Each branch admitted independently | Every required criterion has eligible evidence | One failure does not erase other branches |
| Any-of | Alternatives admitted under shared budget | One selection accepted atomically | Fence losers; reconcile their effects |
| Conditional | Condition has required evidence state | Chosen branch's criteria satisfied | Unknown blocks or follows explicit uncertainty branch |
| Speculative | Candidate-only/read-only grant | Selection grants publication rights | No unselected external mutation |
| Recovery | Named failure/uncertainty event | Recovery goal accepted | Finite budget and explicit terminal escalation |

A method's declared preconditions are checked against receipt-bearing observations. Methods may contain alternatives, partial orders, and resource prerequisites. The plan graph need not be a simple DAG of task descriptions, but any cycles in recovery or repetition require a terminating policy or a declared long-lived service semantics.

## Delegation and budgets

Delegation attenuates scope and reserves resources against a common principal. Parent budget is not copied to each child. Reservations include speculative branches, retained artifacts, pending model calls, and uncertain billing. A stopped parent fences descendants' new dispatch while allowing necessary settlement and cleanup under separate limited authority.

An attempt waiting on a model releases ordinary executor resources. Its continuation and obligations remain durable, and its retention cost stays charged. Resource prerequisites are executable admission conditions, not suggestions in a prompt.

## Replanning and evidence

A new plan revision classifies running attempts as continue, revalidate, candidate-only salvage, cancel-and-reconcile, or obsolete. Original inputs remain immutable. Reuse is a separate adoption record checking criterion definition, input closure, configuration, host, provider, evaluator, and authority. Native evidence can support a property common to hosts only when the declared applicability rule justifies it.

For a goal amended from native-only to native-and-browser, keep valid native build evidence but add browser-specific criteria. Do not restart everything automatically, and do not claim that native success satisfies the new browser requirement. Pending external effects remain attached to the goal lineage through replanning.

## Completion and documentation

The acceptance gate reads exact criteria, eligible evidence, required Markdown nodes, and effect settlement. It emits per-criterion pass/fail/unknown with reasons. The coordinator rechecks the goal revision and current authority before committing acceptance. Markdown requirements can enforce sections, links, API contracts, and provenance structurally; prose adequacy may require a named review step.

Historical acceptance remains true as a historical event even when current dependencies invalidate its evidence. The inspector shows both accepted-at revision and current validity. Importing old todos preserves identity and wording without inventing attempts.

The first executable slice should implement one goal with two alternatives, a shared budget, a documentation gate, and one any-of selection race. All larger planning constructs remain visible requirements; staging implementation does not redefine the intended scope.

