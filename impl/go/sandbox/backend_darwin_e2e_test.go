//go:build darwin

// Live acceptance coverage for the Darwin/VZ sandbox backend: every test
// drives a real guest workspace over the authenticated v2 wire
// (sting-vzlaunch bridging /tmp/sting-vz.sock to vmbroker). The suite is
// opt-in via STING_E2E=1 so ordinary `go test` runs never touch the guest;
// with the flag set it still skips — not fails — when the backend socket
// is unreachable.
//
// Run: cd impl/go && STING_E2E=1 go test ./sandbox -run Guest -v
package sandbox_test

import (
	"context"
	"crypto/sha256"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"testing"

	"github.com/lambda-run/Sting/proc"
	"github.com/lambda-run/Sting/sandbox"
	"github.com/lambda-run/Sting/types"
)

// requireGuest gates on opt-in and backend reachability: the flag keeps CI
// and plain `go test` runs off the guest; Supported probes the host socket.
func requireGuest(t *testing.T) {
	t.Helper()
	if os.Getenv("STING_E2E") == "" {
		t.Skip("set STING_E2E=1 to run the live VZ guest acceptance tests")
	}
	if err := sandbox.Supported(); err != nil {
		t.Skipf("the VZ guest backend is not reachable: %v", err)
	}
}

func newSandbox(t *testing.T, dir string, opts sandbox.Options) *sandbox.Sandbox {
	t.Helper()
	sb, err := sandbox.New(dir, opts)
	if err != nil {
		t.Fatalf("sandbox.New(%s): %v", dir, err)
	}
	t.Cleanup(func() { sb.Close() })
	return sb
}

// spawn runs argv in the guest workspace feeding stdin, returning the exit
// status and captured stdio. A non-nil error covers spawn and wait failures
// (the remote child's exit status alone is not an error).
func spawn(sb *sandbox.Sandbox, stdin string, argv ...string) (int, string, string, error) {
	outR, outW, err := os.Pipe()
	if err != nil {
		return -1, "", "", err
	}
	errR, errW, err := os.Pipe()
	if err != nil {
		outR.Close()
		outW.Close()
		return -1, "", "", err
	}
	files := []*os.File{nil, outW, errW}
	var inR, inW *os.File
	if stdin != "" {
		inR, inW, err = os.Pipe()
		if err != nil {
			outR.Close()
			outW.Close()
			errR.Close()
			errW.Close()
			return -1, "", "", err
		}
		files[0] = inR
	}
	p, err := sb.Spawn(proc.Spec{Argv: argv, Dir: sb.Lower(),
		Env: []string{"PATH=/bin:/sbin"}, Files: files})
	if inR != nil {
		go func() {
			io.WriteString(inW, stdin)
			inW.Close()
		}()
		inR.Close()
	}
	outW.Close()
	errW.Close()
	if err != nil {
		outR.Close()
		errR.Close()
		return -1, "", "", err
	}
	var outBuf, errBuf strings.Builder
	var wg sync.WaitGroup
	wg.Add(2)
	go func() { defer wg.Done(); io.Copy(&outBuf, outR) }()
	go func() { defer wg.Done(); io.Copy(&errBuf, errR) }()
	status, werr := p.Wait()
	wg.Wait()
	outR.Close()
	errR.Close()
	return status, outBuf.String(), errBuf.String(), werr
}

// run is spawn for commands expected to exit cleanly.
func run(t *testing.T, sb *sandbox.Sandbox, stdin string, argv ...string) (string, string) {
	t.Helper()
	status, out, errout, err := spawn(sb, stdin, argv...)
	if err != nil {
		t.Fatalf("guest exec %q: %v (stderr %q)", argv, err, errout)
	}
	if status != 0 {
		t.Fatalf("guest exec %q: status %d (stdout %q stderr %q)", argv, status, out, errout)
	}
	return out, errout
}

// changesByPath diffs the sandbox and indexes the change list by path.
func changesByPath(t *testing.T, sb *sandbox.Sandbox) map[string]types.Change {
	t.Helper()
	changes, err := sb.Diff()
	if err != nil {
		t.Fatalf("sandbox.Diff: %v", err)
	}
	m := make(map[string]types.Change, len(changes))
	for _, c := range changes {
		m[c.Path] = c
	}
	return m
}

func writeFile(t *testing.T, path, content string, mode os.FileMode) {
	t.Helper()
	if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(path, []byte(content), mode); err != nil {
		t.Fatal(err)
	}
}

