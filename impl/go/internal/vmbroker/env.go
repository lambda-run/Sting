// Guest env management. The broker owns named env snapshots under
// <workspaceRoot>/envs/<name>: Commit publishes a workspace there,
// LoadSandbox seeds one back, and the env-maintenance dispatch here lists,
// stats, diffs, collects and rolls them back. A replaced commit keeps its
// predecessor as <workspaceRoot>/gens/<name>, the single generation
// rollback swaps back. Results persist as JSON where a provisioning exec
// reads them back, like the diff sidecar.
package vmbroker

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io/fs"
	"os"
	"path/filepath"
	"slices"
	"strings"

	"github.com/lambda-run/Sting/internal/vmwire"
	"github.com/lambda-run/Sting/types"
)

// envsRoot is <workspaceRoot>/envs (see Store.envDir); gensRoot holds each
// env's previous commit generation beside it so rollback can swap.
func (st *Store) envsRoot() string { return filepath.Join(st.workspaceRoot, "envs") }
func (st *Store) genDir(name string) string {
	return filepath.Join(st.workspaceRoot, "gens", name)
}

// maxEnvManifest bounds a stat manifest's entry count.
const maxEnvManifest = 10000

// envStats walks an env dir returning its apparent size and non-directory
// entry count.
func envStats(root string) (bytes, files int64, err error) {
	err = filepath.WalkDir(root, func(_ string, d fs.DirEntry, err error) error {
		if err != nil {
			return err
		}
		if d.IsDir() {
			return nil
		}
		files++
		if fi, ferr := d.Info(); ferr == nil && fi.Mode().IsRegular() {
			bytes += fi.Size()
		}
		return nil
	})
	return bytes, files, err
}

// envProblems reports the integrity problems verify surfaces and gc
// collects: an entry that is not a readable, non-empty directory with a
// valid env ref name.
func envProblems(name string, fi fs.FileInfo, err error, files int64) []string {
	var out []string
	if !vmwire.EnvRefName(name) {
		out = append(out, "invalid name")
	}
	if err != nil {
		out = append(out, "unreadable")
	} else if !fi.IsDir() {
		out = append(out, "not a directory")
	} else if files == 0 {
		out = append(out, "empty")
	}
	return out
}

// ListEnvs scans envsRoot: every entry is reported with its real size,
// file count, mtime and integrity problems; a missing envs dir is an
// empty list, not an error.
func (st *Store) ListEnvs() (*types.EnvList, error) {
	st.mu.Lock()
	defer st.mu.Unlock()
	ents, err := os.ReadDir(st.envsRoot())
	if errors.Is(err, fs.ErrNotExist) {
		return &types.EnvList{}, nil
	}
	if err != nil {
		return nil, err
	}
	list := &types.EnvList{}
	for _, e := range ents {
		info := types.EnvInfo{Name: e.Name()}
		fi, ierr := e.Info()
		if ierr == nil {
			info.Mtime = fi.ModTime().Unix()
			if fi.IsDir() {
				info.Bytes, info.Files, ierr = envStats(filepath.Join(st.envsRoot(), e.Name()))
			}
		}
		info.Problems = envProblems(e.Name(), fi, ierr, info.Files)
		list.Envs = append(list.Envs, info)
	}
	return list, nil
}

// StatEnv walks envs/<name> into a bounded manifest: path, kind, size and
// permission bits per entry.
func (st *Store) StatEnv(name string) (*types.EnvManageResult, error) {
	st.mu.Lock()
	defer st.mu.Unlock()
	root := st.envDir(name)
	fi, err := os.Stat(root)
	if err != nil || !fi.IsDir() {
		return nil, fmt.Errorf("no env named %s", name)
	}
	res := &types.EnvManageResult{Action: "stat", Name: name, Mtime: fi.ModTime().Unix()}
	err = filepath.WalkDir(root, func(p string, d fs.DirEntry, err error) error {
		if err != nil {
			return err
		}
		if d.IsDir() && p == root {
			return nil
		}
		if len(res.Entries) >= maxEnvManifest {
			res.Truncated = true
			return fs.SkipAll
		}
		fi, err := d.Info()
		if err != nil {
			return err
		}
		rel, err := filepath.Rel(root, p)
		if err != nil {
			return err
		}
		kind := "file"
		switch {
		case d.IsDir():
			kind = "dir"
		case fi.Mode()&fs.ModeSymlink != 0:
			kind = "link"
		}
		res.Entries = append(res.Entries, types.EnvManifestEntry{
			Path: filepath.ToSlash(rel), Kind: kind, Size: fi.Size(), Mode: uint32(fi.Mode().Perm())})
		if !d.IsDir() {
			res.Files++
			if fi.Mode().IsRegular() {
				res.Bytes += fi.Size()
			}
		}
		return nil
	})
	if err != nil {
		return nil, err
	}
	return res, nil
}

// envTreeEntry is one comparable env-tree member: regular files carry a
// content digest so a same-size rewrite still diffs as modify.
type envTreeEntry struct {
	kind   string
	size   int64
	mode   uint32
	digest [32]byte
	link   string
}

