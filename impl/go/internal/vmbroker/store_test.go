package vmbroker

import (
	"os"
	"path/filepath"
	"testing"

	"github.com/lambda-run/Sting/sandbox"
)

// Load's marker-aware decision runs plain filesystem work — the sandbox
// only materializes at CreateSandbox — so these run without the guest.

func testStore(t *testing.T) *Store {
	t.Helper()
	return NewStore(t.TempDir())
}

func mkEnv(t *testing.T, st *Store, name string, rootfs bool) string {
	t.Helper()
	dir := st.envDir(name)
	if err := os.MkdirAll(dir, 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(dir, "file.txt"), []byte("env"), 0o644); err != nil {
		t.Fatal(err)
	}
	if rootfs {
		if err := os.WriteFile(filepath.Join(dir, rootfsMarker), nil, 0o644); err != nil {
			t.Fatal(err)
		}
	}
	return dir
}

func testTarget() (t [16]byte) {
	for i := range t {
		t[i] = 0xab
	}
	return
}

func TestLoadRejectsMissingEnv(t *testing.T) {
	st := testStore(t)
	err := st.Load(testTarget(), "ghost")
	if err == nil || err.Error() != "no env named ghost" {
		t.Fatalf("Load(missing) = %v, want a named-env error", err)
	}
}

func TestLoadWorkspaceEnvCopies(t *testing.T) {
	st := testStore(t)
	target := testTarget()
	src := mkEnv(t, st, "wsenv", false)
	if err := st.Load(target, "wsenv"); err != nil {
		t.Fatal(err)
	}
	if _, pending := st.pending[target]; pending {
		t.Fatal("unmarked env recorded pending")
	}
	ws := st.workspaces[target]
	if ws == "" {
		t.Fatal("workspace env did not seed a workspace")
	}
	data, err := os.ReadFile(filepath.Join(ws, "file.txt"))
	if err != nil || string(data) != "env" {
		t.Fatalf("workspace copy = %q %v", data, err)
	}
	// The snapshot is a copy, not the env dir itself.
	if ws == src {
		t.Fatal("workspace aliases the env dir")
	}
}

func TestLoadRootfsEnvPends(t *testing.T) {
	st := testStore(t)
	target := testTarget()
	mkEnv(t, st, "fs", true)
	if err := st.Load(target, "fs"); err != nil {
		t.Fatal(err)
	}
	if st.pending[target] != "fs" {
		t.Fatalf("pending = %q, want fs", st.pending[target])
	}
	if _, ok := st.workspaces[target]; ok {
		t.Fatal("rootfs env seeded a workspace copy")
	}
	if _, err := os.Stat(st.workspaceDir(target)); !os.IsNotExist(err) {
		t.Fatal("rootfs env created ws-<target>")
	}
}

func TestLoadWorkspaceEnvClearsPending(t *testing.T) {
	st := testStore(t)
	target := testTarget()
	mkEnv(t, st, "fs", true)
	mkEnv(t, st, "wsenv", false)
	if err := st.Load(target, "fs"); err != nil {
		t.Fatal(err)
	}
	if err := st.Load(target, "wsenv"); err != nil {
		t.Fatal(err)
	}
	if _, pending := st.pending[target]; pending {
		t.Fatal("workspace load left a stale pending env")
	}
	if st.workspaces[target] == "" {
		t.Fatal("workspace load lost its copy")
	}
}

func TestLoadRejectsLiveSandbox(t *testing.T) {
	st := testStore(t)
	target := testTarget()
	mkEnv(t, st, "fs", true)
	st.sandboxes[target] = &sandbox.Sandbox{}
	if err := st.Load(target, "fs"); err != ErrDispatch {
		t.Fatalf("Load(live) = %v, want ErrDispatch", err)
	}
	if _, pending := st.pending[target]; pending {
		t.Fatal("rejected load recorded pending")
	}
}

func TestCloseTargetClearsPending(t *testing.T) {
	st := testStore(t)
	target := testTarget()
	mkEnv(t, st, "fs", true)
	if err := st.Load(target, "fs"); err != nil {
		t.Fatal(err)
	}
	b := &Broker{store: st}
	if b.closeTarget(target) {
		t.Fatal("closeTarget reported a sandbox that never was")
	}
	if _, pending := st.pending[target]; pending {
		t.Fatal("destroy left pending env state")
	}
}

// A create that cannot start the sandbox keeps the pending env: the wire's
// LOAD-then-CREATE pair is one-shot only when the sandbox exists.
func TestCreateFailureKeepsPending(t *testing.T) {
	st := testStore(t)
	target := testTarget()
	mkEnv(t, st, "fs", true)
	if err := st.Load(target, "fs"); err != nil {
		t.Fatal(err)
	}
	// Deleting the env makes the env-mode create fail before any mount.
	if err := os.RemoveAll(st.envDir("fs")); err != nil {
		t.Fatal(err)
	}
	st.mu.Lock()
	err := st.createLocked(target, true, false)
	st.mu.Unlock()
	if err == nil {
		t.Fatal("create over a deleted env succeeded")
	}
	if st.pending[target] != "fs" {
		t.Fatal("failed create consumed the pending env")
	}
}
