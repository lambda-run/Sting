//go:build linux

package rt

import (
	"errors"
	"os"
	"strconv"

	"github.com/lambda-run/Sting/cgroup"
	"github.com/lambda-run/Sting/config"
	"github.com/lambda-run/Sting/env/store"
	"github.com/lambda-run/Sting/sandbox"
)

// Commit turns an agent's root changes into a new env whose parent is the
// agent's env and points the ref name ("" = the ref the env came from) at
// it (spec/env.md section 9, /commit). It returns the notice.
func (r *Runtime) Commit(sb *sandbox.Sandbox, agent, name string) (string, error) {
	err := r.Ready()
	if err != nil {
		return "", err
	}
	if !sb.IsEnv() || r.st == nil {
		return "", errors.New("/commit: " + agent + " does not run in an environment (sandbox.root = \"host\")")
	}
	// The session's ref is resolved again (8.4): new sandboxes and the
	// default NAME follow the current head.
	_, err = r.current()
	if err != nil {
		return "", err
	}
	if name == "" {
		name = r.ref
	}
	if name == "" {
		name = store.DefaultRef
	}
	err = store.ValidRefName(name)
	if err != nil {
		return "", err
	}
	parent := sb.EnvID()
	st := r.st
	st.Begin()
	defer st.End()
	layer, treeID, err := r.walk(sb)
	if err != nil {
		return "", err
	}
	layerID, err := st.PutManifest(layer)
	if err != nil {
		return "", err
	}
	envID, err := st.PutEnv(&store.Env{Parent: parent, Layer: layerID, Tree: treeID})
	if err != nil {
		return "", err
	}
	// Materialized under the fit rule of 2.8: in the RAM tier when it fits
	// there, else in the disk tier.
	u, err := st.Load(envID)
	if err != nil {
		return "", err
	}
	u.Release()
	_, _, err = st.UpdateRef(name, envID, "commit "+agent)
	if err != nil {
		return "", err
	}
	// New sandboxes (and the pool) follow the ref from now on.
	r.kick()
	return "committed " + agent + " as " + name + " " + envID, nil
}

// walk turns the agent's root upper into a commit layer over its tree
// (spec/env.md 8.8), stores its objects and publishes the tree manifest
// of the result (the agent's tree with the layer applied). The caller
// holds the store's shared lock.
func (r *Runtime) walk(sb *sandbox.Sandbox) (*store.Manifest, string, error) {
	st := r.st
	pe, err := st.Env(sb.EnvID())
	if err != nil {
		return nil, "", err
	}
	tier := st.WriteTier()
	var entries []store.Entry
	err = sb.RootChanges(func(e sandbox.RootEntry, open func() (*os.File, error)) error {
		se := store.Entry{Type: e.Type, Mode: e.Mode, Path: e.Path, Target: e.Target}
		if e.Type == 'f' {
			f, err := open()
			if err != nil {
				return errors.New("sandbox: commit: " + err.Error())
			}
			obj, err := st.PutObject(tier, f, e.Mode)
			f.Close()
			if err != nil {
				return err
			}
			se.Size, se.Sum = obj.Size, obj.Sum
		}
		entries = append(entries, se)
		return nil
	})
	if err != nil {
		return nil, "", err
	}
	layer := &store.Manifest{Kind: store.KindLayer, Meta: []store.Meta{{Key: "kind", Fields: []string{"commit"}}, {Key: "base", Fields: []string{pe.Tree}}}, Entries: entries}
	if len(entries) == 0 {
		return layer, pe.Tree, nil
	}
	base, err := st.TreeManifest(pe.Tree)
	if err != nil {
		return nil, "", err
	}
	t, err := store.TreeFromManifest(base)
	if err == nil {
		err = t.Apply(layer)
	}
	if err != nil {
		return nil, "", err
	}
	treeID, err := st.PutManifest(t.Manifest())
	if err != nil {
		return nil, "", err
	}
	return layer, treeID, nil
}

