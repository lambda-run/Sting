package rt_test

import (
	"context"
	"os"
	"regexp"
	"strings"
	"testing"
	"time"

	"github.com/lambda-run/Sting/config"
	"github.com/lambda-run/Sting/sandbox"
	"github.com/lambda-run/Sting/sandbox/rt"
	"github.com/lambda-run/Sting/sandbox/rt/rttest"
	"github.com/lambda-run/Sting/shell"
)

func shellOptions(sb *sandbox.Sandbox) shell.Options {
	env := sb.Environ("dumb")
	if env == nil {
		env = os.Environ()
	}
	return shell.Options{Spawner: sb, Dir: sb.Lower(), NoUserRC: true, Env: env}
}

func start(t *testing.T, conf *config.Config, dir string) *rt.Runtime {
	t.Helper()
	err := sandbox.Supported()
	if err != nil {
		t.Skipf("sandboxes unsupported here: %v", err)
	}
	r := rt.Start(conf, rt.Options{Project: dir, ShellOptions: shellOptions, Warn: func(l string) { t.Log(l) }})
	t.Cleanup(func() { r.Close() })
	err = r.Ready()
	if err != nil {
		t.Fatal(err)
	}
	return r
}

func waitParked(t *testing.T, r *rt.Runtime, n int) {
	t.Helper()
	deadline := time.Now().Add(20 * time.Second)
	for r.Parked() != n {
		if time.Now().After(deadline) {
			t.Fatalf("parked %d, want %d", r.Parked(), n)
		}
		time.Sleep(5 * time.Millisecond)
	}
}

func run(t *testing.T, sh *shell.Shell, cmd string) string {
	t.Helper()
	res, err := sh.Exec(context.Background(), cmd, 0)
	if err != nil {
		t.Fatal(err)
	}
	return string(res.Output)
}

func poolConf(t *testing.T) *config.Config {
	conf := config.Default()
	rttest.Configure(t, conf)
	conf.Sandbox.Pool = 2
	conf.Sandbox.Size = "64M"
	return conf
}

// The pool parks sandbox.pool sandboxes with their shell running; taking
// one hands over the running shell and the pool refills (spec/env.md 8.4).
func TestPoolHandoff(t *testing.T) {
	conf := poolConf(t)
	dir := t.TempDir()
	os.WriteFile(dir+"/f.txt", []byte("project\n"), 0o644)
	r := start(t, conf, dir)
	waitParked(t, r, 2)
	opts := sandbox.Options{SizeBytes: 64 << 20, NoNet: !conf.Sandbox.Network}
	t0 := time.Now()
	sb, sh, err := r.Agent(dir, opts)
	took := time.Since(t0)
	if err != nil {
		t.Fatal(err)
	}
	defer sb.Close()
	defer sh.Close()
	t.Logf("taking a parked sandbox: %s", took)
	if r.Parked() != 1 {
		t.Fatalf("parked after take: %d", r.Parked())
	}
	out := run(t, sh, "cat f.txt; echo x > g.txt")
	if out != "project\n" {
		t.Fatalf("shell output %q", out)
	}
	ch, err := sb.Diff()
	if err != nil || len(ch) != 1 || ch[0].Path != "g.txt" {
		t.Fatalf("diff %+v %v", ch, err)
	}
	waitParked(t, r, 2)
	// Another key is never served from the pool.
	other := opts
	other.NoNet = !other.NoNet
	sb2, sh2, err := r.Agent(dir, other)
	if err != nil {
		t.Fatal(err)
	}
	sh2.Close()
	sb2.Close()
	if r.Parked() != 2 {
		t.Fatalf("a different key took a parked sandbox (%d left)", r.Parked())
	}
	// Judge-style sandboxes of the pool's key take a parked one too.
	sb3, err := r.Sandbox(dir, opts)
	if err != nil {
		t.Fatal(err)
	}
	sb3.Close()
	waitParked(t, r, 2)
}

