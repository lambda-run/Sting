// Package rt is the sandbox runtime of a session or a one-shot command
// (spec/env.md section 8): the env the sandboxes run on (built on demand
// and loaded from the store), the template process they are cloned from,
// the warm pool of parked agent sandboxes, /commit and /env.
package rt

import (
	"errors"
	"io"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"sync"
	"syscall"

	"github.com/lambda-run/Sting/cgroup"
	"github.com/lambda-run/Sting/config"
	"github.com/lambda-run/Sting/env/alpine"
	"github.com/lambda-run/Sting/env/store"
	"github.com/lambda-run/Sting/sandbox"
	"github.com/lambda-run/Sting/shell"
)

// Options configure a Runtime.
type Options struct {
	// Env is ENV of spec/env.md section 9: a ref name or an env id prefix;
	// "" is the ref default, which is built on demand (8.4).
	Env string
	// Project is the directory of the pool's key ("" = no pool).
	Project string
	// Report receives the section 7 report of an on-demand build (nil =
	// no report).
	Report io.Writer
	// Warn shows a once-per-runtime warning line (nil = stderr).
	Warn func(line string)
	// ShellOptions returns how an agent shell is started in a sandbox;
	// the pool parks sandboxes with that shell running (nil = no pool).
	ShellOptions func(sb *sandbox.Sandbox) shell.Options
}

// EnvError is a failure to build or load the env (error{code:"env"}).
type EnvError struct{ Msg string }

func (e *EnvError) Error() string { return e.Msg }

// Runtime is one template with its env and pool.
type Runtime struct {
	conf *config.Config
	o    Options
	env  bool

	ready     chan struct{}
	err       error
	beginOnce sync.Once

	st   *store.Store
	tmpl *sandbox.Template
	ref  string // the ref the env came from ("" = an env id was given)

	mu        sync.Mutex
	state     string // env line state: building, ram, disk, not built
	envID     string
	use       *store.Use
	uses      []*store.Use // every env loaded, held until Close
	pool      []*parked
	agents    map[string]*sandbox.Sandbox // the sandbox of each agent, for /commit
	filling   bool
	fillAgain bool
	closed    bool
	warned    bool
}

type parked struct {
	sb  *sandbox.Sandbox
	sh  *shell.Shell
	key key
}

// key is a pool key: env, project directory, network, size.
type key struct {
	env   string
	dir   string
	noNet bool
	bytes int64
	pct   int
}

// StoreOptions converts the [env] table into the store's options.
func StoreOptions(c config.Env) store.Options {
	b, p, _ := config.ParseSize(c.RAMStoreMax) // validated by config.Load
	return store.Options{Store: c.Store, RAMStoreMaxBytes: b, RAMStoreMaxPercent: p, Keep: c.Keep, IndexTTL: c.IndexTTL, NixCache: c.NixCache, NixKeys: c.NixKeys}
}

// AlpineOptions converts the [env] table into a build's options.
func AlpineOptions(c config.Env) (alpine.Options, error) {
	arch, err := alpine.Arch(unameMachine())
	if err != nil {
		return alpine.Options{}, err
	}
	return alpine.Options{Arch: arch, Alpine: c.Alpine, Mirror: c.Mirror, Repositories: c.Repositories, Packages: c.Packages,
		NixCache: c.NixCache, NixKeys: c.NixKeys, Scripts: c.Scripts, IndexTTL: int64(c.IndexTTL)}, nil
}

func unameMachine() string {
	var u syscall.Utsname
	err := syscall.Uname(&u)
	if err != nil {
		return ""
	}
	var b []byte
	for _, c := range u.Machine {
		if c == 0 {
			break
		}
		b = append(b, byte(c))
	}
	return string(b)
}

// Start is New followed by Begin.
func Start(conf *config.Config, o Options) *Runtime {
	r := New(conf, o)
	r.Begin()
	return r
}

// New returns a runtime that starts when Begin is called.
func New(conf *config.Config, o Options) *Runtime {
	return &Runtime{conf: conf, o: o, env: conf.Sandbox.Root != "host", ready: make(chan struct{}), state: "not built"}
}

