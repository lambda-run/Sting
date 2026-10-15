package ui

import (
	"strconv"

	"github.com/lambda-run/Sting/host"
)

func itoa(n int) string { return strconv.Itoa(n) }

func parseMeta(text string) (string, []string, bool) { return host.ParseMeta(text) }

const helpText = `Sting: valid bash runs in your shell; anything else goes to the agent.
  $ cmd         force shell          Alt-Enter   force the agent
  Ctrl-C        clear line / cancel the agent / interrupt the command
  Ctrl-D        quit (empty line)    Ctrl-R      search history
/help                       this help
/quit                       end the session
/agents                     list agents and their states
/spawn N task…              start N agents on one task, each in its own RAM sandbox
/stop [agent]               cancel an agent's running task (sandbox kept)
/diff [agent]               list an agent's sandbox changes
/apply [agent] [paths…]     write sandbox changes to disk
/judge [agent]              judge the agent's last task now
/model provider/model       set the model for new tasks
/login [PROVIDER] [--headless]  interactive provider login (claude/codex aliases kept)
/logout PROVIDER [--all|--account ID]  remove a login
/providers | /accounts      list authentication providers or accounts
/usage | /check [PROVIDER]   upstream usage or credential check
/env                        environment, pool, store residency and memory
/commit AGENT [NAME]        the agent's root changes become a new environment
/hook push SLOT action      push builtin:… shell:… or llm:… onto F1-F10 / alt-N / an event
/hook pop SLOT | /hook list
Hotkeys: F1-F10 and Alt-1..Alt-0 fire the top action of their slot.`
