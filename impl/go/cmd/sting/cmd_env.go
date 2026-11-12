package main

import (
	"bytes"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"os"
	"path/filepath"
	"runtime"
	"sort"
	"strconv"
	"strings"

	"github.com/lambda-run/Sting/config"
	"github.com/lambda-run/Sting/env/alpine"
	"github.com/lambda-run/Sting/env/store"
	"github.com/lambda-run/Sting/sandbox"
	"github.com/lambda-run/Sting/sandbox/rt"
)

func init() {
	register("env", "build, inspect and use agent environments (Alpine roots kept in RAM)", runEnv)
}

const envUsage = "usage: sting env build [--name N] [PKG...] | ls | show ENV | diff A B | run [ENV] -- CMD [ARG...] | shell [ENV] | commit AGENT [NAME] | rollback NAME | gc | verify"

// envErr prints "sting: env: <message>" and returns exit status 1.
func envErr(err error) int {
	fmt.Fprintln(os.Stderr, "sting: env: "+err.Error())
	return 1
}

func envUsageErr() int {
	fmt.Fprintln(os.Stderr, envUsage)
	return 2
}

func runEnv(args []string) int {
	if len(args) == 0 {
		return envUsageErr()
	}
	conf, ok := loadConfig()
	if !ok {
		return 2
	}
	sub, rest := args[0], args[1:]
	switch sub {
	case "build":
		return envBuild(conf, rest)
	case "run":
		env, argv := "", rest
		if len(argv) > 0 && argv[0] != "--" {
			env, argv = argv[0], argv[1:]
		}
		if len(argv) < 2 || argv[0] != "--" {
			return envUsageErr()
		}
		return envRun(conf, env, argv[1:])
	case "shell":
		if len(rest) > 1 {
			return envUsageErr()
		}
		env := ""
		if len(rest) == 1 {
			env = rest[0]
		}
		return envShell(conf, env)
	case "commit":
		if len(rest) < 1 || len(rest) > 2 {
			return envUsageErr()
		}
		name := ""
		if len(rest) == 2 {
			name = rest[1]
		}
		return envCommit(conf, rest[0], name)
	}
	var want int
	switch sub {
	case "ls", "gc", "verify":
		want = 0
	case "show", "rollback":
		want = 1
	case "diff":
		want = 2
	default:
		return envUsageErr()
	}
	if len(rest) != want {
		return envUsageErr()
	}
	if runtime.GOOS == "darwin" {
		// The host env store exists but nothing populates it on Darwin:
		// envs are the guest broker's named snapshots under envs/.
		if err := envGuestCommand(sub, rest, os.Stdout); err != nil {
			return envErr(err)
		}
		return 0
	}
	st, err := store.Open(rt.StoreOptions(conf.Env), os.Stderr)
	if err != nil {
		return envErr(err)
	}
	status := envStoreCommand(st, sub, rest, os.Stdout)
	err = st.Close()
	if err != nil && status == 0 {
		return envErr(err)
	}
	return status
}

// envStoreCommand runs ls, show, diff, rollback, gc and verify.
func envStoreCommand(st *store.Store, sub string, args []string, w io.Writer) int {
	var err error
	switch sub {
	case "ls":
		err = envLs(st, w)
	case "show":
		err = envShow(st, args[0], w)
	case "diff":
		err = envDiff(st, args[0], args[1], w)
	case "rollback":
		var n int
		var id string
		n, id, err = st.Rollback(args[0])
		if err == nil {
			_, err = fmt.Fprintf(w, "%s %s (generation %d)\n", args[0], id, n)
		}
	case "gc":
		err = st.GC(w)
	case "verify":
		var p int
		p, err = st.Verify(w)
		if err == nil && p > 0 {
			return 1
		}
	}
	if err != nil {
		return envErr(err)
	}
	return 0
}

