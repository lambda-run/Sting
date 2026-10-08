package rt

import (
	"errors"
	"io/fs"
	"os"
	"path/filepath"
	"strconv"
	"syscall"

	"github.com/lambda-run/Sting/cgroup"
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
	pe, err := r.st.Env(parent)
	if err != nil {
		return "", err
	}
	st := r.st
	tier := st.WriteTier()
	st.Begin()
	defer st.End()
	var entries []store.Entry
	err = sb.RootChanges(func(e sandbox.RootEntry, open func() (*os.File, error)) error {
		se := store.Entry{Type: e.Type, Mode: e.Mode, Path: e.Path, Target: e.Target}
		if e.Type == 'f' {
			f, err := open()
			if err != nil {
				return err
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
		return "", err
	}
	layer := &store.Manifest{Kind: store.KindLayer, Meta: []store.Meta{{Key: "kind", Fields: []string{"commit"}}, {Key: "base", Fields: []string{pe.Tree}}}, Entries: entries}
	base, err := st.TreeManifest(pe.Tree)
	if err != nil {
		return "", err
	}
	t, err := store.TreeFromManifest(base)
	if err == nil {
		err = t.Apply(layer)
	}
	if err != nil {
		return "", err
	}
	treeID, err := st.PutManifest(t.Manifest())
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
	_, err = st.Materialize(treeID, tier)
	if err != nil {
		return "", err
	}
	_, _, err = st.UpdateRef(name, envID, "commit "+agent)
	if err != nil {
		return "", err
	}
	// New sandboxes (and the pool) follow the ref from now on.
	r.kick()
	return "committed " + agent + " as " + name + " " + envID, nil
}

// Status is the /env notice (spec/env.md section 9).
func (r *Runtime) Status() string {
	select {
	case <-r.ready:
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
		disk := usage(r.st.Root(store.Disk))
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

// usage is Σ st_blocks × 512 over the files below dir.
func usage(dir string) int64 {
	var n int64
	filepath.WalkDir(dir, func(p string, d fs.DirEntry, err error) error {
		if err != nil {
			return nil
		}
		var st syscall.Stat_t
		if syscall.Lstat(p, &st) == nil {
			n += st.Blocks * 512
		}
		return nil
	})
	return n
}

// OOM is the message for a sandbox the kernel killed for its memory limit.
func OOM(sb *sandbox.Sandbox) string { return cgroup.OOMMessage(uint64(sb.SizeBytes())) }
