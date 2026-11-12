package vmbroker

import (
	"os"
	"path/filepath"
	"testing"

	"github.com/lambda-run/Sting/types"
)

// envTestStore builds a Store whose workspace dir is pre-populated so
// Commit can snapshot it without a live sandbox.
func envTestStore(t *testing.T, files map[string]string) (*Store, [16]byte, string) {
	t.Helper()
	root := t.TempDir()
	ws := filepath.Join(root, "ws")
	for name, data := range files {
		p := filepath.Join(ws, name)
		if err := os.MkdirAll(filepath.Dir(p), 0o700); err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(p, []byte(data), 0o600); err != nil {
			t.Fatal(err)
		}
	}
	st := NewStore(root)
	var target [16]byte
	target[0] = 1
	st.workspaces[target] = ws
	return st, target, ws
}

func TestEnvCommitListStat(t *testing.T) {
	st, target, _ := envTestStore(t, map[string]string{"a/b.txt": "hello", "c": "x"})
	if err := st.Commit(target, "dev"); err != nil {
		t.Fatal(err)
	}
	list, err := st.ListEnvs()
	if err != nil || len(list.Envs) != 1 {
		t.Fatal(err, list)
	}
	info := list.Envs[0]
	if info.Name != "dev" || info.Bytes != 6 || info.Files != 2 || info.Mtime == 0 || len(info.Problems) != 0 {
		t.Fatalf("bad env info %+v", info)
	}
	res, err := st.StatEnv("dev")
	if err != nil {
		t.Fatal(err)
	}
	if res.Name != "dev" || res.Files != 2 || res.Bytes != 6 || len(res.Entries) != 3 {
		t.Fatalf("bad stat %+v", res)
	}
	seen := map[string]types.EnvManifestEntry{}
	for _, e := range res.Entries {
		seen[e.Path] = e
	}
	if seen["a"].Kind != "dir" || seen["a/b.txt"].Size != 5 || seen["c"].Size != 1 {
		t.Fatalf("bad manifest %+v", res.Entries)
	}
	if _, err := st.StatEnv("missing"); err == nil {
		t.Fatal("stat of a missing env succeeded")
	}
	if _, err := st.StatEnv("../outside"); err == nil {
		t.Fatal("stat of a non-refname env succeeded")
	}
}

func TestEnvListEmptyAndForeign(t *testing.T) {
	st, _, _ := envTestStore(t, nil)
	list, err := st.ListEnvs()
	if err != nil || len(list.Envs) != 0 {
		t.Fatal("missing envs dir is not an empty list")
	}
	envs := st.envsRoot()
	os.MkdirAll(envs, 0o700)
	os.WriteFile(filepath.Join(envs, "a file"), []byte("x"), 0o600)
	os.MkdirAll(filepath.Join(envs, "bad/name/.."), 0o700)
	os.MkdirAll(filepath.Join(envs, "empty"), 0o700)
	list, err = st.ListEnvs()
	if err != nil || len(list.Envs) != 3 {
		t.Fatal(err, len(list.Envs))
	}
	probs := map[string][]string{}
	for _, e := range list.Envs {
		probs[e.Name] = e.Problems
	}
	if len(probs["a file"]) == 0 || len(probs["empty"]) == 0 {
		t.Fatalf("problems not reported %+v", probs)
	}
}

func TestEnvCommitGenerationsAndRollback(t *testing.T) {
	st, target, ws := envTestStore(t, map[string]string{"a.txt": "v1"})
	if err := st.Commit(target, "dev"); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(ws, "a.txt"), []byte("v2"), 0o600); err != nil {
		t.Fatal(err)
	}
	if err := st.Commit(target, "dev"); err != nil {
		t.Fatal(err)
	}
	data, _ := os.ReadFile(st.envDir("dev") + "/a.txt")
	if string(data) != "v2" {
		t.Fatal("env does not hold the newest commit")
	}
	data, _ = os.ReadFile(st.genDir("dev") + "/a.txt")
	if string(data) != "v1" {
		t.Fatal("previous generation not preserved")
	}
	res, err := st.RollbackEnv("dev")
	if err != nil || res.Name != "dev" || res.Files != 1 {
		t.Fatal(err, res)
	}
	data, _ = os.ReadFile(st.envDir("dev") + "/a.txt")
	if string(data) != "v1" {
		t.Fatal("rollback did not restore the previous generation")
	}
	// Rollback is symmetric: the newer commit is now the generation.
	if _, err := st.RollbackEnv("dev"); err != nil {
		t.Fatal(err)
	}
	data, _ = os.ReadFile(st.envDir("dev") + "/a.txt")
	if string(data) != "v2" {
		t.Fatal("second rollback did not restore the newer generation")
	}
	if _, err := st.RollbackEnv("missing"); err == nil {
		t.Fatal("rollback of a generationless env succeeded")
	}
}

func TestEnvDiff(t *testing.T) {
	st, target, ws := envTestStore(t, map[string]string{"same.txt": "x", "old.txt": "1", "chg.txt": "a"})
	if err := st.Commit(target, "a-env"); err != nil {
		t.Fatal(err)
	}
	os.WriteFile(filepath.Join(ws, "chg.txt"), []byte("bb"), 0o600)
	os.Remove(filepath.Join(ws, "old.txt"))
	os.WriteFile(filepath.Join(ws, "new.txt"), []byte("zz"), 0o600)
	if err := st.Commit(target, "b-env"); err != nil {
		t.Fatal(err)
	}
	res, err := st.DiffEnvs("a-env", "b-env")
	if err != nil {
		t.Fatal(err)
	}
	got := map[string]types.ChangeOp{}
	for _, c := range res.Changes {
		got[c.Path] = c.Op
	}
	if len(got) != 3 || got["new.txt"] != types.ChangeAdd || got["old.txt"] != types.ChangeDelete || got["chg.txt"] != types.ChangeModify {
		t.Fatalf("bad diff %+v", res.Changes)
	}
	// Same-size content rewrite still diffs as a modify.
	os.WriteFile(filepath.Join(ws, "chg.txt"), []byte("cc"), 0o600)
	if err := st.Commit(target, "c-env"); err != nil {
		t.Fatal(err)
	}
	res, err = st.DiffEnvs("b-env", "c-env")
	if err != nil || len(res.Changes) != 1 || res.Changes[0].Op != types.ChangeModify {
		t.Fatal("content-equal-size rewrite missed", res)
	}
	if _, err := st.DiffEnvs("a-env", "missing"); err == nil {
		t.Fatal("diff against a missing env succeeded")
	}
}

func TestEnvGC(t *testing.T) {
	st, target, _ := envTestStore(t, map[string]string{"a.txt": "x"})
	if err := st.Commit(target, "dev"); err != nil {
		t.Fatal(err)
	}
	envs := st.envsRoot()
	os.WriteFile(filepath.Join(envs, "a file"), []byte("x"), 0o600)
	os.MkdirAll(filepath.Join(envs, "crash.tmp"), 0o700)
	res, err := st.GCEnvs()
	if err != nil {
		t.Fatal(err)
	}
	if len(res.Removed) != 2 {
		t.Fatalf("gc removed %v", res.Removed)
	}
	if _, err := os.Stat(st.envDir("dev")); err != nil {
		t.Fatal("gc removed a valid env")
	}
	res, err = st.GCEnvs()
	if err != nil || len(res.Removed) != 0 {
		t.Fatal("gc is not idempotent")
	}
}
