"""Parent-run real Harbor smoke: success, provider failure, and mid-stream cancellation.

This intentionally builds/starts canonical Docker task containers and runs real
Sting. Containers are stopped, never removed; every outcome is independently
graded in the same retained filesystem after Sting exits. No paid calls occur.
"""

import argparse
import asyncio
import hashlib
from importlib.metadata import version
import json
import os
from pathlib import Path
import shlex
import tomllib

from harbor.environments.docker.docker import DockerEnvironment
from harbor.models.agent.context import AgentContext
from harbor.models.task.config import TaskConfig
from harbor.models.trial.paths import TrialPaths
from harbor.utils.trajectory_validator import TrajectoryValidator

from .heldout_prepare import MODEL, prepare
from .sting_harbor import StingAgent


async def run_case(root, image, binary, digest, helper_pins, outcome):
    task = prepare(root / "tasks", image, outcome)
    paths = TrialPaths(trial_dir=root / "runs" / task.name)
    paths.mkdir()
    config = TaskConfig.model_validate(tomllib.loads((task / "task.toml").read_text()))
    mounts = [
        {"type": "bind", "source": str(local), "target": remote}
        for local, remote in (
            (paths.agent_dir, "/logs/agent"), (paths.verifier_dir, "/logs/verifier"),
            (paths.artifacts_dir, "/logs/artifacts"),
        )
    ]
    environment = DockerEnvironment(
        environment_dir=task / "environment", environment_name=task.name,
        session_id=task.name, trial_paths=paths, task_env_config=config.environment,
        keep_containers=True, mounts=mounts,
    )
    agent = StingAgent(
        logs_dir=paths.agent_dir, model_name="anthropic/" + MODEL,
        binary_path=str(binary), binary_sha256=digest,
        **helper_pins,
        provider_base_url="http://127.0.0.1:8765", project_dir="/app",
        max_tokens=1024, wall_time_sec=60, bash_timeout_sec=15,
        judge_max_failures=2, cancel_grace_sec=15,
    )
    context = AgentContext()
    result = {
        "outcome": outcome, "task": str(task), "trial_dir": str(paths.trial_dir),
        "compose_project": task.name,
        "retention": "Stopped Docker main container retained with full rootfs; no --apply",
        "find_container_command": f"docker ps -aq --filter label=com.docker.compose.project={task.name} --filter label=com.docker.compose.service=main",
        "binary_sha256": digest, "image": image,
        "helper_sha256": helper_pins["helper_sha256"],
        "helper_provenance_sha256": helper_pins["helper_provenance_sha256"],
        "harbor_version": version("harbor"), "passed": False,
    }
    started = False
    execution = None
    try:
        await environment.start(force_build=False)
        started = True
        for attempt in range(40):
            health = await environment.exec(command="python3 -c 'import urllib.request; urllib.request.urlopen(\"http://127.0.0.1:8765/health\",timeout=1).read()'", timeout_sec=3)
            if health.return_code == 0:
                break
            await asyncio.sleep(0.25)
        else:
            raise RuntimeError("Container-local unpaid provider did not become ready")
        await agent.setup(environment)
        result["native_addon"] = agent.native_package
        execution = asyncio.create_task(agent.run((task / "instruction.md").read_text(), environment, context))
        try:
            if outcome == "cancel":
                for attempt in range(120):
                    marker = await environment.exec(command="test -f /tmp/sting-fixture-records/ready-to-cancel", timeout_sec=3)
                    if marker.return_code == 0:
                        execution.cancel()
                        break
                    if execution.done():
                        raise RuntimeError("Agent exited before the mid-stream cancellation point")
                    await asyncio.sleep(0.25)
                else:
                    raise RuntimeError("Fixture never reached the mid-stream cancellation point")
            await execution
            result["agent_outcome"] = "returned"
        except asyncio.CancelledError:
            result["agent_outcome"] = "cancelled"
        except Exception as exc:
            result["agent_outcome"] = "raised"
            result["agent_error"] = f"{type(exc).__name__}: {exc}"
        finally:
            if execution is not None and not execution.done():
                execution.cancel()
                try:
                    await execution
                except asyncio.CancelledError:
                    pass
                except Exception as exc:
                    result["shutdown_error"] = f"{type(exc).__name__}: {exc}"
        # The verifier and its expectation are withheld until the native process exits.
        await agent.checked_exec(environment, "mkdir -p /tests /logs/verifier", timeout_sec=10)
        await environment.upload_file(task / "tests" / "verify.py", "/tests/verify.py")
        await environment.upload_file(task / "expected.json", "/tests/expected.json")
        graded = await environment.exec(command=shlex.join([
            "python3", "/tests/verify.py", "/tests/expected.json", "/logs/agent", outcome,
        ]), timeout_sec=30)
        result["verifier_return_code"] = graded.return_code
        result["verifier_stdout"] = graded.stdout
        result["verifier_stderr"] = graded.stderr
        await environment.prepare_logs_for_host()
        result["verifier"] = json.loads((paths.verifier_dir / "heldout-result.json").read_text())
        await environment.download_dir("/tmp/sting-fixture-records", paths.agent_dir / "provider")
        trace = paths.agent_dir / "trajectory.json"
        validator = TrajectoryValidator()
        valid = validator.validate(str(trace))
        result["official_atif_valid"] = valid
        result["official_atif_errors"] = validator.get_errors()
        expected_agent_outcome = {"success": "returned", "failure": "raised", "cancel": "cancelled"}[outcome]
        result["passed"] = graded.return_code == 0 and valid and result["agent_outcome"] == expected_agent_outcome
    except Exception as exc:
        result["error"] = f"{type(exc).__name__}: {exc}"
    finally:
        result["agent_context"] = context.model_dump()
        if started:
            await environment.stop(delete=False)
        for directory in (paths.agent_dir, paths.verifier_dir, paths.artifacts_dir):
            directory.chmod(0o700)
        (paths.trial_dir / "smoke-result.json").write_text(json.dumps(result, indent=2) + "\n")
    return result