func readFile(t *testing.T, path string) string {
	t.Helper()
	b, err := os.ReadFile(path)
	if err != nil {
		t.Fatalf("read %s: %v", path, err)
	}
	return string(b)
}

// TestGuestUploadExecDiffApply is the core round-trip: a multi-file project
// uploads as ustar into the guest workspace, a guest exec modifies and adds
// files, Diff lists the guest changes, and Apply publishes them back onto
// the host directory byte-exact.
func TestGuestUploadExecDiffApply(t *testing.T) {
	requireGuest(t)
	dir := t.TempDir()
	writeFile(t, filepath.Join(dir, "README.md"), "fixture readme\n", 0o644)
	writeFile(t, filepath.Join(dir, "src", "main.txt"), "original\n", 0o644)
	writeFile(t, filepath.Join(dir, "data", "names.txt"), "zed\namy\nbob\namy\n", 0o644)
	writeFile(t, filepath.Join(dir, "tool.sh"), "#!/bin/sh\necho tool\n", 0o755)
	if err := os.Symlink("src/main.txt", filepath.Join(dir, "alias.txt")); err != nil {
		t.Fatal(err)
	}

	sb := newSandbox(t, dir, sandbox.Options{})
	out, _ := run(t, sb, "", "/bin/sh", "-c",
		"echo guest-edited > src/main.txt && mkdir -p out && busybox sort -u data/names.txt > out/sorted.txt")
	if out != "" {
		t.Fatalf("unexpected stdout %q", out)
	}

	// The upload manifest is the semantic baseline: unchanged project
	// entries fold out of the diff, the guest-edited upload diffs as a
	// modify, and the guest-created entries diff as adds — the same list
	// the Linux overlay produces. The seeded toolchain in the lower
	// (bin/, lib/) must never appear in the change list.
	changes := changesByPath(t, sb)
	if c, ok := changes["src/main.txt"]; !ok || c.Op != types.ChangeModify {
		t.Errorf("change src/main.txt: got %v, want modify", c)
	}
	for _, p := range []string{"out", "out/sorted.txt"} {
		c, ok := changes[p]
		if !ok || c.Op != types.ChangeAdd {
			t.Errorf("change %s: got %v, want add", p, c)
		}
	}
	for _, unchanged := range []string{"README.md", "alias.txt", "src", "data",
		"data/names.txt", "tool.sh", "bin", "bin/busybox", "bin/sh", "lib"} {
		if _, ok := changes[unchanged]; ok {
			t.Errorf("baseline entry %s leaked into the diff", unchanged)
		}
	}

	if _, err := sb.Apply(nil, ""); err != nil {
		t.Fatalf("sandbox.Apply: %v", err)
	}
	if got := readFile(t, filepath.Join(dir, "src", "main.txt")); got != "guest-edited\n" {
		t.Errorf("main.txt = %q", got)
	}
	if got := readFile(t, filepath.Join(dir, "out", "sorted.txt")); got != "amy\nbob\nzed\n" {
		t.Errorf("sorted.txt = %q", got)
	}
	if got := readFile(t, filepath.Join(dir, "README.md")); got != "fixture readme\n" {
		t.Errorf("README.md = %q", got)
	}
	if target, err := os.Readlink(filepath.Join(dir, "alias.txt")); err != nil || target != "src/main.txt" {
		t.Errorf("alias.txt symlink = %q, %v", target, err)
	}
}

// TestGuestPipelineWorkload is the transcript-style flow: a checked-in
// script runs a real busybox pipeline over project data inside the guest
// and the report it produces applies back to the host.
func TestGuestPipelineWorkload(t *testing.T) {
	requireGuest(t)
	dir := t.TempDir()
	writeFile(t, filepath.Join(dir, "data", "events.log"),
		"boot\nlogin\nlogout\nlogin\nlogin\nboot\n", 0o644)
	writeFile(t, filepath.Join(dir, "run_checks.sh"), `#!/bin/sh
set -e
mkdir -p report
busybox sort data/events.log | busybox uniq -c > report/counts.txt
busybox sha256sum data/events.log > report/digest.txt
busybox wc -l < data/events.log > report/lines.txt
`, 0o755)

	sb := newSandbox(t, dir, sandbox.Options{})
	run(t, sb, "", "/bin/sh", "run_checks.sh")
	if _, err := sb.Apply(nil, ""); err != nil {
		t.Fatalf("sandbox.Apply: %v", err)
	}
	if got := readFile(t, filepath.Join(dir, "report", "counts.txt")); got != "      2 boot\n      3 login\n      1 logout\n" {
		t.Errorf("counts.txt = %q", got)
	}
	sum := sha256.Sum256([]byte("boot\nlogin\nlogout\nlogin\nlogin\nboot\n"))
	want := fmt.Sprintf("%x  data/events.log\n", sum)
	if got := readFile(t, filepath.Join(dir, "report", "digest.txt")); got != want {
		t.Errorf("digest.txt = %q, want %q", got, want)
	}
	if got := readFile(t, filepath.Join(dir, "report", "lines.txt")); got != "6\n" {
		t.Errorf("lines.txt = %q", got)
	}
}

