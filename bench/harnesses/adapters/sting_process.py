"""Container-side process supervision for the Harbor Sting adapter (stdlib only)."""

import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import time


def save(path, value):
    temporary = path.with_suffix(".tmp")
    with temporary.open("w", encoding="utf-8") as stream:
        json.dump(value, stream, indent=2, ensure_ascii=False)
        stream.write("\n")
        stream.flush()
        os.fsync(stream.fileno())
    temporary.replace(path)


def main():
    os.umask(0o077)
    if sys.argv[1] == "cancel":
        Path(sys.argv[2]).with_suffix(".cancel").touch(mode=0o600, exist_ok=True)
        return 0

    config = json.loads(Path(sys.argv[1]).read_text())
    logs = Path(config["logs_dir"])
    state_path = logs / "run.json"
    cancel_path = state_path.with_suffix(".cancel")
    requested = []
    signal.signal(signal.SIGTERM, lambda signum, frame: requested.append(signum))
    signal.signal(signal.SIGINT, lambda signum, frame: requested.append(signum))
    state = {
        "status": "running",
        "supervisor_pid": os.getpid(),
        "started_unix": time.time(),
        "pins": config,
        "cancellation_requested": False,
        "accounting": {
            "source": "native ATIF; provider usage can be absent on interrupted calls",
            "cost_usd": None,
            "total_token_limit": None,
            "dollar_limit": None,
            "limitations": [
                "The configured agent-call output limit and process wall time are enforced; judge/verifier token caps remain native pinned-binary policy.",
                "Native steps may omit judge/verifier conversations; inspect trajectory notes.",
                "No provider prices or costs are fabricated from token counts.",
            ],
        },
        "filesystem": "Canonical Harbor environment, modified in place; no apply/copy-back.",
    }
    save(state_path, state)
    clean_env = {
        "PATH": os.environ.get("PATH", "/usr/local/bin:/usr/bin:/bin"),
        **config["canonical_env"],
        "LANG": "C.UTF-8",
        "TERM": "dumb",
        config["credential_env"]: os.environ["STING_HARBOR_API_KEY"],
    }
    process = None
    reason = None
    try:
        if requested or cancel_path.exists():
            state["status"] = "cancelled"
            state["return_code"] = None
            return 0
        with (logs / "stdout.txt").open("wb") as stdout, (logs / "stderr.txt").open("wb") as stderr:
            process = subprocess.Popen(
                config["argv"], cwd=config["project_dir"], env=clean_env,
                stdin=subprocess.DEVNULL, stdout=stdout, stderr=stderr,
                start_new_session=True,
            )
            state["native_pid"] = process.pid
            save(state_path, state)
            deadline = time.monotonic() + config["wall_time_sec"]
            while process.poll() is None:
                if requested or cancel_path.exists() or time.monotonic() >= deadline:
                    reason = "cancelled" if requested or cancel_path.exists() else "timeout"
                    state["cancellation_requested"] = bool(requested) or cancel_path.exists()
                    state["stop_reason"] = reason
                    state["signal_sent"] = "SIGTERM"
                    save(state_path, state)
                    process.send_signal(signal.SIGTERM)
                    try:
                        process.wait(timeout=config["cancel_grace_sec"])
                    except subprocess.TimeoutExpired:
                        state["signal_sent"] = "SIGKILL"
                        os.killpg(process.pid, signal.SIGKILL)
                        process.wait()
                    break
                time.sleep(0.05)
            state["return_code"] = process.wait()
            state["status"] = reason or "exited"
    except Exception as exc:
        state["status"] = "supervisor_error"
        state["error"] = f"{type(exc).__name__}: {exc}"
        if process is not None and process.poll() is None:
            os.killpg(process.pid, signal.SIGKILL)
            state["return_code"] = process.wait()
    finally:
        # Do not let an abandoned tool continue modifying the graded filesystem.
        if process is not None:
            try:
                os.killpg(process.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
        state["finished_unix"] = time.time()
        state["elapsed_sec"] = state["finished_unix"] - state["started_unix"]
        state["trajectory_present"] = (logs / "trajectory.json").is_file()
        state["cancellation_requested"] = bool(requested) or cancel_path.exists()
        save(state_path, state)
    return 0


if __name__ == "__main__":
    sys.exit(main())