async def run(args):
    if version("harbor") != "0.24.0":
        raise RuntimeError("Use the pinned official harbor==0.24.0 isolated environment")
    binary = args.binary.resolve(strict=True)
    with binary.open("rb") as stream:
        digest = hashlib.file_digest(stream, "sha256").hexdigest()
    if digest != args.binary_sha256:
        raise ValueError(f"Pinned binary digest mismatch: observed {digest}")
    helper_pins = {
        "helper_path": str(args.helper.resolve(strict=True)),
        "helper_sha256": args.helper_sha256,
        "helper_provenance_path": str(args.helper_provenance.resolve(strict=True)),
        "helper_provenance_sha256": args.helper_provenance_sha256,
    }
    root = args.root.resolve()
    root.mkdir(parents=True, exist_ok=True, mode=0o700)
    results = []
    # Serial on purpose: one canonical environment and native process at a time.
    for outcome in ("success", "failure", "cancel"):
        result = await run_case(root, args.image, binary, digest, helper_pins, outcome)
        results.append(result)
        print(json.dumps(result), flush=True)
    (root / "results.json").write_text(json.dumps(results, indent=2) + "\n")
    return 0 if all(result["passed"] for result in results) else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--binary-sha256", required=True)
    parser.add_argument("--helper", type=Path, required=True)
    parser.add_argument("--helper-sha256", required=True)
    parser.add_argument("--helper-provenance", type=Path, required=True)
    parser.add_argument("--helper-provenance-sha256", required=True)
    parser.add_argument("--image", required=True, help="Python 3.14 Linux image@sha256:digest, including bash")
    parser.add_argument("--root", type=Path, default=Path(".bench/harbor/heldout-smoke"))
    args = parser.parse_args()
    os.umask(0o077)
    raise SystemExit(asyncio.run(run(args)))


if __name__ == "__main__":
    main()
