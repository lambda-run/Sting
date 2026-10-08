#!/usr/bin/env python3
"""Finite protocol specifications. No network, model provider, or runtime backend.

Each successor is an atomic abstract event. This is safety exploration, not an
implementation test or unbounded liveness proof. Deliberate mutants test oracles.
"""
from collections import deque
from dataclasses import dataclass, replace
import json
from pathlib import Path


def set_at(values, index, value):
    result = list(values)
    result[index] = value
    return tuple(result)


def explore(name, initial, successors, invariant):
    queue = deque([initial])
    parent = {initial: None}
    edges = 0
    while queue:
        state = queue.popleft()
        error = invariant(state)
        if error:
            trace = []
            node = state
            while parent[node] is not None:
                previous, action = parent[node]
                trace.append(action)
                node = previous
            return dict(name=name, status="counterexample", states_discovered=len(parent),
                        transitions_examined=edges, violated=error,
                        shortest_trace=list(reversed(trace)))
        for action, target in successors(state):
            edges += 1
            if target not in parent:
                parent[target] = (state, action)
                queue.append(target)
    return dict(name=name, status="safe_in_finite_model", states_discovered=len(parent),
                transitions_examined=edges, violated=None, shortest_trace=[])


@dataclass(frozen=True)
class Commit:
    # Per proposal: 0 new, 1 observed absent, 2 ready, 3 committed, 4 rejected,
    # 5 observed present. Cancellation is independent and may precede a late build.
    stage: tuple = (0, 0)
    scope_read: tuple = (-1, -1)
    provider_read: tuple = (-1, -1)
    cancelled: tuple = (False, False)
    scope_generation: int = 0
    exports: int = 0
    provider: int = 0
    grant: bool = True
    violation: str = ""


def commit_successors(state, mutant=""):
    for i in range(2):
        label = "AB"[i]
        if state.stage[i] == 0:
            if state.exports == 0:
                yield f"{label}: observe absent export at scope {state.scope_generation}, provider {state.provider}", replace(
                    state, stage=set_at(state.stage, i, 1),
                    scope_read=set_at(state.scope_read, i, state.scope_generation),
                    provider_read=set_at(state.provider_read, i, state.provider))
            else:
                yield f"{label}: observe existing export; do not propose insertion", replace(
                    state, stage=set_at(state.stage, i, 5))
        if state.stage[i] == 1:
            yield f"{label}: build completes (may be late)", replace(state, stage=set_at(state.stage, i, 2))
        if not state.cancelled[i]:
            yield f"human: cancel {label}", replace(state, cancelled=set_at(state.cancelled, i, True))
        if state.stage[i] == 2:
            predicate_ok = state.scope_read[i] == state.scope_generation
            provider_ok = state.provider_read[i] == state.provider
            eligibility_ok = state.grant and not state.cancelled[i]
            allowed = ((predicate_ok or mutant == "omit_predicate")
                       and (provider_ok or mutant == "omit_provider")
                       and (eligibility_ok or mutant == "omit_eligibility"))
            if allowed:
                error = state.violation
                if not eligibility_ok:
                    error = "I04/I05: publish after cancellation or revoked grant"
                elif not provider_ok:
                    error = "I01: publish under stale provider interpretation"
                yield f"{label}: atomically validate and publish", replace(
                    state, stage=set_at(state.stage, i, 3), exports=state.exports + 1,
                    scope_generation=state.scope_generation + 1, violation=error)
            else:
                yield f"{label}: reject stale or ineligible publication", replace(
                    state, stage=set_at(state.stage, i, 4))
    if state.grant:
        yield "human: revoke grant", replace(state, grant=False)
    if state.provider == 0:
        yield "upgrade: advance parser/provider interpretation", replace(state, provider=1)


def commit_invariant(state):
    if state.exports > 1:
        return "I01: two insertions accepted after the same absent-export observation"
    return state.violation or None


@dataclass(frozen=True)
class Retention:
    exists: bool = True
    pin: bool = False
    # 0 new, 1 checkpoint begun, 2 closure enumerated, 3 root committed, 4 failed
    phase: int = 0


