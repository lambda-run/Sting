package agent

import (
	"bufio"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"sync"

	"github.com/lambda-run/Sting/config"
	"github.com/lambda-run/Sting/judge"
	"github.com/lambda-run/Sting/sandbox"
	"github.com/lambda-run/Sting/sandbox/rt"
	"github.com/lambda-run/Sting/shell"
	"github.com/lambda-run/Sting/types"
)

// workspace returns the agent's sandbox+shell, creating them on first use.
func (a *agent) workspace() (*workspace, error) {
	a.mu.Lock()
	ws := a.ws
	a.mu.Unlock()
	if ws != nil {
		return ws, nil
	}
	ws, err := newWorkspace(a.cfg)
	if err != nil {
		return nil, err
	}
	a.mu.Lock()
	if a.closed {
		a.mu.Unlock()
		ws.close()
		return nil, errors.New("agent stopped")
	}
	a.ws = ws
	a.mu.Unlock()
	return ws, nil
}

// workspace is where tools act: a sandbox (or the real directory), a
// root confining file tools to the project, and the agent shell.
type workspace struct {
	sb        *sandbox.Sandbox // nil without a sandbox
	rt        *rt.Runtime      // where sb came from (nil without a sandbox)
	ownRT     bool             // rt was started for this workspace alone
	name      string
	sh        *shell.Shell
	shellOpts shell.Options // how sh was started (restarts reuse it)
	root      sandbox.Root
	dir       string

	mu      sync.Mutex
	touched map[string][]byte // no sandbox: original content of files the file tools changed (nil = absent)
}

func newWorkspace(cfg Config) (*workspace, error) {
	dir, noSandbox, sbOpts := cfg.Dir, cfg.NoSandbox, cfg.Sandbox
	if noSandbox && sbOpts.NoNet {
		return nil, errors.New("no network requires the sandbox: NoNet and NoSandbox cannot be combined")
	}
	if dir == "" {
		dir = "."
	}
	abs, err := filepath.Abs(dir)
	if err != nil {
		return nil, err
	}
	ws := &workspace{dir: abs, name: cfg.Name}
	if noSandbox {
		ws.root, err = sandbox.OpenRoot(abs)
		if err != nil {
			return nil, err
		}
		ws.touched = map[string][]byte{}
		ws.shellOpts = shell.Options{Dir: abs, NoUserRC: true, Env: agentEnv()}
		ws.sh, err = shell.Start(ws.shellOpts)
		if err != nil {
			ws.close()
			return nil, fmt.Errorf("agent shell: %w", err)
		}
		return ws, nil
	}
	ws.rt = cfg.Runtime
	if ws.rt == nil {
		conf := cfg.Conf
		if conf == nil {
			conf = config.Default()
			conf.Sandbox.Root = "host"
		}
		ws.rt = rt.Start(conf, rt.Options{ShellOptions: ShellOptions})
		ws.ownRT = true
	}
	ws.sb, ws.sh, err = ws.rt.Agent(abs, sbOpts)
	if err != nil {
		ws.close()
		return nil, err
	}
	ws.rt.Register(cfg.Name, ws.sb)
	ws.dir = ws.sb.Lower()
	ws.shellOpts = ShellOptions(ws.sb)
	if ws.sh == nil {
		ws.sh, err = shell.Start(ws.shellOpts)
		if err != nil {
			ws.close()
			return nil, fmt.Errorf("agent shell: %w", err)
		}
	}
	ws.root, err = ws.sb.Root()
	if err != nil {
		ws.close()
		return nil, err
	}
	return ws, nil
}

// ShellOptions is how an agent shell starts in sb (spec/shell.md "Agent
// shells"; spec/env.md 8.2 for the environment in env mode); the session's
// pool parks sandboxes with this shell running.
func ShellOptions(sb *sandbox.Sandbox) shell.Options {
	o := shell.Options{Spawner: sb, Dir: sb.Lower(), NoUserRC: true, Env: sandboxEnv(sb)}
	if sb.IsEnv() {
		o.Bash = "/bin/bash" // the env's Alpine bash, never a nix:bash on PATH
	}
	return o
}

// sandboxEnv is the environment of processes the agent starts in sb.
func sandboxEnv(sb *sandbox.Sandbox) []string {
	if sb.IsEnv() {
		return sb.Environ("dumb")
	}
	return agentEnv()
}