// TestGuestNetworking exercises the injected http_proxy contract: a
// net-enabled sandbox reaches a host 127.0.0.1 listener through the guest
// CONNECT proxy and the vsock forwarder, while a NoNet sandbox gets no
// proxy env and its private netns refuses the connection.
func TestGuestNetworking(t *testing.T) {
	requireGuest(t)
	var hits int
	var mu sync.Mutex
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		mu.Lock()
		hits++
		mu.Unlock()
		fmt.Fprintf(w, "host-body:%s", r.URL.Path)
	}))
	defer srv.Close()
	port := strings.TrimPrefix(srv.URL, "http://127.0.0.1:")

	sb := newSandbox(t, t.TempDir(), sandbox.Options{})
	out, _ := run(t, sb, "", "/bin/sh", "-c",
		"echo \"proxy=$http_proxy\"; busybox wget -q -T 15 -O - http://127.0.0.1:"+port+"/probe.txt")
	if !strings.Contains(out, "proxy=http://127.0.0.1:40002") {
		t.Errorf("net-enabled sandbox lacks the injected proxy env: %q", out)
	}
	if !strings.Contains(out, "host-body:/probe.txt") {
		t.Errorf("guest fetch returned %q, want the host body", out)
	}
	mu.Lock()
	if hits != 1 {
		t.Errorf("host listener saw %d requests, want 1", hits)
	}
	mu.Unlock()

	iso := newSandbox(t, t.TempDir(), sandbox.Options{NoNet: true})
	status, out, _, err := spawn(iso, "", "/bin/sh", "-c",
		"echo \"proxy=$http_proxy\"; busybox wget -q -T 5 -O - http://127.0.0.1:"+port+"/probe.txt; echo fetch_rc=$?")
	if err != nil {
		t.Fatalf("no-net spawn: %v", err)
	}
	if status != 0 {
		t.Fatalf("no-net probe status %d", status)
	}
	if !strings.Contains(out, "proxy=\n") {
		t.Errorf("no-net sandbox must not get proxy env: %q", out)
	}
	if !strings.Contains(out, "fetch_rc=1") || strings.Contains(out, "host-body") {
		t.Errorf("no-net sandbox reached the host: %q", out)
	}
	mu.Lock()
	if hits != 1 {
		t.Errorf("host listener saw %d requests after the no-net probe, want 1", hits)
	}
	mu.Unlock()
}

// TestGuestLargeTreeUpload pushes a tree big enough to span many credit
// windows (~1.5 MB over a 64 KiB stdin lane) and verifies every byte with
// sha256sum -c inside the guest.
func TestGuestLargeTreeUpload(t *testing.T) {
	requireGuest(t)
	dir := t.TempDir()
	var sums strings.Builder
	// Deterministic contents: a sha256 chain over the file index, so the
	// manifest lines and the file bytes agree run to run.
	for i := 0; i < 96; i++ {
		rel := fmt.Sprintf("tree/d%02d/f%03d.bin", i%8, i)
		data := sha256.Sum256([]byte(fmt.Sprintf("sting-e2e-file-%d", i)))
		body := make([]byte, 0, 16384)
		for j := 0; j < 512; j++ {
			body = append(body, fmt.Sprintf("%08x:%x\n", j, data[:8])...)
		}
		writeFile(t, filepath.Join(dir, rel), string(body[:16000+i%997]), 0o644)
		sum := sha256.Sum256([]byte(readFile(t, filepath.Join(dir, rel))))
		fmt.Fprintf(&sums, "%x  %s\n", sum, rel)
	}
	writeFile(t, filepath.Join(dir, "checksums.txt"), sums.String(), 0o644)

	sb := newSandbox(t, dir, sandbox.Options{})
	out, _ := run(t, sb, "", "/bin/sh", "-c", "busybox sha256sum -c checksums.txt")
	if strings.Count(out, ": OK") != 96 {
		t.Fatalf("sha256sum -c verified %d files, want 96 (output tail %q)", strings.Count(out, ": OK"), out[max(0, len(out)-200):])
	}
}

