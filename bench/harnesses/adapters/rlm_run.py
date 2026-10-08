"""Run one benchmark task with RLM (alexzhang13/rlm) and write its self-report.

usage: rlm_run.py REPO PROMPT_FILE OUT_JSON

The Anthropic backend has no base_url parameter; the Anthropic SDK reads
ANTHROPIC_BASE_URL (set by run.py to the per-run `sting proxy`). The REPL runs
generated code in a temp directory, so the context names the absolute repo path.
"""

import json
import os
import sys
import time

from rlm import RLM
from rlm.logger import RLMLogger


def main():
    repo, prompt_file, out = sys.argv[1:4]
    with open(prompt_file, encoding="utf-8") as f:
        task = f.read()
    context = (
        f"Repository root: {repo}\n"
        "The REPL's working directory is a temporary directory: use absolute paths. "
        "open(), os and subprocess are available in the REPL.\n\n" + task
    )
    rlm = RLM(
        backend="anthropic",
        backend_kwargs={
            "api_key": os.environ["ANTHROPIC_API_KEY"],
            "model_name": os.environ["BENCH_MODEL"],
            "max_tokens": 8192,
        },
        environment="local",
        max_iterations=30,
        max_timeout=float(os.environ.get("BENCH_RLM_MAX_TIMEOUT", "880")),
        logger=RLMLogger(log_dir=os.path.dirname(os.path.abspath(out))),
    )
    started = time.time()
    try:
        result = rlm.completion(context, root_prompt=task)
    except Exception as e:  # RLM's limit errors carry no usage; run.py relies on the proxy then
        with open(out, "w", encoding="utf-8") as f:
            json.dump({"ok": False, "error": repr(e)[:2000], "elapsed_s": time.time() - started}, f)
        return 2
    with open(out, "w", encoding="utf-8") as f:
        json.dump({
            "ok": True,
            "response": (result.response or "")[:4000],
            "usage": result.usage_summary.to_dict(),
            "execution_time": result.execution_time,
        }, f)
    return 0


if __name__ == "__main__":
    sys.exit(main())
