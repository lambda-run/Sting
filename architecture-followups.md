# Architecture follow-ups

Design notes from an architecture review (2026-10), with what came of each once it was designed in detail.

## 1. The shell and the judge as actors — not doing

- **Shell.** The data plane can't go through the bus: a subscriber that falls behind is closed (`actor/pubsub.go` `Subscribe`), while the PTY output channel blocks the reader instead (`shell.readOutput`), which is the backpressure a `cat bigfile` needs. The control side gains nothing either. `Interrupt`, `Resize` and `Write` are direct calls from the host goroutine and never wait behind a mailbox, so Ctrl-C already always gets through.
- **Judge.** Judging is not one request and one reply. The verifier picks specification checks, the agent's workspace runs them in throwaway sandboxes on the pre- and post-change trees, and only then does the rubric call happen (`agent/verdict.go`, `agent/checks.go`). As an actor, the judge would have to call back into the agent mid-judging. It is already isolated where that matters: fresh model calls that see only the evidence they're given (`spec/protocol.md` §10).

## 2. The agent without `agent.mu` — not doing

Having the task goroutine send `task.finished` / `task.workspace` to its own actor puts those messages in the bounded mailbox. A full mailbox would drop the "finished" message and leave the agent `busy` forever. The lock guards a handful of fields, is held only briefly and is never nested. It is the simpler and safer design.

## 3. A `host` package — done

The session host is package `host` on `go`: the shell and its job queue, agents, hooks and meta-commands, remote members and `session.state`. `ui` drives it through the `host.Terminal` interface (passthrough, PTY output, rendering, prompt redraws, help, editor text), and `sting serve` runs `host.Run` without `ui`. The C port matches: `src/host.c` is the host, `src/ui.c` fills in `host_terminal` (`src/host.h`), and `sting serve` calls `host_run`.

The owner terminal draws routed input synchronously before dispatch, then ignores its own queued route copy. PTY output still uses the direct, backpressured data path; other terminals receive route and output envelopes in publication order. The owner reads the shell's current cwd for the line, rather than a potentially pending `session.state`, so the member label stays correct after `cd`. Go and C use the same rule, checked by the shared PTY-driven multiplayer test.

## 4. Shared behaviour tests across Go and C — done

`spec/vectors/behaviour/agent.jsonl` holds scripted fake-model tasks, each with its expected final state, tool results, verdicts and files on disk. Go (`agent/vectors_test.go`) and C (`test_behaviour_vectors`) replay it. Add a vector with every change to agent behaviour. Not covered yet: cancel mid-tool, pause/resume, sandboxed diff/apply, the proxy and the host.
