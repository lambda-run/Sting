// Package rttest gives tests an env-mode configuration without network
// access: a disk-tier store in a temporary $XDG_CACHE_HOME whose ref
// default names a committed env (never rebuilt, spec/env.md 8.4) holding
// the host's static busybox with every applet, bash with its libraries and
// a minimal /etc.
package rttest

import (
	"bytes"
	"errors"
	"os"
	"os/exec"
	"path"
	"path/filepath"
	"strings"
	"sync"
	"testing"

	"github.com/lambda-run/Sting/config"
	"github.com/lambda-run/Sting/env/store"
	"github.com/lambda-run/Sting/toml"
)

// Mode is "env" when STING_TEST_SANDBOX_ROOT=env asks tests to run their
// sandboxes on an env, else "host".
func Mode() string {
	if os.Getenv("STING_TEST_SANDBOX_ROOT") == "env" {
		return "env"
	}
	return "host"
}

// Configure sets conf.Sandbox.Root to Mode(); in env mode it also points
// the store at a fresh test store (see Env).
func Configure(t testing.TB, conf *config.Config) {
	t.Helper()
	conf.Sandbox.Root = Mode()
	if conf.Sandbox.Root == "env" {
		Env(t, conf)
	}
}

// ProcessEnv returns environment variables that make a sting process
// started by the test use Mode(): $STING_CONFIG naming a configuration
// file with sandbox.root (and in env mode the test store's settings) and,
// in env mode, $XDG_CACHE_HOME of the test store.
func ProcessEnv(t testing.TB) []string {
	t.Helper()
	conf := config.Default()
	conf.Sandbox.Root = Mode()
	cache := ""
	if conf.Sandbox.Root == "env" {
		cache = t.TempDir()
		makeEnv(t, conf, cache)
	}
	text := "[sandbox]\nroot = " + toml.Quote(conf.Sandbox.Root) + "\n"
	var env []string
	if conf.Sandbox.Root == "env" {
		text += "[env]\nstore = \"disk\"\nhost_paths = ["
		for i, p := range conf.Env.HostPaths {
			if i > 0 {
				text += ", "
			}
			text += toml.Quote(p)
		}
		text += "]\n"
		env = append(env, "XDG_CACHE_HOME="+cache)
	}
	file := filepath.Join(t.TempDir(), "config.toml")
	err := os.WriteFile(file, []byte(text), 0o644)
	if err != nil {
		t.Fatal(err)
	}
	return append(env, "STING_CONFIG="+file)
}

// Env makes conf use a test store with a committed env as ref default
// and returns that env's id. It sets $XDG_CACHE_HOME for the test.
func Env(t testing.TB, conf *config.Config) string {
	t.Helper()
	cache := t.TempDir()
	t.Setenv("XDG_CACHE_HOME", cache)
	return makeEnv(t, conf, cache)
}

// openMu serializes the moments $XDG_CACHE_HOME is switched to open a
// test store from parallel tests.
var openMu sync.Mutex

// makeEnv builds the test store in cache (as $XDG_CACHE_HOME) and points
// conf at it.
func makeEnv(t testing.TB, conf *config.Config, cache string) string {
	t.Helper()
	files, err := hostFiles()
	if err != nil {
		t.Skipf("no test env: %v", err)
	}
	conf.Sandbox.Root = "env"
	conf.Env.Store = "disk"
	conf.Env.HostPaths = nil
	// python3 from the host: the interpreter is in the tree, its standard
	// library a read-only host path (env.host_paths).
	py, lib := hostPython()
	if py != "" {
		files = append(files, file{e: store.Entry{Type: 'l', Mode: 0o777, Path: "usr/bin/python3", Target: path.Base(py)}})
		more, err := program(py)
		if err != nil {
			t.Fatal(err)
		}
		files = append(files, more...)
		conf.Env.HostPaths = []string{lib}
	}
	openMu.Lock()
	saved, had := os.LookupEnv("XDG_CACHE_HOME")
	os.Setenv("XDG_CACHE_HOME", cache)
	st, err := store.Open(store.Options{Store: "disk", Keep: 5, IndexTTL: 3600}, os.Stderr)
	if had {
		os.Setenv("XDG_CACHE_HOME", saved)
	} else {
		os.Unsetenv("XDG_CACHE_HOME")
	}
	openMu.Unlock()
	if err != nil {
		t.Fatal(err)
	}
	defer st.Close()
	id, err := build(st, files)
	if err != nil {
		t.Fatal(err)
	}
	return id
}

// file is one tree entry with its content source.
type file struct {
	e    store.Entry
	src  string // host file ('f')
	data []byte // literal content ('f' when src is "")
}