// Judge returns a sandbox for the judge's checks over dir (spec/env.md
// 8.7): no network, the size sandbox.size, never from the pool. In env
// mode a pre-change sandbox runs on the agent's env tree; a post-change
// one (post) on the agent's result tree, the tree its /commit would
// produce now, published without layer, env or ref and held by a temp
// root until the sandbox is closed. agent is the agent's sandbox (nil
// without one: the session's current env).
func (r *Runtime) Judge(dir string, agent *sandbox.Sandbox, post bool) (*sandbox.Sandbox, error) {
	b, pct, _ := config.ParseSize(r.conf.Sandbox.Size) // validated by config.Load
	o := sandbox.Options{SizeBytes: b, SizePercent: pct, NoNet: true}
	if agent == nil || !agent.IsEnv() {
		return r.Sandbox(dir, o)
	}
	err := r.Ready()
	if err != nil {
		return nil, err
	}
	abs, err := absDir(dir)
	if err != nil {
		return nil, err
	}
	o.Tree, o.EnvID = agent.Tree(), agent.EnvID()
	if !post {
		return r.tmpl.New(abs, o)
	}
	r.st.Begin()
	_, treeID, err := r.walk(agent)
	r.st.End()
	if err != nil {
		return nil, err
	}
	pe, err := r.st.Env(agent.EnvID())
	if err != nil {
		return nil, err
	}
	if treeID == pe.Tree {
		return r.tmpl.New(abs, o) // no change: the agent's env root holds it
	}
	u, err := r.st.LoadTree(treeID)
	if err != nil {
		return nil, err
	}
	o.Tree = u.Path
	sb, err := r.tmpl.New(abs, o)
	if err != nil {
		u.Release()
		return nil, err
	}
	sb.AtClose(u.Release)
	return sb, nil
}

// Status is the /env notice (spec/env.md section 9).
func (r *Runtime) Status() string {
	select {
	case <-r.ready:
		if r.err == nil {
			r.current() // follow the ref (8.4): the line shows the current head
		}
	default:
		if !r.env {
			return "env: none (sandbox.root = \"host\")\npool: starting\n"
		}
	}
	r.mu.Lock()
	envID, state := r.envID, r.state
	r.mu.Unlock()
	var out string
	switch {
	case !r.env:
		out = "env: none (sandbox.root = \"host\")\n"
	case envID == "":
		ref := r.ref
		if ref == "" {
			ref = store.DefaultRef
		}
		out = "env: " + ref + " - (" + state + ")\n"
	default:
		ref := r.ref
		if ref == "" {
			ref = "-"
		}
		out = "env: " + ref + " " + envID[:12] + " (" + state + ")\n"
	}
	k, _, ok := r.poolKey()
	if ok {
		out += "pool: " + strconv.Itoa(r.Parked()) + " of " + strconv.Itoa(r.conf.Sandbox.Pool) + " parked for " + k.dir + "\n"
	} else {
		out += "pool: off\n"
	}
	if r.st != nil {
		disk := r.st.DiskUsage()
		if r.st.HasRAM() {
			u, c := r.st.RAMUsage()
			out += "store: ram " + store.FmtSize(u) + " of " + store.FmtSize(c) + ", disk " + store.FmtSize(disk) + "\n"
		} else {
			out += "store: disk " + store.FmtSize(disk) + "\n"
		}
	}
	out += r.memoryLine()
	return out
}

func (r *Runtime) memoryLine() string {
	if r.tmpl == nil {
		return "memory: no cgroup limits (" + r.errText() + ")\n"
	}
	cg := r.tmpl.Cgroup()
	if cg == nil {
		return "memory: no cgroup limits (" + r.tmpl.CgroupReason() + ")\n"
	}
	cur, err := cg.MemoryCurrent()
	if err != nil {
		return "memory: no cgroup limits (" + err.Error() + ")\n"
	}
	b, _ := r.budget()
	return "memory: " + store.FmtSize(int64(cur)) + " of " + store.FmtSize(b) + " in " + strconv.Itoa(r.tmpl.Live()) + " sandboxes\n"
}

func (r *Runtime) errText() string {
	if r.err != nil {
		return r.err.Error()
	}
	return "no template"
}

// OOM is the message for a sandbox the kernel killed for its memory limit.
func OOM(sb *sandbox.Sandbox) string { return cgroup.OOMMessage(uint64(sb.SizeBytes())) }
