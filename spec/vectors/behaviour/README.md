# Behaviour vectors

`agent.jsonl`: one agent task per line, replayed by both implementations against their fake-model harness (Go `agent/vectors_test.go`, C `tests/test_agent.c`), with the agent running without a sandbox so its effects land in the project directory.

- `files`: the project directory before the task (path → content).
- `task`: the text of the `ask`.
- `script`: what the fake model answers, in call order: `{"tool": name, "args": {...}}` is an agent turn with that single tool call; `{"verdict": "pass"|"fail"}` is a judge answer giving that result for every default-rubric criterion. Verifier (specification-check) calls get no checks.
- `expect`:
  - `state`: the final `agent.state`.
  - `detail`: a substring of its detail (optional).
  - `tools`: every `llm.tool_result` as `[name, status]`, in order.
  - `verdicts`: every `judge.verdict`'s `pass`, in order.
  - `files`: project files and their contents after the task.
  - `absent`: project paths that must not exist.
