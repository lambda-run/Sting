package shell

import (
	"os"
	"path/filepath"
	"testing"

	"github.com/lambda-run/Sting/sandbox"
)

func TestSandboxSpawner(t *testing.T) {
	err := sandbox.Supported()
	if err != nil {
		t.Skip("no RAM sandbox on this host: ", err)
	}
	dir := t.TempDir()
	sb, err := sandbox.New(dir, sandbox.Options{SizeBytes: 16 << 20})
	if err != nil {
		t.Fatal(err)
	}
	defer sb.Close()
	s, err := Start(Options{Spawner: sb, Dir: dir, Env: testEnv(t)})
	if err != nil {
		t.Fatal(err)
	}
	defer s.Close()
	out, err := exec(s, listUserFDs())
	if err != nil {
		t.Fatal(err)
	}
	checkFds(t, out)
	out, err = exec(s, "echo hi > made-in-ram && cat made-in-ram")
	if err != nil || out != "hi\n" {
		t.Fatalf("%q %v", out, err)
	}
	_, err = os.Stat(filepath.Join(dir, "made-in-ram"))
	if !os.IsNotExist(err) {
		t.Fatalf("sandboxed write reached the disk: %v", err)
	}
}
