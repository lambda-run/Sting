package host

import (
	"testing"
	"time"

	"github.com/lambda-run/Sting/actor"
	"github.com/lambda-run/Sting/config"
	"github.com/lambda-run/Sting/sandbox/rt"
	"github.com/lambda-run/Sting/types"
)

// The /commit errors checked before any work, in the order of spec/env.md
// section 9, with names quoted as TOML basic strings.
func TestCommitErrors(t *testing.T) {
	sys := actor.NewSystem()
	defer sys.Close()
	bus, cancel := sys.Subscribe(64, nil)
	defer cancel()
	h := &Host{sys: sys, agents: []string{"main"}, self: types.Address{Actor: "session"}}
	conf := config.Default()
	conf.Sandbox.Root = "host"
	hostRT := rt.New(conf, rt.Options{})
	defer hostRT.Close()
	cases := []struct {
		rt   *rt.Runtime
		args []string
		code string
		msg  string
	}{
		{nil, nil, "usage", "/commit AGENT [NAME]"},
		{nil, []string{"a", "b", "c"}, "usage", "/commit AGENT [NAME]"},
		{nil, []string{"n\"o\tx"}, "commit", `/commit: no agent "n\"o\tx"`},
		{nil, []string{"main"}, "commit", "/commit: sandboxes are disabled (sandbox.enabled = false)"},
		{hostRT, []string{"main"}, "commit", `/commit: main does not run in an environment (sandbox.root = "host")`},
	}
	for _, c := range cases {
		h.rt = c.rt
		op := types.NewID()
		h.commit(c.args, "human:t", op)
		select {
		case env := <-bus:
			e, ok := env.Body.(types.Error)
			if !ok || env.Op != op || e.Code != c.code || e.Message != c.msg {
				t.Errorf("%q: got %+v", c.args, env.Body)
			}
		case <-time.After(5 * time.Second):
			t.Fatalf("%q: no answer", c.args)
		}
	}
}