// hostFiles lists the tree: busybox, its applets, bash and its libraries.
func hostFiles() ([]file, error) {
	bb, err := exec.LookPath("busybox")
	if err != nil {
		return nil, err
	}
	out, err := exec.Command("ldd", bb).CombinedOutput()
	if err == nil || !bytes.Contains(out, []byte("not a dynamic executable")) {
		return nil, errors.New("busybox is not static")
	}
	bash, err := exec.LookPath("bash")
	if err != nil {
		return nil, err
	}
	fs := []file{{e: store.Entry{Type: 'f', Mode: 0o755, Path: "bin/busybox"}, src: bb}}
	more, err := program(bash)
	if err != nil {
		return nil, err
	}
	fs = append(fs, more...)
	fs = append(fs, file{e: store.Entry{Type: 'l', Mode: 0o777, Path: "bin/bash", Target: "/" + more[0].e.Path}})
	list, err := exec.Command(bb, "--list-full").Output()
	if err != nil {
		return nil, err
	}
	for line := range strings.Lines(string(list)) {
		p := strings.TrimSpace(line)
		if p != "" && p != "bin/busybox" && p != "bin/bash" && p != "usr/bin/python3" {
			fs = append(fs, file{e: store.Entry{Type: 'l', Mode: 0o777, Path: p, Target: "/bin/busybox"}})
		}
	}
	for p, c := range map[string]string{
		"etc/passwd":     "root:x:0:0:root:/root:/bin/sh\nnobody:x:65534:65534:nobody:/:/sbin/nologin\n",
		"etc/group":      "root:x:0:\nnogroup:x:65534:\n",
		"etc/env-marker": "from the env tree\n",
	} {
		fs = append(fs, file{e: store.Entry{Type: 'f', Mode: 0o644, Path: p}, data: []byte(c)})
	}
	for p, m := range map[string]uint32{"root": 0o700, "tmp": 0o1777, "var": 0o755, "var/tmp": 0o1777, "home": 0o755, "dev": 0o755, "proc": 0o555} {
		fs = append(fs, file{e: store.Entry{Type: 'd', Mode: m, Path: p}})
	}
	return fs, nil
}

// program is the host program at p (symlinks resolved) and the shared
// libraries ldd lists for it, at their host paths.
func program(p string) ([]file, error) {
	real, err := filepath.EvalSymlinks(p)
	if err != nil {
		return nil, err
	}
	fs := []file{{e: store.Entry{Type: 'f', Mode: 0o755, Path: strings.TrimPrefix(real, "/")}, src: real}}
	out, err := exec.Command("ldd", real).Output()
	if err != nil {
		return nil, err
	}
	for line := range strings.Lines(string(out)) {
		for _, f := range strings.Fields(line) {
			if strings.HasPrefix(f, "/") {
				fs = append(fs, file{e: store.Entry{Type: 'f', Mode: 0o755, Path: strings.TrimPrefix(path.Clean(f), "/")}, src: f})
				break
			}
		}
	}
	return fs, nil
}

// hostPython is the host's /usr/bin/python3.X and its /usr/lib/python3.X
// ("" when there is none).
func hostPython() (string, string) {
	real, err := filepath.EvalSymlinks("/usr/bin/python3")
	if err != nil || !strings.HasPrefix(real, "/usr/bin/python3.") {
		return "", ""
	}
	lib := "/usr/lib/" + path.Base(real)
	st, err := os.Stat(lib)
	if err != nil || !st.IsDir() {
		return "", ""
	}
	return real, lib
}

// build publishes the tree, a built env and a committed child of it, and
// points ref default at the child.
func build(st *store.Store, files []file) (string, error) {
	st.Begin()
	defer st.End()
	t := store.NewTree()
	for _, f := range files {
		e := f.e
		if e.Type == 'f' {
			var r *bytes.Reader
			if f.src != "" {
				b, err := os.ReadFile(f.src)
				if err != nil {
					return "", err
				}
				r = bytes.NewReader(b)
			} else {
				r = bytes.NewReader(f.data)
			}
			obj, err := st.PutObject(store.Disk, r, e.Mode)
			if err != nil {
				return "", err
			}
			e.Size, e.Sum = obj.Size, obj.Sum
		}
		for d := path.Dir(e.Path); d != "."; d = path.Dir(d) {
			_, ok := t.Get(d)
			if !ok {
				t.Set(store.Entry{Type: 'd', Mode: 0o755, Path: d})
			}
		}
		t.Set(e)
	}
	treeID, err := st.PutManifest(t.Manifest())
	if err != nil {
		return "", err
	}
	base := ""
	layer := func(kind string) (string, error) {
		return st.PutManifest(&store.Manifest{Kind: store.KindLayer, Meta: []store.Meta{{Key: "kind", Fields: []string{kind}}, {Key: "base", Fields: []string{base}}}})
	}
	base = treeID
	scripts, err := layer("scripts")
	if err != nil {
		return "", err
	}
	parent, err := st.PutEnv(&store.Env{Arch: "x86_64", Alpine: "v3.24", Mirror: "https://example.invalid/alpine", World: []string{"bash"}, Layer: scripts, Tree: treeID})
	if err != nil {
		return "", err
	}
	commit, err := layer("commit")
	if err != nil {
		return "", err
	}
	id, err := st.PutEnv(&store.Env{Parent: parent, Layer: commit, Tree: treeID})
	if err != nil {
		return "", err
	}
	_, err = st.Materialize(treeID, store.Disk)
	if err != nil {
		return "", err
	}
	_, _, err = st.UpdateRef(store.DefaultRef, id, "commit test")
	return id, err
}
