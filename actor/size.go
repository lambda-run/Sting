package actor

import "github.com/lambda-run/Sting/types"

// envelopeOverhead approximates the encoded envelope fields around the body:
// {"id":24 hex,"op":..,"cause":..,"from":{..},"to":{..},"time":19 digits,
// "kind":..,"body":}.
const envelopeOverhead = 128

// b64 is the standard padded base64 length of n bytes.
func b64(n int) int { return (n + 2) / 3 * 4 }

// Size estimates env's encoded size from field lengths alone (no JSON
// encoding): fixed overhead plus every variable-length string, byte slice
// and raw JSON in the body. Escaping is ignored, so it can undercount
// control characters; it never allocates.
func Size(env types.Envelope) int {
	n := envelopeOverhead + len(env.Op) + len(env.Cause) + len(env.From.Actor) + len(env.To.Actor) + len(env.Principal) + len(env.Kind)
	return n + bodySize(env.Body)
}

func bodySize(b types.Body) int {
	const field = 16 // a key, quotes and punctuation
	switch v := b.(type) {
	case nil:
		return 4
	case types.PTYOutput:
		return field + b64(len(v.Data))
	case types.PTYInput:
		return field + b64(len(v.Data))
	case types.Delta:
		return 2*field + len(v.Channel) + len(v.Text)
	case types.Input:
		return 2*field + len(v.Text) + len(v.Force)
	case types.Routed:
		n := 5*field + len(v.Text) + len(v.Route) + len(v.Reason) + len(v.Detail)
		for _, c := range v.Commands {
			n += len(c) + 3
		}
		return n
	case types.ShellRun:
		return field + len(v.Cmd)
	case types.ShellStart:
		return field + len(v.Cmd)
	case types.ShellDone:
		return 2*field + len(v.Cwd) + 11
	case types.Ask:
		return 3*field + len(v.Text) + len(v.Agent) + len(v.Model)
	case types.Spawn:
		return 3*field + len(v.Task) + len(v.Model) + 11
	case types.AgentState:
		return 3*field + len(v.Agent) + len(v.State) + len(v.Detail)
	case types.ToolCall:
		return 3*field + len(v.CallID) + len(v.Name) + len(v.Args)
	case types.ToolResult:
		return 5*field + len(v.CallID) + len(v.Name) + len(v.Status) + len(v.Output)
	case types.Done:
		return 8*field + len(v.Model) + len(v.Stop) + 4*20
	case types.OpUpdate:
		return 2*field + len(v.State) + len(v.Detail)
	case types.TokenRate:
		return 6*field + 6*20
	case types.JudgeRequest:
		n := 4*field + len(v.Rubric.Name) + len(v.Task) + len(v.Evidence)
		for _, c := range v.Rubric.Criteria {
			n += 4*field + len(c.ID) + len(c.Requirement) + len(c.Evidence)
		}
		return n
	case types.Verdict:
		n := 4*field + len(v.Rubric) + len(v.Model)
		for _, c := range v.Criteria {
			n += 3*field + len(c.ID) + len(c.Result) + len(c.Evidence)
		}
		return n
	case types.Changes:
		n := 2*field + len(v.Agent)
		for _, c := range v.Entries {
			n += 3*field + len(c.Path) + len(c.Op) + 20
		}
		return n
	case types.Apply:
		n := 3*field + len(v.Agent) + len(v.Dest)
		for _, p := range v.Paths {
			n += len(p) + 3
		}
		return n
	case types.Applied:
		return 3*field + len(v.Agent) + len(v.Dest) + 20
	case types.DiffRequest:
		return field + len(v.Agent)
	case types.Hello:
		return 4*field + len(v.Principal) + len(v.Client) + len(v.Version) + len(v.Token)
	case types.Welcome:
		n := 3*field + len(v.Session) + len(v.Cwd)
		for _, m := range v.Members {
			n += 2*field + len(m.Principal) + len(m.Client)
		}
		return n
	case types.MemberEvent:
		return 4*field + len(v.Member.Principal) + len(v.Member.Client)
	case types.HookFire:
		return 3*field + len(v.Trigger) + len(v.Action) + 3
	case types.HookStack:
		n := 2*field + 3
		for _, a := range v.Actions {
			n += len(a) + 3
		}
		return n
	case types.Control:
		return 2*field + len(v.Action) + len(v.Target)
	case types.Error:
		return 3*field + len(v.Code) + len(v.Message)
	case types.Resize:
		return 2*field + 10
	}
	return 4 * field
}