// /commit: the agent's root changes become a new env, the ref moves, new
// sandboxes run on it, the agent keeps its old env (spec/env.md 9).
func TestCommit(t *testing.T) {
	if rttest.Mode() != "env" {
		conf := poolConf(t)
		r := start(t, conf, t.TempDir())
		sb, sh, err := r.Agent(t.TempDir(), sandbox.Options{SizeBytes: 16 << 20})
		if err != nil {
			t.Fatal(err)
		}
		defer sb.Close()
		defer sh.Close()
		_, err = r.Commit(sb, "a1", "")
		if err == nil || err.Error() != `/commit: a1 does not run in an environment (sandbox.root = "host")` {
			t.Fatalf("host-mode commit: %v", err)
		}
		return
	}
	conf := config.Default()
	old := rttest.Env(t, conf)
	conf.Sandbox.Pool = 1
	dir := t.TempDir()
	r := start(t, conf, dir)
	sb, sh, err := r.Agent(dir, sandbox.Options{SizeBytes: 64 << 20, NoNet: !conf.Sandbox.Network})
	if err != nil {
		t.Fatal(err)
	}
	defer sb.Close()
	defer sh.Close()
	run(t, sh, "umask 022; mkdir -p /opt/tool && echo hi > /opt/tool/run && chmod 755 /opt/tool/run && rm /etc/env-marker && echo p > proj.txt && echo t > /tmp/t")
	r.Register("a1", sb)
	if r.Lookup("a1") != sb {
		t.Fatal("lookup")
	}
	notice, err := r.Commit(sb, "a1", "")
	if err != nil {
		t.Fatal(err)
	}
	m := regexp.MustCompile(`^committed a1 as default ([0-9a-f]{64})$`).FindStringSubmatch(notice)
	if m == nil {
		t.Fatalf("notice %q", notice)
	}
	id := m[1]
	ref, _, _ := r.Store().Ref("default")
	e, err := r.Store().Env(id)
	if err != nil || ref != id || e.Parent != old {
		t.Fatalf("ref %s env %+v %v (parent want %s)", ref, e, err, old)
	}
	gen, ok, err := r.Store().Current("default")
	if err != nil || !ok || gen.Reason != "commit a1" {
		t.Fatalf("generation %+v %v %v", gen, ok, err)
	}
	layer, err := r.Store().Manifest(e.Layer)
	if err != nil {
		t.Fatal(err)
	}
	var paths []string
	for _, en := range layer.Entries {
		paths = append(paths, string(en.Type)+" "+en.Path)
	}
	if strings.Join(paths, ",") != "d etc,w etc/env-marker,d opt,d opt/tool,f opt/tool/run" {
		t.Fatalf("layer entries %v", paths)
	}
	// The committing agent keeps its env; a new sandbox gets the new one.
	out := run(t, sh, "cat /etc/env-marker 2>&1 | head -c 4")
	if out != "cat:" {
		t.Fatalf("agent's own view changed: %q", out)
	}
	sb2, sh2, err := r.Agent(dir, sandbox.Options{SizeBytes: 64 << 20, NoNet: !conf.Sandbox.Network})
	if err != nil {
		t.Fatal(err)
	}
	defer sb2.Close()
	defer sh2.Close()
	if sb2.EnvID() != id {
		t.Fatalf("new sandbox on %s, want %s", sb2.EnvID(), id)
	}
	out = run(t, sh2, "cat /opt/tool/run; test -e /etc/env-marker && echo MARKER; test -e /tmp/t && echo TMP; cat proj.txt 2>&1 | head -c 4")
	if out != "hi\ncat:" {
		t.Fatalf("new env view %q", out)
	}
	_, err = r.Commit(sb, "a1", "bad/name")
	if err == nil {
		t.Fatal("invalid ref name accepted")
	}
}

// /env (spec/env.md 9).
func TestStatus(t *testing.T) {
	conf := poolConf(t)
	dir := t.TempDir()
	r := start(t, conf, dir)
	waitParked(t, r, 2)
	got := r.Status()
	t.Logf("/env:\n%s", got)
	lines := strings.Split(strings.TrimSuffix(got, "\n"), "\n")
	pool := "pool: 2 of 2 parked for " + dir
	mem := regexp.MustCompile(`^memory: (\d+\.\d [KMGT]iB|\d+ B) of \d+\.\d [KMGT]iB in 2 sandboxes$|^memory: no cgroup limits \(.+\)$`)
	if rttest.Mode() == "host" {
		if len(lines) != 3 || lines[0] != `env: none (sandbox.root = "host")` || lines[1] != pool || !mem.MatchString(lines[2]) {
			t.Fatalf("status %q", got)
		}
		return
	}
	id, _, _ := r.Store().Ref("default")
	if len(lines) != 4 || lines[0] != "env: default "+id[:12]+" (disk)" || lines[1] != pool ||
		!regexp.MustCompile(`^store: disk \d+\.\d [KMGT]iB$`).MatchString(lines[2]) || !mem.MatchString(lines[3]) {
		t.Fatalf("status %q", got)
	}
}
