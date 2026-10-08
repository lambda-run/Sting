# Project Vision: “Sting”

- Agent harness named “Sting” (Lord of the Rings sword, kills slop instead of Orcs)
- Core design principles: elegance, simplicity, low resource footprint
- Target: a sexy, trustworthy harness deployable on any box or VM

# Architecture Decisions

- Primary language: Go (open-source friendly, fast compile, easier than Rust)
- C as a secondary target: auto-generated from Go for feature parity and benchmarking OR just implement the best one/both at the same time in diff worktrees/branches
- macOS-first: leverage Metal/Swift libraries (TMC’s MetalX) for native rendering/(i don't have mac so can do linux for now until i set up my macos vm on another desktop OR will buy a M5 later)
- No libghosty or external terminal dependency; render Metal directly/for linux look at current plan and think of how to render the fastest too similar to for mac
- Keep RSS under 2 MB (C implementation already hitting ~1 MB in benchmarks) (again remember one branch/worktree one for C and one for golang)
- OverlayFS for ephemeral agent sandboxing: agents run in RAM, dump to disk if needed
  - ZFS-in-RAM + OverlayFS setup, similar to how ram can be a folder (/dev/shm etc) and how puppy linux etc, look it up
- No Hermes/Pydantic-style dependency hell
- No inline if err statements

# Key Feature: Inverted Terminal

- Default assumption: all input is text to an LLM
- Exception: if input is valid Bash, execute it directly, no LLM needed, based on formula: if(valid_bash(cmd)) { run(cmd) return}
llm(cmd)
- Eliminates the current friction of switching between terminal, SSH, and Codex/Claude
- Could be compiled to Wasm and run as a browser terminal or implemented as a custom shell

# Modules and Design Patterns

- Consolidated types/structs file for all messages: makes debugging trivial (just read the type file)
- Hook system with hotkeys (~10-stack) baked into the UI
- Actor message system for orchestration with straight-pipe rendering
- Multiplayer support: agents and humans in the same session

# Proxy, Tokens, and Benchmarking

- Proxy layer to route Claude/Codex tokens through the harness, similar to how oh-my-pi support it, clone it as reference here, etc
- Token burn rate is a real problem: hitting ~1-2 billion tokens/hour in prior experiments so we maximize this
- Goal: demonstrate hyperparallelization, run a trillion tokens in one day on legit projects with tests
- Classifier to evaluate agent decision quality and information flowing into agents, need to use typed semantic constrained prompts as judge, similar to secemp9/rubrify and other papers on arxiv
- Benchmark against other harnesses (Hermes, RLM, NAC) on speed and token efficiency

- Harness is built around understanding that agents and models are inherently lazy and reward hacking, the goal is to maximize agents and token usage and constrain and self debug and self reinfenforce everything so it can be self injected and self controlled into full completeness, no lazyness or placeholders
