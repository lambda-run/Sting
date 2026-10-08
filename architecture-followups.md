# Architecture follow-ups

Design notes from an architecture review (2026-10). Each item changes runtime structure, so it gets its own spec change and PRs on `go` and `c`.

## 1. The shell and the judge as actors

Today only the UI and agents are actors. The PTY shell is a struct the UI calls directly (`sh.Run`, `sh.Interrupt`, `Output()`/`Done()` channels), and the judge runs inside the agent's goroutine. So the guarantees in `spec/protocol.md` §2 (control lane, incarnation fencing, bounded restarts, `unknown` outcomes) don't apply to them.

Proposal:
- `shell` actor owning the PTY. In: `shell.run{cmd}`, `control{cancel}`, `resize`, `pty.input`. Out: `pty.output`, `shell.start`, `shell.done{status,cwd}` and `session.state` deltas. The host's job queue becomes "send run, wait for done"; Ctrl-C uses the control lane, so it gets through even when the mailbox is full.
- `judge` actor per session. In: `judge.request{rubric,task,evidence,files}`. Out: `verdict` or `error`. The agent sends a request and waits for the reply under its run's op. A judge crash or timeout becomes a `stale`/`unknown` reply (verdict = fail), never a hung agent.

## 2. The agent without `agent.mu`

`agent.mu` guards state shared between `Receive` (the actor goroutine) and the task goroutine (`loop`/`drive`): `cur`, `last`, `pending`, `ws`, `paused`. To remove the lock, the task goroutine sends to itself (`task.finished{op,status}`, `task.workspace{ws}`) instead of writing that state. `Receive` would then own all of it, and the task would get read-only snapshots (pending asks via a channel it drains at its gate). This is the same message discipline as item 1, so do both together.

## 3. A `host` package

`ui/host.go` (on `go`) now holds the session-host logic, but it is still made of methods on the terminal `app`. Once the shell is an actor (item 1), the host only needs the actor system. Split it into its own `host` package with the terminal as one subscriber, and run `sting serve` without `ui` at all.

## 4. Shared behaviour tests across Go and C

The vectors cover classification, the wire format, the Bash AST and config. They don't cover agents, judge, sandbox, proxy or the host. Proposal: `spec/vectors/behaviour/*.jsonl`. Each file is a scripted fake-model transcript (the model's turns and tool calls) plus the input envelopes, and lists the expected output envelopes (kinds, states, the `changes` entries and the verdict) with ids and times normalised. Both implementations run them through their existing fake-Anthropic test harness (`agent_test.go`, `tests/test_agent.c`). Start with the agent cases both suites already cover: judged done, invalid args, five failed verdicts, cancel mid-tool, unsupported kind.