// TestGuestSerializedExecs drives several execs through one sandbox: every
// operation is a fresh serialized session against the same target, so
// sequential writes must accumulate in order.
func TestGuestSerializedExecs(t *testing.T) {
	requireGuest(t)
	sb := newSandbox(t, t.TempDir(), sandbox.Options{})
	for i := 0; i < 4; i++ {
		run(t, sb, "", "/bin/sh", "-c",
			fmt.Sprintf("echo step-%d >> shared.log && echo marker-%d > seq-%d.txt", i, i, i))
	}
	out, _ := run(t, sb, "", "/bin/cat", "shared.log")
	if out != "step-0\nstep-1\nstep-2\nstep-3\n" {
		t.Fatalf("shared.log = %q", out)
	}
	changes := changesByPath(t, sb)
	for i := 0; i < 4; i++ {
		if _, ok := changes[fmt.Sprintf("seq-%d.txt", i)]; !ok {
			t.Errorf("diff lacks seq-%d.txt", i)
		}
	}
}

// TestGuestConcurrentSandboxes runs independent sandboxes in parallel: the
// per-instance target half gives each its own guest workspace, so markers
// must never cross between them.
func TestGuestConcurrentSandboxes(t *testing.T) {
	requireGuest(t)
	var wg sync.WaitGroup
	for i := 0; i < 3; i++ {
		i := i
		wg.Add(1)
		go func() {
			defer wg.Done()
			dir := t.TempDir()
			writeFile(t, filepath.Join(dir, "who.txt"), fmt.Sprintf("owner-%d\n", i), 0o644)
			sb, err := sandbox.New(dir, sandbox.Options{})
			if err != nil {
				t.Errorf("sandbox.New %d: %v", i, err)
				return
			}
			defer sb.Close()
			out, _ := run(t, sb, "", "/bin/sh", "-c",
				fmt.Sprintf("echo guest-%d > marker.txt && cat who.txt marker.txt", i))
			want := fmt.Sprintf("owner-%d\nguest-%d\n", i, i)
			if out != want {
				t.Errorf("sandbox %d output %q, want %q", i, out, want)
			}
			changes, err := sb.Diff()
			if err != nil {
				t.Errorf("sandbox %d diff: %v", i, err)
				return
			}
			for _, c := range changes {
				for j := 0; j < 3; j++ {
					if j != i && strings.Contains(c.Path, fmt.Sprintf("owner-%d", j)) {
						t.Errorf("sandbox %d diff leaked %s from sandbox %d", i, c.Path, j)
					}
				}
			}
		}()
	}
	wg.Wait()
}

// TestGuestEnvCommitLoad covers the named-env snapshot round-trip the env
// commands rely on: a live sandbox commits its merged view; a later
// sandbox created with EnvID loads that tree as its lower — which also
// gives the only path to real modify/delete diff ops (uploaded projects
// are upper-layer adds by construction).
func TestGuestEnvCommitLoad(t *testing.T) {
	requireGuest(t)
	const env = "e2e_acceptance_env"

	dirA := t.TempDir()
	writeFile(t, filepath.Join(dirA, "base.txt"), "committed-base\n", 0o644)
	a := newSandbox(t, dirA, sandbox.Options{})
	run(t, a, "", "/bin/sh", "-c", "echo committed-state > env_marker.txt")
	if err := a.Commit(context.Background(), env); err != nil {
		t.Fatalf("sandbox.Commit: %v", err)
	}

	// The host dir argument is inert for an env sandbox — the guest
	// workspace is seeded from the committed snapshot instead.
	b := newSandbox(t, t.TempDir(), sandbox.Options{EnvID: env})
	if !b.IsEnv() {
		t.Fatal("sandbox created with EnvID does not report IsEnv")
	}
	out, _ := run(t, b, "", "/bin/sh", "-c", "cat env_marker.txt base.txt")
	if out != "committed-state\ncommitted-base\n" {
		t.Fatalf("env sandbox content = %q", out)
	}
	run(t, b, "", "/bin/sh", "-c", "echo edited > env_marker.txt && busybox rm base.txt")
	changes := changesByPath(t, b)
	if c := changes["env_marker.txt"]; c.Op != types.ChangeModify {
		t.Errorf("env_marker.txt op = %q, want modify", c.Op)
	}
	if c := changes["base.txt"]; c.Op != types.ChangeDelete {
		t.Errorf("base.txt op = %q, want delete", c.Op)
	}
}

