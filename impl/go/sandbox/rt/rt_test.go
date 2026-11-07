//go:build linux

package rt_test

import (
	"context"
	"os"
	"path/filepath"
	"regexp"
	"strings"
	"testing"
	"time"

	"github.com/lambda-run/Sting/config"
	"github.com/lambda-run/Sting/env/store"
	"github.com/lambda-run/Sting/sandbox"
	"github.com/lambda-run/Sting/sandbox/rt"
	"github.com/lambda-run/Sting/sandbox/rt/rttest"
	"github.com/lambda-run/Sting/shell"
)

func shellOptions(sb *sandbox.Sandbox) shell.Options {
	env := sb.Environ("dumb")
	bash := "/bin/bash"
	if env == nil {
		env, bash = os.Environ(), ""
	}
	return shell.Options{Spawner: sb, Dir: sb.Lower(), NoUserRC: true, Env: env, Bash: bash}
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

// The judge's sandboxes (spec/env.md 8.7): pre-change on the agent's env
// tree, post-change on its result tree held by a temp root while the
// sandbox lives; no network; never from the pool.
func TestJudgeResultTree(t *testing.T) {
	if rttest.Mode() != "env" {
		t.Skip("env mode only (STING_TEST_SANDBOX_ROOT=env)")
	}
	conf := config.Default()
	rttest.Env(t, conf)
	conf.Sandbox.Pool = 1
	dir := t.TempDir()
	r := start(t, conf, dir)
	waitParked(t, r, 1)
	sb, sh, err := r.Agent(dir, sandbox.Options{SizeBytes: 64 << 20, NoNet: !conf.Sandbox.Network})
	if err != nil {
		t.Fatal(err)
	}
	defer sb.Close()
	defer sh.Close()
	waitParked(t, r, 1)
	// No root change: post-change runs on the agent's own tree.
	same, err := r.Judge(dir, sb, true)
	if err != nil {
		t.Fatal(err)
	}
	if same.Tree() != sb.Tree() {
		t.Fatalf("unchanged result tree %s, agent tree %s", same.Tree(), sb.Tree())
	}
	same.Close()
	run(t, sh, "echo tool > /usr/bin/agent-tool; rm /etc/env-marker")
	check := func(post bool) string {
		tb, err := r.Judge(dir, sb, post)
		if err != nil {
			t.Fatal(err)
		}
		defer tb.Close()
		if r.Parked() != 1 {
			t.Fatal("a judge sandbox took a parked one")
		}
		jsh, err := shell.Start(shellOptions(tb))
		if err != nil {
			t.Fatal(err)
		}
		defer jsh.Close()
		out := run(t, jsh, "cat /usr/bin/agent-tool 2>/dev/null; test -e /etc/env-marker && echo marker; tail -n +3 /proc/net/dev | cut -d: -f1 | tr -d ' '")
		if post {
			roots, _ := filepath.Glob(filepath.Join(r.Store().Root(store.Disk), "roots", "*-tree-*"))
			if len(roots) != 1 || !strings.HasSuffix(roots[0], "-tree-"+filepath.Base(tb.Tree())) {
				t.Fatalf("result tree root %v for %s", roots, tb.Tree())
			}
		}
		return out
	}
	got := check(false)
	if got != "marker\nlo\n" {
		t.Fatalf("pre-change view %q", got)
	}
	got = check(true)
	if got != "tool\nlo\n" {
		t.Fatalf("post-change view %q", got)
	}
	roots, _ := filepath.Glob(filepath.Join(r.Store().Root(store.Disk), "roots", "*-tree-*"))
	if len(roots) != 0 {
		t.Fatalf("result tree root left after Close: %v", roots)
	}
	ref, _, _ := r.Store().Ref("default")
	if ref != sb.EnvID() {
		t.Fatal("the result tree moved the ref")
	}
}

// The session follows its ref (8.4): another process moving it is seen by
// /env, new agents, the pool and /commit.
func TestFollowsRef(t *testing.T) {
	if rttest.Mode() != "env" {
		t.Skip("env mode only (STING_TEST_SANDBOX_ROOT=env)")
	}
	conf := config.Default()
	old := rttest.Env(t, conf)
	conf.Sandbox.Pool = 1
	dir := t.TempDir()
	r := start(t, conf, dir)
	waitParked(t, r, 1)
	// Another process commits: a child env of old, published directly.
	st := r.Store()
	pe, _ := st.Env(old)
	child, err := st.PutEnv(&store.Env{Parent: old, Layer: pe.Layer, Tree: pe.Tree})
	if err != nil {
		t.Fatal(err)
	}
	_, _, err = st.UpdateRef("default", child, "commit other")
	if err != nil {
		t.Fatal(err)
	}
	if !strings.HasPrefix(r.Status(), "env: default "+child[:12]+" ") {
		t.Fatalf("/env did not follow the ref:\n%s", r.Status())
	}
	sb, sh, err := r.Agent(dir, sandbox.Options{SizeBytes: 64 << 20, NoNet: !conf.Sandbox.Network})
	if err != nil {
		t.Fatal(err)
	}
	defer sb.Close()
	defer sh.Close()
	if sb.EnvID() != child {
		t.Fatalf("agent on %s, want %s", sb.EnvID(), child)
	}
	// /bin/bash from the env runs the agent shell.
	out := run(t, sh, "readlink /proc/$$/exe")
	if out != "/bin/bash\n" && !strings.HasPrefix(out, "/usr/bin/bash") {
		t.Fatalf("agent shell %q", out)
	}
}

// Concurrent acquisition crosses the parked/cold boundary without changing
// project identity, and demand while a refill is finishing must not be lost.
func TestPoolConcurrentBursts(t *testing.T) {
	conf := poolConf(t)
	dir := t.TempDir()
	err := os.WriteFile(dir+"/f.txt", []byte("project\n"), 0600)
	if err != nil {
		t.Fatal(err)
	}
	r := start(t, conf, dir)
	opts := sandbox.Options{SizeBytes: 64 << 20, NoNet: !conf.Sandbox.Network}
	type result struct {
		sb   *sandbox.Sandbox
		sh   *shell.Shell
		err  error
		took time.Duration
	}
	for _, n := range []int{1, 2, 4, 8} {
		waitParked(t, r, 2)
		results := make(chan result, n)
		gate := make(chan struct{})
		for i := 0; i < n; i++ {
			go func() {
				<-gate
				t0 := time.Now()
				sb, sh, err := r.Agent(dir, opts)
				results <- result{sb, sh, err, time.Since(t0)}
			}()
		}
		close(gate)
		for i := 0; i < n; i++ {
			var got result
			select {
			case got = <-results:
			case <-time.After(60 * time.Second):
				t.Fatal("concurrent acquisition did not complete")
			}
			if got.err != nil {
				t.Fatal(got.err)
			}
			t.Logf("burst,%s,%d,%d,%d", rttest.Mode(), n, i, got.took.Microseconds())
			if got.sh == nil {
				got.sb.Close()
				t.Fatal("agent did not receive a running shell")
			}
			out := run(t, got.sh, "cat f.txt")
			got.sh.Close()
			got.sb.Close()
			if out != "project\n" {
				t.Fatalf("burst of %d returned project contents %q", n, out)
			}
		}
		waitParked(t, r, 2)
	}
}