// Begin starts the runtime in the background: the env (env mode), the
// template and, after them, the pool. Ready waits for it. Only the first
// call counts.
func (r *Runtime) Begin() {
	r.beginOnce.Do(func() { go r.start() })
}

// Ready waits until the runtime is started and returns why it could not
// start (*EnvError for the env, else a sandbox error).
func (r *Runtime) Ready() error {
	<-r.ready
	return r.err
}

// IsEnv reports whether sandboxes run on an env (sandbox.root = "env").
func (r *Runtime) IsEnv() bool { return r.env }

func (r *Runtime) warn(line string) {
	if r.o.Warn != nil {
		r.o.Warn(line)
		return
	}
	os.Stderr.WriteString(line + "\n")
}

func (r *Runtime) start() {
	defer close(r.ready)
	budget, err := r.budget()
	if err != nil {
		r.err = err
		return
	}
	cfg := sandbox.TemplateConfig{Budget: budget}
	if r.env {
		err = r.loadEnv()
		if err != nil {
			r.err = err
			return
		}
		cfg.Env = true
		cfg.Self = r.conf.Env.User == "self"
		cfg.HostPaths = r.conf.Env.HostPaths
		cfg.HomeFiles = r.conf.Env.HomeFiles
		cfg.DiskTier = r.st.Root(store.Disk)
		if r.st.HasRAM() {
			cfg.RAMTier = r.st.Root(store.RAM)
		}
		cfg.RootDir = r.st.TempPath(r.use.Tier, "template")
	}
	r.tmpl, err = sandbox.StartTemplate(cfg)
	if err != nil {
		r.err = err
		return
	}
	reason := r.tmpl.CgroupReason()
	if reason != "" {
		r.warn(cgroup.Warning(reason))
	}
	r.kick()
}

// budget is B = sandbox.ram_budget against MemTotal (spec/env.md 8.5).
func (r *Runtime) budget() (int64, error) {
	b, pct, _ := config.ParseSize(r.conf.Sandbox.RAMBudget) // validated by config.Load
	if b > 0 {
		return b, nil
	}
	if pct == 0 {
		return 0, nil
	}
	total, err := store.MemTotal()
	if err != nil {
		return 0, errors.New("sandbox: " + err.Error())
	}
	return total * int64(pct) / 100, nil
}

// loadEnv opens the store, builds the ref default when 8.4 says so, and
// loads the env.
func (r *Runtime) loadEnv() error {
	st, err := store.Open(StoreOptions(r.conf.Env), warnWriter{r})
	if err != nil {
		return &EnvError{err.Error()}
	}
	r.st = st
	var id string
	switch r.o.Env {
	case "", store.DefaultRef:
		r.ref = store.DefaultRef
		opts, err := AlpineOptions(r.conf.Env)
		if err != nil {
			return &EnvError{err.Error()}
		}
		r.setState("building")
		id, err = alpine.Ensure(st, opts, r.ref, r.o.Report)
		if err != nil {
			r.setState("not built")
			return &EnvError{err.Error()}
		}
	default:
		id, err = st.Resolve(r.o.Env)
		if err != nil {
			return &EnvError{err.Error()}
		}
		_, isRef, _ := st.Ref(r.o.Env)
		if isRef {
			r.ref = r.o.Env
		}
	}
	return r.switchEnv(id)
}

func (r *Runtime) setState(s string) {
	r.mu.Lock()
	r.state = s
	r.mu.Unlock()
}

// switchEnv loads env id and makes it the one new sandboxes get; parked
// sandboxes of another env are destroyed.
func (r *Runtime) switchEnv(id string) error {
	u, err := r.st.Load(id)
	if err != nil {
		return &EnvError{err.Error()}
	}
	r.mu.Lock()
	r.envID, r.use = id, u
	r.uses = append(r.uses, u)
	r.state = u.Tier.String()
	stale := r.pool
	r.pool = nil
	r.mu.Unlock()
	for _, p := range stale {
		p.close()
	}
	return nil
}