// workspaceErr is the error event and failure detail for a workspace
// that could not start (spec/env.md 8: error{code:"env"} for the env,
// error{code:"sandbox"} for the sandbox).
func workspaceErr(err error, noSandbox bool) (string, string) {
	var envErr *rt.EnvError
	switch {
	case errors.As(err, &envErr):
		return "env", err.Error()
	case noSandbox:
		return "workspace", err.Error()
	}
	return "sandbox", strings.TrimPrefix(err.Error(), "sandbox: ")
}

// agentEnv is the environment minus the harness's API keys and auth capabilities.
func agentEnv() []string {
	env := os.Environ()
	out := env[:0:0]
	for _, kv := range env {
		k, _, _ := strings.Cut(kv, "=")
		secret := false
		for _, s := range secretEnv {
			if k == s {
				secret = true
			}
		}
		if !secret {
			out = append(out, kv)
		}
	}
	return out
}

func (w *workspace) close() {
	if w.sh != nil {
		w.sh.Close()
	}
	if w.sb != nil {
		w.rt.Unregister(w.name, w.sb)
		w.sb.Close() // owns root
	}
	if w.ownRT {
		w.rt.Close()
	}
	if w.sb != nil {
		return
	}
	if w.root != nil {
		w.root.Close()
	}
}

// remember records a file's original content before a file tool first
// changes it (only needed without a sandbox, where nothing else can tell
// what changed).
func (w *workspace) remember(rel string) {
	if w.touched == nil {
		return
	}
	w.mu.Lock()
	defer w.mu.Unlock()
	_, seen := w.touched[rel]
	if seen {
		return
	}
	data, err := readLimited(w.root, rel)
	if err != nil {
		data = nil
	}
	w.touched[rel] = data
}

// diff lists changes: the sandbox's upper layer, or (without a sandbox)
// the files the file tools changed; both with ignored changes marked.
func (w *workspace) diff() ([]types.Change, error) {
	if w.sb != nil {
		return w.sb.Diff()
	}
	w.mu.Lock()
	defer w.mu.Unlock()
	paths := make([]string, 0, len(w.touched))
	for p := range w.touched {
		paths = append(paths, p)
	}
	sort.Strings(paths)
	var out []types.Change
	for _, p := range paths {
		orig := w.touched[p]
		now, err := readLimited(w.root, p)
		switch {
		case err != nil && orig != nil:
			out = append(out, types.Change{Path: p, Op: types.ChangeDelete})
		case err != nil:
		case orig == nil:
			out = append(out, types.Change{Path: p, Op: types.ChangeAdd, Size: int64(len(now))})
		case string(orig) != string(now):
			out = append(out, types.Change{Path: p, Op: types.ChangeModify, Size: int64(len(now))})
		}
	}
	sandbox.MarkIgnored(w.dir, out, nil)
	return out, nil
}

// changes returns the change list the judge sees (ignored changes left
// out) and what it sees of it (added lines, diff, post-change contents).
func (w *workspace) changes() ([]types.Change, judge.Files, error) {
	all, err := w.diff()
	if err != nil {
		return nil, judge.Files{}, err
	}
	var ch []types.Change
	for _, c := range all {
		if !c.Ignored {
			ch = append(ch, c)
		}
	}
	readNew := func(p string) ([]byte, error) { return regular(w.root, p) }
	readOld := func(p string) ([]byte, error) {
		w.mu.Lock()
		defer w.mu.Unlock()
		return w.touched[p], nil
	}
	if w.sb != nil {
		lower, err := sandbox.OpenRoot(w.dir)
		if err != nil {
			return nil, judge.Files{}, err
		}
		defer lower.Close()
		readOld = func(p string) ([]byte, error) { return regular(lower, p) }
	}
	files, err := judge.Collect(ch, readOld, readNew)
	return ch, files, err
}

// regular reads up to maxScanFile bytes of a regular file; other types and
// missing files yield nil.
func regular(root sandbox.Root, p string) ([]byte, error) {
	st, err := root.Lstat(p)
	if errors.Is(err, fs.ErrNotExist) {
		return nil, nil
	}
	if err != nil {
		return nil, err
	}
	if !st.Mode().IsRegular() {
		return nil, nil
	}
	return readLimited(root, p)
}

func readLimited(root sandbox.Root, p string) ([]byte, error) {
	f, err := root.Open(p)
	if err != nil {
		return nil, err
	}
	defer f.Close()
	data, err := io.ReadAll(bufio.NewReader(io.LimitReader(f, maxScanFile)))
	if err != nil {
		return nil, err
	}
	if data == nil {
		data = []byte{}
	}
	return data, nil
}
