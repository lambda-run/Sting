//go:build darwin

// Package rt is the sandbox runtime on Darwin: Darwin has no Linux
// namespaces/overlayfs/cgroups, so there is no env store or template clone —
// each sandbox is a real guest workspace over the authenticated v2 wire
// (sandbox.New). Agents keep a shell in their sandbox; the judge reuses the
// same one-shot sandbox path as one-shot commands. Env/commit report their
// honest unavailability instead of pretending a Linux env exists.
package rt

import (
	"context"
	"errors"
	"fmt"
	"path/filepath"
	"sync"

	"github.com/lambda-run/Sting/cgroup"
	"github.com/lambda-run/Sting/config"
	"github.com/lambda-run/Sting/env/store"
	"github.com/lambda-run/Sting/sandbox"
	"github.com/lambda-run/Sting/shell"
)

// Runtime carries the session's sandbox registry; there is no template or
// env store on Darwin — every sandbox is a fresh guest workspace.
type Runtime struct {
	conf *config.Config
	o    Options
	env  bool
	mu   sync.Mutex
	ags  map[string]*sandbox.Sandbox
}

// Start is New followed by Begin.
func Start(conf *config.Config, o Options) *Runtime {
	r := New(conf, o)
	r.Begin()
	return r
}

// New returns a runtime that starts when Begin is called.
func New(conf *config.Config, o Options) *Runtime {
	return &Runtime{conf: conf, o: o, env: conf.Sandbox.Root != "host", ags: map[string]*sandbox.Sandbox{}}
}

// Begin is a no-op: the guest backend needs no build step.
func (r *Runtime) Begin() {}

// Ready reports whether the guest backend is reachable; env mode uses the
// guest's named env store rather than a Linux template/env-store.
func (r *Runtime) Ready() error {
	return sandbox.Supported()
}

// IsEnv reports whether the configuration asked for env mode.
func (r *Runtime) IsEnv() bool { return r.env }

// Status is the env line for /env: honest backend/env state on Darwin.
func (r *Runtime) Status() string {
	if r.env {
		if err := sandbox.Supported(); err != nil {
			return "env: guest env store\nsandbox: " + err.Error()
		}
		return "env: guest env store (named snapshots)\nsandbox: guest backend ready"
	}
	if err := sandbox.Supported(); err != nil {
		return "env: none (sandbox.root = \"host\")\nsandbox: " + err.Error()
	}
	return "env: none (sandbox.root = \"host\")\nsandbox: guest backend ready"
}

// absDir is dir made absolute with symlinks resolved, as sandboxes see it.
func absDir(dir string) (string, error) {
	abs, err := filepath.Abs(dir)
	if err == nil {
		abs, err = filepath.EvalSymlinks(abs)
	}
	if err != nil {
		return "", errors.New("sandbox: " + err.Error())
	}
	return abs, nil
}

// Agent returns a sandbox over dir with the agent shell running in it. There
// is no warm pool on Darwin: each call builds a fresh guest workspace.
// envOpts applies the session's named env (o.EnvID -> the guest env store's
// LoadSandbox) when the caller did not already select one; an empty name
// means a fresh guest workspace, matching env.md section 9.
func (r *Runtime) envOpts(o sandbox.Options) sandbox.Options {
	if r.env && r.o.Env != "" && o.EnvID == "" {
		o.EnvID = r.o.Env
	}
	return o
}

func (r *Runtime) Agent(dir string, o sandbox.Options) (*sandbox.Sandbox, *shell.Shell, error) {
	if err := r.Ready(); err != nil {
		return nil, nil, err
	}
	abs, err := absDir(dir)
	if err != nil {
		return nil, nil, err
	}
	sb, err := sandbox.New(abs, r.envOpts(o))
	if err != nil {
		return nil, nil, err
	}
	if r.o.ShellOptions == nil {
		return sb, nil, nil
	}
	sh, err := shell.Start(r.o.ShellOptions(sb))
	if err != nil {
		sb.Close()
		return nil, nil, errors.New("agent shell: " + err.Error())
	}
	return sb, sh, nil
}

// Sandbox returns a new sandbox over dir for one-shot commands and the
// judge's checks.
func (r *Runtime) Sandbox(dir string, o sandbox.Options) (*sandbox.Sandbox, error) {
	if err := r.Ready(); err != nil {
		return nil, err
	}
	abs, err := absDir(dir)
	if err != nil {
		return nil, err
	}
	return sandbox.New(abs, r.envOpts(o))
}

// Commit snapshots the agent's sandbox into the guest's named env store.
// An empty name takes the default ref (the wire's envRefName rejects an
// empty env name; there is no session ref to resolve on Darwin).
func (r *Runtime) Commit(sb *sandbox.Sandbox, agent, name string) (string, error) {
	if name == "" {
		name = store.DefaultRef
	}
	if err := sb.Commit(context.Background(), name); err != nil {
		return "", err
	}
	return fmt.Sprintf("committed %s as %s", agent, name), nil
}

// Judge returns a fresh network-isolated sandbox over dir for the judge's
// pre/post checks; env-tree reuse does not exist on Darwin.
func (r *Runtime) Judge(dir string, agent *sandbox.Sandbox, post bool) (*sandbox.Sandbox, error) {
	b, pct, _ := config.ParseSize(r.conf.Sandbox.Size)
	return r.Sandbox(dir, r.envOpts(sandbox.Options{SizeBytes: b, SizePercent: pct, NoNet: true}))
}

// Parked is 0: there is no pool on Darwin.
func (r *Runtime) Parked() int { return 0 }

// Register records an agent's sandbox under name for later lookup.
func (r *Runtime) Register(name string, sb *sandbox.Sandbox) {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.ags[name] = sb
}

// Unregister drops name's record without closing the sandbox.
func (r *Runtime) Unregister(name string, sb *sandbox.Sandbox) {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.ags[name] == sb {
		delete(r.ags, name)
	}
}

// Lookup finds the sandbox registered under name, or nil.
func (r *Runtime) Lookup(name string) *sandbox.Sandbox {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.ags[name]
}

// Template is nil: there is no template sandbox on Darwin.
func (r *Runtime) Template() *sandbox.Template { return nil }

// Store is nil: there is no env store on Darwin.
func (r *Runtime) Store() *store.Store { return nil }

// Ref is empty: there is no env ref on Darwin.
func (r *Runtime) Ref() string { return "" }

// Close drops the registry; registered sandboxes own their own lifetimes.
func (r *Runtime) Close() error {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.ags = map[string]*sandbox.Sandbox{}
	return nil
}

// OOM is the text for a sandbox whose cgroup killed every process; no
// sandbox exists here, so it is dead code kept for call-site parity.
func OOM(sb *sandbox.Sandbox) string { return cgroup.OOMMessage(uint64(sb.SizeBytes())) }