func envBuild(conf *config.Config, args []string) int {
	name := store.DefaultRef
	if len(args) > 0 && (args[0] == "--name" || strings.HasPrefix(args[0], "--name=")) {
		v, eq := strings.CutPrefix(args[0], "--name=")
		args = args[1:]
		if !eq {
			if len(args) == 0 {
				return envUsageErr()
			}
			v, args = args[0], args[1:]
		}
		name = v
	}
	for _, a := range args {
		if strings.HasPrefix(a, "-") {
			return envUsageErr()
		}
	}
	err := store.ValidRefName(name)
	if err != nil {
		return envErr(err)
	}
	opts, err := rt.AlpineOptions(conf.Env)
	if err != nil {
		return envErr(err)
	}
	st, err := store.Open(rt.StoreOptions(conf.Env), os.Stderr)
	if err != nil {
		return envErr(err)
	}
	status := alpine.Build(st, opts, name, args, os.Stdout, os.Stderr)
	if status == 0 && runtime.GOOS == "darwin" {
		status = envInstall(st, name)
	}
	err = st.Close()
	if err != nil && status == 0 {
		return envErr(err)
	}
	return status
}

// envInstall publishes a freshly built env into the guest env store, so
// `env run <name>` gets it as a real rootfs there: the host store
// materializes the tree and the guest install streams it over the wire.
func envInstall(st *store.Store, name string) int {
	id, ok, err := st.Ref(name)
	if err != nil {
		return envErr(err)
	}
	if !ok {
		return envErr(errors.New("build did not set ref " + strconv.Quote(name)))
	}
	u, err := st.Load(id)
	if err != nil {
		return envErr(err)
	}
	defer u.Release()
	if err := sandbox.GuestEnvInstall(u.Path, name); err != nil {
		return envErr(err)
	}
	return 0
}

// envLs prints one line per ref: name, env id, generation, residency.
func envLs(st *store.Store, w io.Writer) error {
	refs, err := st.Refs()
	if err != nil {
		return err
	}
	for _, name := range refs {
		id, ok, err := st.Ref(name)
		if err != nil {
			return err
		}
		if !ok {
			continue
		}
		gen := "-"
		g, ok, err := st.Current(name)
		if err != nil {
			return err
		}
		if ok {
			gen = strconv.Itoa(g.N)
		}
		res := "-"
		e, err := st.Env(id)
		if err == nil {
			switch {
			case st.Resident(store.RAM, e.Tree):
				res = "ram"
			case st.Resident(store.Disk, e.Tree):
				res = "disk"
			}
		}
		_, err = fmt.Fprintf(w, "%s\t%s\t%s\t%s\n", name, id, gen, res)
		if err != nil {
			return err
		}
	}
	return nil
}

// envShow prints the env object text verbatim.
func envShow(st *store.Store, spec string, w io.Writer) error {
	id, err := st.Resolve(spec)
	if err != nil {
		return err
	}
	b, err := os.ReadFile(filepath.Join(st.Root(store.Disk), "envs", id))
	if errors.Is(err, fs.ErrNotExist) {
		return errors.New("env " + id + " is missing")
	}
	if err != nil {
		return err
	}
	_, err = w.Write(b)
	return err
}

// envPkgLabels returns the package labels of an env (for a committed env
// those of its first built ancestor).
func envPkgLabels(st *store.Store, e *store.Env) (map[string]bool, error) {
	for e.Committed() {
		var err error
		e, err = st.Env(e.Parent)
		if err != nil {
			return nil, err
		}
	}
	labels := make(map[string]bool, len(e.Pkgs))
	for _, p := range e.Pkgs {
		labels[p.Label] = true
	}
	return labels, nil
}

// envDiff prints the package and tree differences of two envs.
func envDiff(st *store.Store, a, b string, w io.Writer) error {
	var envs [2]*store.Env
	var trees [2]*store.Manifest
	var labels [2]map[string]bool
	for i, spec := range []string{a, b} {
		id, err := st.Resolve(spec)
		if err != nil {
			return err
		}
		envs[i], err = st.Env(id)
		if err != nil {
			return err
		}
		labels[i], err = envPkgLabels(st, envs[i])
		if err != nil {
			return err
		}
		trees[i], err = st.TreeManifest(envs[i].Tree)
		if err != nil {
			return err
		}
	}
	var out bytes.Buffer
	for i, sign := range []string{"-", "+"} {
		var only []string
		for l := range labels[i] {
			if !labels[1-i][l] {
				only = append(only, l)
			}
		}
		sort.Strings(only)
		for _, l := range only {
			out.WriteString(sign + "pkg " + l + "\n")
		}
	}
	for _, c := range store.DiffTrees(trees[0], trees[1]) {
		out.WriteByte(c.Op)
		out.WriteString(" " + store.Esc(c.Path) + "\n")
	}
	_, err := w.Write(out.Bytes())
	return err
}
