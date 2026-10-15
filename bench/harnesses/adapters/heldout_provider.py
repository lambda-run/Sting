"""Unpaid Anthropic-protocol fixture; emits real Sting tool calls, not agent results.

Runs inside an isolated task runtime. No upstream/model SDK is imported.
Protocol usage is zero because this scripted provider performs no token inference.
"""

import base64
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import sys
import threading
import time


def main():
    os.umask(0o077)
    scenario = json.loads(Path(sys.argv[1]).read_text())
    records = Path(scenario.get("records_directory", "/tmp/sting-fixture-records"))
    records.mkdir(parents=True, exist_ok=True, mode=0o700)
    lock = threading.Lock()
    sequence = 0
    tool_steps = scenario["tool_steps"]

    def artifact_ok():
        expected = base64.b64decode(scenario["artifact_base64"])
        if scenario.get("result_tree_store"):
            # Env-mode tools cannot modify the provider's host root. Inspect
            # the real published post-change tree, not a host-side stand-in.
            trees = Path(scenario["result_tree_store"]) / "trees"
            relative = scenario["artifact_path"].lstrip("/")
            for tree in trees.iterdir():
                if len(tree.name) != 64 or not tree.is_dir():
                    continue
                try:
                    if (tree / relative).read_bytes() == expected:
                        (records / "observed-result-tree.json").write_text(json.dumps({
                            "tree": tree.name, "artifact": relative,
                            "sha256": hashlib.sha256(expected).hexdigest(),
                        }) + "\n")
                        return True
                except OSError:
                    continue
            return False
        try:
            return Path(scenario["artifact_path"]).read_bytes() == expected
        except OSError:
            return False

    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, *args):
            pass

        def do_GET(self):
            if self.path != "/health":
                self.send_error(404)
                return
            body = b'{"fixture":"sting-heldout-v1","paid":false}'
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def do_POST(self):
            nonlocal sequence
            request = json.loads(self.rfile.read(int(self.headers.get("Content-Length", "0"))))
            with lock:
                sequence += 1
                number = sequence
            forced = (request.get("tool_choice") or {}).get("name")
            kind = "spec_checks" if forced == "spec_checks" else "judge" if forced else "agent"
            record = {"path": self.path, "kind": kind, "body": request,
                      "fixture_usage": "zero: scripted provider, no model tokenization or billing"}
            (records / f"{number:04d}-{kind}.json").write_text(json.dumps(record, indent=2) + "\n")
            agent_turn = sum(message.get("role") == "assistant" for message in request.get("messages", []))
            if (self.path != "/v1/messages" or request.get("model") != scenario["model"]
                    or number > scenario["max_requests"]):
                self.failure("Fixture request pin or request-budget mismatch")
                return
            if kind == "agent" and agent_turn >= len(tool_steps) and scenario["outcome"] == "failure":
                self.failure("Intentional held-out provider failure after the real filesystem tool completed")
                return
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Connection", "close")
            self.end_headers()
            self.close_connection = True
            try:
                self.event("message_start", {
                    "type": "message_start", "message": {
                        "id": f"fixture-{number}", "type": "message", "role": "assistant",
                        "model": scenario["model"], "content": [],
                        "usage": {"input_tokens": 0, "output_tokens": 0},
                    },
                })
                if kind == "agent" and agent_turn >= len(tool_steps) and scenario["outcome"] == "cancel":
                    self.event("content_block_start", {"type": "content_block_start", "index": 0,
                               "content_block": {"type": "text", "text": ""}})
                    self.event("content_block_delta", {"type": "content_block_delta", "index": 0,
                               "delta": {"type": "text_delta", "text": "Filesystem write completed; interrupted fixture turn remains partial.\n"}})
                    (records / "ready-to-cancel").write_text("partial response flushed\n")
                    for _ in range(120):
                        time.sleep(1)
                        self.wfile.write(b": fixture awaiting cancellation\n\n")
                        self.wfile.flush()
                    return
                if kind == "spec_checks":
                    check = "import hashlib,pathlib; assert hashlib.sha256(pathlib.Path(" + repr(scenario["artifact_path"]) + ").read_bytes()).hexdigest()==" + repr(scenario["artifact_sha256"])
                    import shlex
                    arguments = {"checks": [{
                        "id": "outside-project-exact-bytes", "requirement": "Exact bytes outside /app",
                        "command": scenario.get("check_command", "python3 -c " + shlex.quote(check)), "derivation": "task",
                        "expect_exit": 0, "expect_stdout": None,
                    }]}
                    tool = "spec_checks"
                elif kind == "judge":
                    properties = next(tool["input_schema"]["properties"] for tool in request["tools"] if tool["name"] == forced)
                    passed = artifact_ok()
                    location = "published sandbox result tree" if scenario.get("result_tree_store") else "outside-project artifact"
                    evidence = "Scripted fixture judge inspected the actual " + location + ": " + ("exact bytes match" if passed else "missing or mismatched")
                    arguments = {key: {"evidence": evidence, "result": "pass" if passed else "fail"} for key in properties}
                    tool = forced
                elif agent_turn < len(tool_steps):
                    step = tool_steps[agent_turn]
                    tool, arguments = step["name"], step["arguments"]
                else:
                    tool, arguments = "done", {"summary": "Created the exact-byte outside-project artifact and retained HOME/tmp markers.",
                                              "evidence": "Real tool observations and the published result tree were recorded; independent grading happens after exit."}
                self.event("content_block_start", {"type": "content_block_start", "index": 0,
                           "content_block": {"type": "tool_use", "id": f"fixture-call-{number}", "name": tool, "input": {}}})
                self.event("content_block_delta", {"type": "content_block_delta", "index": 0,
                           "delta": {"type": "input_json_delta", "partial_json": json.dumps(arguments)}})
                self.event("content_block_stop", {"type": "content_block_stop", "index": 0})
                self.event("message_delta", {"type": "message_delta", "delta": {"stop_reason": "tool_use"}, "usage": {"output_tokens": 0}})
                self.event("message_stop", {"type": "message_stop"})
            except (BrokenPipeError, ConnectionResetError):
                pass

        def failure(self, message):
            body = json.dumps({"type": "error", "error": {"type": "invalid_request_error", "message": message}}).encode()
            self.send_response(400)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def event(self, name, value):
            self.wfile.write(f"event: {name}\ndata: {json.dumps(value)}\n\n".encode())
            self.wfile.flush()

    ThreadingHTTPServer(("127.0.0.1", 8765), Handler).serve_forever()


if __name__ == "__main__":
    main()