// current returns the env new sandboxes get, following the ref when
// another process moved it (a build, commit or rollback).
func (r *Runtime) current() (*store.Use, error) {
	if !r.env {
		return nil, nil
	}
	if r.ref != "" {
		id, ok, err := r.st.Ref(r.ref)
		r.mu.Lock()
		cur := r.envID
		r.mu.Unlock()
		if err == nil && ok && id != cur {
			err = r.switchEnv(id)
			if err != nil {
				return nil, err
			}
		}
	}
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.use, nil
}

func (p *parked) close() {
	if p.sh != nil {
		p.sh.Close()
	}
	p.sb.Close()
}

func keyOf(dir string, o sandbox.Options, u *store.Use) key {
	k := key{dir: dir, noNet: o.NoNet, bytes: o.SizeBytes, pct: o.SizePercent}
	if u != nil {
		k.env = u.EnvID
	}
	return k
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

// newSandbox clones a sandbox over dir on the env u.
func (r *Runtime) newSandbox(dir string, o sandbox.Options, u *store.Use) (*sandbox.Sandbox, error) {
	if u != nil {
		o.Tree, o.EnvID = u.Path, u.EnvID
	}
	return r.tmpl.New(dir, o)
}

// take removes a parked sandbox with key k from the pool.
func (r *Runtime) take(k key) *parked {
	r.mu.Lock()
	defer r.mu.Unlock()
	for i, p := range r.pool {
		if p.key == k {
			r.pool = slices.Delete(r.pool, i, i+1)
			return p
		}
	}
	return nil
}

// Agent returns a sandbox over dir with the agent shell running in it:
// a parked one of the same key when there is one, else a new one. The
// pool is refilled in the background.
func (r *Runtime) Agent(dir string, o sandbox.Options) (*sandbox.Sandbox, *shell.Shell, error) {
	err := r.Ready()
	if err != nil {
		return nil, nil, err
	}
	u, err := r.current()
	if err != nil {
		return nil, nil, err
	}
	abs, err := absDir(dir)
	if err != nil {
		return nil, nil, err
	}
	p := r.take(keyOf(abs, o, u))
	r.kick()
	if p != nil && p.sh != nil {
		return p.sb, p.sh, nil
	}
	if p != nil {
		p.sb.Close()
	}
	sb, err := r.newSandbox(abs, o, u)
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

// Sandbox returns a new sandbox over dir on the current env, without a
// shell (one-shot commands, the judge's pre-change checks). It never takes
// a parked sandbox: those are kept for agents (8.4, 8.7).
func (r *Runtime) Sandbox(dir string, o sandbox.Options) (*sandbox.Sandbox, error) {
	err := r.Ready()
	if err != nil {
		return nil, err
	}
	u, err := r.current()
	if err != nil {
		return nil, err
	}
	abs, err := absDir(dir)
	if err != nil {
		return nil, err
	}
	return r.newSandbox(abs, o, u)
}

// poolKey is the key a new agent of the session would get now.
func (r *Runtime) poolKey() (key, sandbox.Options, bool) {
	if r.conf.Sandbox.Pool <= 0 || r.o.Project == "" || r.o.ShellOptions == nil || !r.conf.Sandbox.Enabled {
		return key{}, sandbox.Options{}, false
	}
	abs, err := absDir(r.o.Project)
	if err != nil {
		return key{}, sandbox.Options{}, false
	}
	bytes, pct, _ := config.ParseSize(r.conf.Sandbox.Size)
	o := sandbox.Options{SizeBytes: bytes, SizePercent: pct, NoNet: !r.conf.Sandbox.Network}
	r.mu.Lock()
	defer r.mu.Unlock()
	return keyOf(abs, o, r.use), o, true
}

// kick starts refilling the pool unless that is already running.
func (r *Runtime) kick() {
	_, _, ok := r.poolKey()
	if !ok {
		return
	}
	r.mu.Lock()
	if r.closed {
		r.mu.Unlock()
		return
	}
	if r.filling {
		r.fillAgain = true
		r.mu.Unlock()
		return
	}
	r.filling = true
	r.mu.Unlock()
	go r.fill()
}

// fill parks sandboxes of the current key until sandbox.pool are ready;
// parked sandboxes of any other key are destroyed.
func (r *Runtime) fill() {
	defer func() {
		r.mu.Lock()
		again := r.fillAgain && !r.closed
		r.fillAgain, r.filling = false, false
		r.mu.Unlock()
		if again {
			r.kick()
		}
	}()
	for {
		_, err := r.current()
		if err != nil {
			return
		}
		k, o, ok := r.poolKey()
		if !ok {
			return
		}
		r.mu.Lock()
		// Capture the tree and validate its key in the same critical section.
		// current/poolKey can observe different ref generations.
		u := r.use
		if keyOf(k.dir, o, u) != k {
			r.mu.Unlock()
			continue
		}
		var stale []*parked
		keep := r.pool[:0]
		for _, p := range r.pool {
			if p.key == k {
				keep = append(keep, p)
			} else {
				stale = append(stale, p)
			}
		}
		r.pool = keep
		n, closed := len(r.pool), r.closed
		r.mu.Unlock()
		for _, p := range stale {
			p.close()
		}
		if closed || n >= r.conf.Sandbox.Pool {
			return
		}
		sb, err := r.newSandbox(k.dir, o, u)
		if err != nil {
			return
		}
		sh, err := shell.Start(r.o.ShellOptions(sb))
		if err != nil {
			sb.Close()
			return
		}
		p := &parked{sb: sb, sh: sh, key: k}
		r.mu.Lock()
		if r.closed || r.use != u {
			closed := r.closed
			r.mu.Unlock()
			p.close()
			if closed {
				return
			}
			continue
		}
		r.pool = append(r.pool, p)
		r.mu.Unlock()
	}
}

// Parked counts the ready sandboxes of the pool's key.
func (r *Runtime) Parked() int {
	k, _, ok := r.poolKey()
	if !ok {
		return 0
	}
	r.mu.Lock()
	defer r.mu.Unlock()
	n := 0
	for _, p := range r.pool {
		if p.key == k {
			n++
		}
	}
	return n
}

// Register records name's sandbox (for /commit); Unregister forgets it.
func (r *Runtime) Register(name string, sb *sandbox.Sandbox) {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.agents == nil {
		r.agents = map[string]*sandbox.Sandbox{}
	}
	r.agents[name] = sb
}

func (r *Runtime) Unregister(name string, sb *sandbox.Sandbox) {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.agents[name] == sb {
		delete(r.agents, name)
	}
}

// Lookup returns the sandbox of agent name (nil when it has none).
func (r *Runtime) Lookup(name string) *sandbox.Sandbox {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.agents[name]
}

// Template is the runtime's template (nil before Ready).
func (r *Runtime) Template() *sandbox.Template { return r.tmpl }

// Store is the env store (nil in host mode).
func (r *Runtime) Store() *store.Store { return r.st }

// Ref is the ref the env came from.
func (r *Runtime) Ref() string { return r.ref }

// Close destroys the parked sandboxes and ends the template; sandboxes
// still in use die with it. The store is closed after its write-behind.
func (r *Runtime) Close() error {
	r.Begin()
	<-r.ready
	r.mu.Lock()
	r.closed = true
	pool := r.pool
	r.pool = nil
	uses := r.uses
	r.uses = nil
	r.mu.Unlock()
	for _, p := range pool {
		p.close()
	}
	var err error
	if r.tmpl != nil {
		err = r.tmpl.Close()
	}
	for _, u := range uses {
		u.Release()
	}
	if r.st != nil {
		err = errors.Join(err, r.st.Close())
	}
	return err
}

// warnWriter turns the store's warning lines into Warn calls.
type warnWriter struct{ r *Runtime }

func (w warnWriter) Write(p []byte) (int, error) {
	for line := range strings.Lines(string(p)) {
		w.r.warn(strings.TrimRight(line, "\n"))
	}
	return len(p), nil
}
