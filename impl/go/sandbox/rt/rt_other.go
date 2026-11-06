//go:build !linux && !darwin

package rt

import (
	"errors"
	"runtime"

	"github.com/lambda-run/Sting/cgroup"
	"github.com/lambda-run/Sting/config"
	"github.com/lambda-run/Sting/env/store"
	"github.com/lambda-run/Sting/sandbox"
	"github.com/lambda-run/Sting/shell"
)

var errUnavailable = errors.New("sandbox: " + runtime.GOOS + " has no Linux user/mount namespaces, overlayfs or cgroup v2; sandboxed tool execution needs the guest backend, which is not implemented yet (run with --no-sandbox to use the host without isolation)")

// Runtime is one template with its env and pool; on this platform it only
// carries the platform's unavailability.
type Runtime struct {
	conf *config.Config
	o    Options
	env  bool
}

// Start is New followed by Begin.
func Start(conf *config.Config, o Options) *Runtime {
	r := New(conf, o)
	r.Begin()
	return r
}

// New returns a runtime that starts when Begin is called.
func New(conf *config.Config, o Options) *Runtime {
	return &Runtime{conf: conf, o: o, env: conf.Sandbox.Root != "host"}
}

// Begin starts nothing: there is no backend.
func (r *Runtime) Begin() {}

// Ready reports the missing backend.
func (r *Runtime) Ready() error { return errUnavailable }

// IsEnv reports whether the configuration asked for env mode.
func (r *Runtime) IsEnv() bool { return r.env }

// Status is the env line for /env: the backend's unavailability.
func (r *Runtime) Status() string { return errUnavailable.Error() }

// Agent reports the missing backend.
func (r *Runtime) Agent(dir string, o sandbox.Options) (*sandbox.Sandbox, *shell.Shell, error) {
	return nil, nil, errUnavailable
}

// Sandbox reports the missing backend.
func (r *Runtime) Sandbox(dir string, o sandbox.Options) (*sandbox.Sandbox, error) {
	return nil, errUnavailable
}

// Commit reports the missing backend.
func (r *Runtime) Commit(sb *sandbox.Sandbox, agent, name string) (string, error) {
	return "", errUnavailable
}

// Judge reports the missing backend.
func (r *Runtime) Judge(dir string, agent *sandbox.Sandbox, post bool) (*sandbox.Sandbox, error) {
	return nil, errUnavailable
}

// Parked is 0: there is no pool.
func (r *Runtime) Parked() int { return 0 }

// Register records nothing: no agent sandbox can exist.
func (r *Runtime) Register(name string, sb *sandbox.Sandbox) {}

// Unregister records nothing.
func (r *Runtime) Unregister(name string, sb *sandbox.Sandbox) {}

// Lookup finds nothing.
func (r *Runtime) Lookup(name string) *sandbox.Sandbox { return nil }

// Template is nil.
func (r *Runtime) Template() *sandbox.Template { return nil }

// Store is nil.
func (r *Runtime) Store() *store.Store { return nil }

// Ref is empty.
func (r *Runtime) Ref() string { return "" }

// Close is a no-op.
func (r *Runtime) Close() error { return nil }

// OOM is the text for a sandbox whose cgroup killed every process; no
// sandbox exists here, so it is dead code kept for call-site parity.
func OOM(sb *sandbox.Sandbox) string { return cgroup.OOMMessage(uint64(sb.SizeBytes())) }