def retention_successors(state, mutant=False):
    if state.phase == 0:
        if state.exists:
            yield ("checkpoint: begin without pin (deliberate bug)" if mutant
                   else "checkpoint: register pin before reading closure"), replace(
                state, phase=1, pin=not mutant)
        else:
            yield "checkpoint: fail because source closure is gone", replace(state, phase=4)
    if state.phase == 1:
        yield "checkpoint: enumerate closure" if state.exists else "checkpoint: detect unavailable closure", replace(
            state, phase=2 if state.exists else 4, pin=state.pin if state.exists else False)
    if state.phase == 2:
        # Retention promise is relied on between enumeration and root commit.
        yield "checkpoint: atomically install durable root and release pin", replace(state, phase=3, pin=False)
    if state.exists and not state.pin and state.phase != 3:
        yield "GC: collect unrooted, unpinned object", replace(state, exists=False)


def retention_invariant(state):
    if (state.pin or state.phase == 3) and not state.exists:
        return "I07/I08: retained checkpoint references reclaimed object"
    return None


@dataclass(frozen=True)
class Activation:
    blob_written: bool = False
    blob_durable: bool = False
    record_written: bool = False
    record_durable: bool = False
    active_new: bool = False
    crashes: int = 0


def activation_successors(state, mutant=False):
    if not state.blob_written:
        yield "prepare: write candidate closure (volatile)", replace(state, blob_written=True)
    if state.blob_written and not state.blob_durable:
        yield "storage: persist candidate closure", replace(state, blob_durable=True)
    if not state.record_written and (state.blob_durable or (mutant and state.blob_written)):
        yield "promote: write activation record", replace(state, record_written=True)
    if state.record_written and not state.record_durable:
        yield "storage: persist activation record", replace(state, record_durable=True)
    if state.record_durable and not state.active_new:
        yield "launcher: activate selected new set", replace(state, active_new=True)
    if state.crashes < 2:
        yield "crash/boot: discard volatile writes and select durable record", replace(
            state, blob_written=state.blob_durable, record_written=state.record_durable,
            active_new=state.record_durable, crashes=state.crashes + 1)


def activation_invariant(state):
    if state.record_durable and not state.blob_durable:
        return "I07/I11: durable activation record lacks durable candidate closure"
    if state.active_new and not (state.record_durable and state.blob_durable):
        return "I11: active runtime has no complete durable promoted set"
    return None


def main():
    results = []
    for mutant in ("", "omit_predicate", "omit_provider", "omit_eligibility"):
        result = explore("commit/" + (mutant or "correct"), Commit(),
                         lambda s, m=mutant: commit_successors(s, m), commit_invariant)
        expected = "counterexample" if mutant else "safe_in_finite_model"
        assert result["status"] == expected, result
        results.append(result)
    for mutant in (False, True):
        result = explore("retention/" + ("omit_pin" if mutant else "correct"), Retention(),
                         lambda s, m=mutant: retention_successors(s, m), retention_invariant)
        assert result["status"] == ("counterexample" if mutant else "safe_in_finite_model"), result
        results.append(result)
    for mutant in (False, True):
        result = explore("activation/" + ("promote_volatile" if mutant else "correct"), Activation(),
                         lambda s, m=mutant: activation_successors(s, m), activation_invariant)
        assert result["status"] == ("counterexample" if mutant else "safe_in_finite_model"), result
        results.append(result)
    report = {
        "scope": "Finite abstract safety exploration, not runtime implementation validation",
        "bounds": {"agents": 2, "insertions_per_agent": 1, "provider_upgrades": 1,
                   "grant_revocations": 1, "cancellations_per_agent": 1,
                   "retention_objects": 1, "checkpoints": 1, "activation_crashes": 2},
        "not_checked": ["unbounded liveness/fairness", "C memory ordering", "database/fsync semantics",
                        "external effects and billing", "full language semantics", "malicious native code"],
        "results": results,
    }
    destination = Path(__file__).with_name("results.json")
    destination.write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
