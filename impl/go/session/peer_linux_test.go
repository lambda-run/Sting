package session

import (
	"os"
	"os/exec"
	"strings"
	"testing"
)

func TestSameNamespace(t *testing.T) {
	own := "user:[4026531837]"
	cases := []struct {
		pid   int32
		ns    string
		nsErr error
		want  string
	}{
		{42, own, nil, ""},
		{42, "user:[4026532999]", nil, "is in user namespace user:[4026532999]"},
		{42, "", os.ErrPermission, "cannot read its user namespace"},
		{0, own, nil, "not visible"},
	}
	for _, c := range cases {
		err := SameNamespace(c.pid, c.ns, c.nsErr, own)
		if c.want == "" && err != nil || c.want != "" && (err == nil || !strings.Contains(err.Error(), c.want)) {
			t.Errorf("pid %d ns %q err %v: got %v, want %q", c.pid, c.ns, c.nsErr, err, c.want)
		}
	}
}

// A namespace-remapped same-UID process must still be rejected on Linux.
func TestForeignUserNamespaceRefused(t *testing.T) {
	probe, err := exec.Command("unshare", "-Ur", "true").CombinedOutput()
	if err != nil {
		t.Skipf("unprivileged user namespaces unavailable: %v %s", err, probe)
	}
	_, path, _ := start(t)
	run := func(argv ...string) (string, error) {
		cmd := exec.Command(argv[0], argv[1:]...)
		cmd.Env = append(os.Environ(), dialEnv+"="+path)
		out, err := cmd.CombinedOutput()
		return strings.TrimSpace(string(out)), err
	}
	out, err := run(os.Args[0])
	if err != nil || out != "welcome test" {
		t.Fatalf("same-namespace client: %v: %s", err, out)
	}
	out, err = run("unshare", "-Ur", os.Args[0])
	if err == nil || !strings.Contains(out, "refused: foreign_namespace") || !strings.Contains(out, "is in user namespace") {
		t.Fatalf("foreign-namespace client: %v: %s", err, out)
	}
}