func envTree(root string) (map[string]envTreeEntry, error) {
	out := map[string]envTreeEntry{}
	err := filepath.WalkDir(root, func(p string, d fs.DirEntry, err error) error {
		if err != nil {
			return err
		}
		if d.IsDir() && p == root {
			return nil
		}
		rel, err := filepath.Rel(root, p)
		if err != nil {
			return err
		}
		fi, err := d.Info()
		if err != nil {
			return err
		}
		e := envTreeEntry{size: fi.Size(), mode: uint32(fi.Mode().Perm())}
		switch {
		case d.IsDir():
			e.kind = "dir"
		case fi.Mode()&fs.ModeSymlink != 0:
			e.kind = "link"
			if e.link, err = os.Readlink(p); err != nil {
				return err
			}
		case fi.Mode().IsRegular():
			e.kind = "file"
			data, err := os.ReadFile(p)
			if err != nil {
				return err
			}
			e.digest = sha256.Sum256(data)
		default:
			return nil // sockets/fifos/devices are not env content
		}
		out[filepath.ToSlash(rel)] = e
		return nil
	})
	return out, err
}

// DiffEnvs diffs the envs/<a> and envs/<b> trees into the same change rows
// a sandbox diff produces: add for b-only paths, delete for a-only and
// modify for entries whose kind, mode, size, content or target differ.
func (st *Store) DiffEnvs(a, b string) (*types.EnvManageResult, error) {
	st.mu.Lock()
	defer st.mu.Unlock()
	for _, name := range []string{a, b} {
		if fi, err := os.Stat(st.envDir(name)); err != nil || !fi.IsDir() {
			return nil, fmt.Errorf("no env named %s", name)
		}
	}
	at, err := envTree(st.envDir(a))
	if err != nil {
		return nil, err
	}
	bt, err := envTree(st.envDir(b))
	if err != nil {
		return nil, err
	}
	res := &types.EnvManageResult{Action: "diff", Name: a}
	for p, ea := range at {
		eb, ok := bt[p]
		if !ok {
			res.Changes = append(res.Changes, types.Change{Path: p, Op: types.ChangeDelete})
		} else if ea != eb {
			res.Changes = append(res.Changes, types.Change{Path: p, Op: types.ChangeModify, Size: eb.size})
		}
	}
	for p, eb := range bt {
		if _, ok := at[p]; !ok {
			res.Changes = append(res.Changes, types.Change{Path: p, Op: types.ChangeAdd, Size: eb.size})
		}
	}
	slices.SortFunc(res.Changes, func(x, y types.Change) int { return strings.Compare(x.Path, y.Path) })
	if len(res.Changes) > vmwire.MaxDiffFiles {
		return nil, ErrDispatch
	}
	return res, nil
}

// GCEnvs removes envsRoot entries that can never be a valid env snapshot:
// non-directories, names outside the env-ref grammar, and interrupted
// commit (.tmp) or rollback leftovers. It reports what it removed.
func (st *Store) GCEnvs() (*types.EnvManageResult, error) {
	st.mu.Lock()
	defer st.mu.Unlock()
	ents, err := os.ReadDir(st.envsRoot())
	if errors.Is(err, fs.ErrNotExist) {
		return &types.EnvManageResult{Action: "gc"}, nil
	}
	if err != nil {
		return nil, err
	}
	res := &types.EnvManageResult{Action: "gc"}
	for _, e := range ents {
		// Commit stages at <name>.tmp; a crash leaves it behind.
		stale := strings.HasSuffix(e.Name(), ".tmp") || !vmwire.EnvRefName(e.Name()) || !e.IsDir()
		if !stale {
			continue
		}
		if err := os.RemoveAll(filepath.Join(st.envsRoot(), e.Name())); err != nil {
			return nil, err
		}
		res.Removed = append(res.Removed, e.Name())
	}
	slices.Sort(res.Removed)
	return res, nil
}

// RollbackEnv swaps envs/<name> with its previous commit generation —
// Commit preserves the replaced env as gens/<name>. It is symmetric:
// rolling back again restores the more recent commit.
func (st *Store) RollbackEnv(name string) (*types.EnvManageResult, error) {
	st.mu.Lock()
	defer st.mu.Unlock()
	env, gen := st.envDir(name), st.genDir(name)
	gi, err := os.Stat(gen)
	if err != nil || !gi.IsDir() {
		return nil, fmt.Errorf("env %s has no previous generation", name)
	}
	swap := filepath.Join(st.workspaceRoot, ".rollback-swap")
	os.RemoveAll(swap)
	if err := os.Rename(env, swap); err != nil {
		if !errors.Is(err, fs.ErrNotExist) {
			return nil, err
		}
		// No current env: the generation promotes directly.
		if err := os.Rename(gen, env); err != nil {
			return nil, err
		}
	} else {
		if err := os.Rename(gen, env); err != nil {
			os.Rename(swap, env)
			return nil, err
		}
		if err := os.Rename(swap, gen); err != nil {
			return nil, err
		}
	}
	fi, err := os.Stat(env)
	if err != nil {
		return nil, err
	}
	bytes, files, err := envStats(env)
	if err != nil {
		return nil, err
	}
	return &types.EnvManageResult{Action: "rollback", Name: name,
		Bytes: bytes, Files: files, Mtime: fi.ModTime().Unix()}, nil
}

// envSidecar persists an env op's result JSON beside the diff sidecar —
// the client reads it back through a provisioning exec on the same target.
func envSidecar(target [16]byte, doc any) (digest []byte, n int, err error) {
	data, err := json.Marshal(doc)
	if err != nil {
		return nil, 0, err
	}
	if err := os.MkdirAll(sidecarRoot, 0o755); err != nil {
		return nil, 0, err
	}
	path := filepath.Join(sidecarRoot, "env-"+hex.EncodeToString(target[:])+".json")
	if err := os.WriteFile(path, data, 0o600); err != nil {
		return nil, 0, err
	}
	sum := sha256.Sum256(data)
	return sum[:], len(data), nil
}
