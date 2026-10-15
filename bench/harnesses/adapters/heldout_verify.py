"""Post-exit verifier uploaded only after the agent has stopped; no Harbor dependency."""

import base64
import hashlib
import json
import os
from pathlib import Path
import stat
import sys


def verify(expected_path, logs_path, outcome):
    expected = json.loads(Path(expected_path).read_text())
    logs = Path(logs_path)
    state = json.loads((logs / "run.json").read_text())
    if state["status"] == "running":
        raise AssertionError("Independent verifier must run after process completion")
    try:
        os.kill(state["native_pid"], 0)
    except ProcessLookupError:
        pass
    else:
        raise AssertionError("Native Sting process is still alive during grading")
    artifact = Path(expected["artifact_path"])
    content = artifact.read_bytes()
    assert content == base64.b64decode(expected["artifact_base64"]), "outside-project bytes differ"
    assert hashlib.sha256(content).hexdigest() == expected["artifact_sha256"]
    assert not artifact.is_relative_to(Path(state["pins"]["project_dir"])), "artifact unexpectedly inside project"
    assert stat.S_IMODE(artifact.stat().st_mode) == 0o600, "artifact is not private"
    marker = (expected["artifact_sha256"] + "\n").encode()
    assert state["pins"]["canonical_env"] == expected["canonical_env"], "canonical HOME/TMPDIR/XDG environment changed"
    home = Path(expected["canonical_env"]["HOME"])
    assert state["pins"]["home"] == str(home), "HOME was redirected"
    assert state["pins"]["tmpdir"] == expected["canonical_env"]["TMPDIR"], "TMPDIR was redirected"
    assert (home / "retained-home.txt").read_bytes() == marker, "HOME state was lost"
    assert Path(expected["tmp_marker"]).read_bytes() == marker, "outside-project tmp state was lost"
    config_home = Path(expected["canonical_env"]["XDG_CONFIG_HOME"])
    assert (config_home / "sting-heldout-marker.txt").read_bytes() == marker, "canonical XDG state was lost"
    assert (config_home / "sting-heldout" / "baseline.txt").read_text() == expected["baseline"], "existing canonical HOME fixture changed"
    assert Path("/app/baseline.txt").read_text() == expected["baseline"], "project baseline changed"
    trace = json.loads((logs / "trajectory.json").read_text())
    expected_command = expected["tool_steps"][0]["arguments"]["cmd"]
    calls = [(step, call) for step in trace["steps"] for call in step.get("tool_calls", [])
             if call["function_name"] == "bash" and call["arguments"].get("cmd") == expected_command]
    assert len(calls) == 1, "full real bash arguments missing or duplicated"
    step, call = calls[0]
    results = step.get("observation", {}).get("results", [])
    assert any(result.get("source_call_id") == call["tool_call_id"] and expected["tool_stdout"] in result["content"]
               for result in results), "full artifact-producing tool result was clipped or lost"
    assert len(expected_command) > 200 and len(expected["tool_stdout"]) > 200
    native_state = trace.get("extra", {}).get("final_state")
    if outcome == "success":
        assert state["status"] == "exited" and state["return_code"] == 0, state
        assert native_state == "done", f"expected native done state, got {native_state}"
    elif outcome == "failure":
        assert state["status"] == "exited" and state["return_code"] != 0, state
        assert native_state == "failed", f"expected native failed state, got {native_state}"
        assert any(step["source"] == "system" and "error" in step["message"].lower() for step in trace["steps"]), "failure evidence missing"
    elif outcome == "cancel":
        assert state["status"] == "cancelled" and state["cancellation_requested"], state
        assert native_state == "cancelled", f"expected native cancelled state, got {native_state}"
        assert trace.get("extra", {}).get("cancellation_requested"), "native cancellation request missing"
        assert any(step.get("extra", {}).get("partial") for step in trace["steps"]), "interrupted response was not retained as partial"
    else:
        raise AssertionError(f"Unknown fixture outcome {outcome}")
    return {"passed": True, "outcome": outcome, "artifact_sha256": expected["artifact_sha256"],
            "artifact_bytes": len(content), "native_state": native_state,
            "retained": [str(artifact), str(home / "retained-home.txt"), expected["tmp_marker"]],
            "scope": "Unpaid scripted-provider real-tool integration only; no model quality or paid billing claim"}


def main():
    os.umask(0o077)
    output = Path("/logs/verifier")
    output.mkdir(parents=True, exist_ok=True)
    try:
        result = verify(*sys.argv[1:4])
    except Exception as exc:
        result = {"passed": False, "error": f"{type(exc).__name__}: {exc}"}
    (output / "reward.txt").write_text("1\n" if result["passed"] else "0\n")
    (output / "heldout-result.json").write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps(result))
    return 0 if result["passed"] else 1


if __name__ == "__main__":
    sys.exit(main())