// TestGuestJudgeStylePrePost is the judge's pre/post pattern the session's
// verifier uses: run the workload, materialize the changed tree through
// RootChanges (the post-change root), then replay it inside a fresh
// isolated sandbox where a checked-in verifier script decides pass/fail.
func TestGuestJudgeStylePrePost(t *testing.T) {
	requireGuest(t)
	dir := t.TempDir()
	writeFile(t, filepath.Join(dir, "spec.txt"), "produce artifact/answer.txt holding result=42\n", 0o644)
	writeFile(t, filepath.Join(dir, "verify.sh"), `#!/bin/sh
set -e
[ -f artifact/answer.txt ]
busybox grep -q '^result=42$' artifact/answer.txt
echo VERDICT-PASS
`, 0o755)

	agent := newSandbox(t, dir, sandbox.Options{})
	run(t, agent, "", "/bin/sh", "-c",
		"mkdir -p artifact && echo result=42 > artifact/answer.txt")

	// RootChanges streams each change's typed content back; materializing
	// it on the host builds the post-change tree a judge sandbox loads.
	post := t.TempDir()
	err := agent.RootChanges(func(e sandbox.RootEntry, open func() (*os.File, error)) error {
		dst := filepath.Join(post, e.Path)
		switch e.Type {
		case 'd':
			return os.MkdirAll(dst, os.FileMode(e.Mode))
		case 'l':
			return os.Symlink(e.Target, dst)
		case 'f':
			src, err := open()
			if err != nil {
				return err
			}
			defer src.Close()
			if err := os.MkdirAll(filepath.Dir(dst), 0o755); err != nil {
				return err
			}
			out, err := os.OpenFile(dst, os.O_CREATE|os.O_WRONLY|os.O_TRUNC, os.FileMode(e.Mode))
			if err != nil {
				return err
			}
			_, cerr := io.Copy(out, src)
			return errors.Join(out.Close(), cerr)
		}
		return nil // whiteouts/opaque have no content to stage
	})
	if err != nil {
		t.Fatalf("RootChanges: %v", err)
	}
	if got := readFile(t, filepath.Join(post, "artifact", "answer.txt")); got != "result=42\n" {
		t.Fatalf("materialized answer.txt = %q", got)
	}

	// The judge runs network-isolated, matching rt.Judge's NoNet option.
	judge := newSandbox(t, post, sandbox.Options{NoNet: true})
	out, _ := run(t, judge, "", "/bin/sh", "verify.sh")
	if !strings.Contains(out, "VERDICT-PASS") {
		t.Fatalf("judge verifier output = %q", out)
	}
}

// TestGuestErrorPaths pins the failure surface: a missing project dir
// fails at create, guest exit codes propagate verbatim, a spawn that the
// guest cannot start is an error (never a silent zero), a closed sandbox
// refuses new work, and Close is idempotent.
func TestGuestErrorPaths(t *testing.T) {
	requireGuest(t)
	missing := filepath.Join(t.TempDir(), "no-such-dir")
	if _, err := sandbox.New(missing, sandbox.Options{}); err == nil {
		t.Fatal("sandbox.New over a missing dir succeeded")
	}

	sb := newSandbox(t, t.TempDir(), sandbox.Options{})
	status, _, _, err := spawn(sb, "", "/bin/sh", "-c", "exit 42")
	if err != nil || status != 42 {
		t.Fatalf("exit-42 guest command: status %d err %v", status, err)
	}

	// A program that does not exist in the guest fails the exec; whatever
	// the wire reports, it must not read as a clean run.
	status, _, _, err = spawn(sb, "", "/no/such/program", "arg")
	if err == nil && status == 0 {
		t.Fatal("exec of a missing guest program reported success")
	}
	t.Logf("missing guest program: status %d err %v", status, err)

	single := newSandbox(t, t.TempDir(), sandbox.Options{})
	if err := single.Close(); err != nil {
		t.Fatalf("first Close: %v", err)
	}
	if err := single.Close(); err != nil {
		t.Fatalf("second Close: %v", err)
	}
	if _, err := single.Spawn(proc.Spec{Argv: []string{"/bin/sh"}}); !errors.Is(err, sandbox.ErrClosed) {
		t.Fatalf("spawn after Close: %v, want ErrClosed", err)
	}
}
