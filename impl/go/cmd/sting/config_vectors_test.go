package main

import (
	"bytes"
	"errors"
	"flag"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"testing"
)

var updateVectors = flag.Bool("update", false, "regenerate the expected files of spec/vectors/config from this build")

// TestConfigVectors runs spec/vectors/config/run.sh against a freshly built
// binary. With -update it first rewrites every case's expected stdout,
// stderr and status from this build, running each case exactly as run.sh
// does (review the diff by hand against spec/config.md).
func TestConfigVectors(t *testing.T) {
	bin := filepath.Join(t.TempDir(), "sting")
	out, err := exec.Command("go", "build", "-o", bin, ".").CombinedOutput()
	if err != nil {
		t.Fatalf("build: %v\n%s", err, out)
	}
	root, err := filepath.Abs("../../../../spec/vectors/config")
	if err != nil {
		t.Fatal(err)
	}
	if *updateVectors {
		cases, err := filepath.Glob(filepath.Join(root, "*", ""))
		if err != nil {
			t.Fatal(err)
		}
		for _, dir := range cases {
			st, err := os.Stat(dir)
			if err != nil || !st.IsDir() {
				continue
			}
			regenerate(t, bin, dir)
		}
	}
	out, err = exec.Command("bash", filepath.Join(root, "run.sh"), bin).CombinedOutput()
	if err != nil {
		t.Fatalf("run.sh: %v\n%s", err, out)
	}
	t.Logf("%s", bytes.TrimSpace(out))
}

// regenerate runs one case like run.sh and writes its expected files.
func regenerate(t *testing.T, bin, dir string) {
	t.Helper()
	tmp := t.TempDir()
	for _, d := range []string{"home", "user/sting", "system/sting"} {
		err := os.MkdirAll(filepath.Join(tmp, d), 0o755)
		if err != nil {
			t.Fatal(err)
		}
	}
	sys := filepath.Join(tmp, "system/sting/config.toml")
	usr := filepath.Join(tmp, "user/sting/config.toml")
	copyIf := func(name, to string) {
		b, err := os.ReadFile(filepath.Join(dir, name))
		if errors.Is(err, os.ErrNotExist) {
			return
		}
		if err != nil {
			t.Fatal(err)
		}
		err = os.WriteFile(to, b, 0o644)
		if err != nil {
			t.Fatal(err)
		}
	}
	copyIf("system.toml", sys)
	copyIf("user.toml", usr)
	env := []string{"HOME=" + filepath.Join(tmp, "home"), "PATH=" + os.Getenv("PATH"),
		"XDG_CONFIG_HOME=" + filepath.Join(tmp, "user"), "XDG_CONFIG_DIRS=" + filepath.Join(tmp, "system")}
	for _, line := range lines(t, filepath.Join(dir, "env")) {
		if line != "" {
			line = strings.ReplaceAll(line, "@TMP@", tmp)
			env = append(env, strings.ReplaceAll(line, "@CASE@", dir))
		}
	}
	var args []string
	for _, line := range lines(t, filepath.Join(dir, "args")) {
		args = append(args, strings.ReplaceAll(line, "@CASE@", dir))
	}
	cmd := exec.Command(bin, append(args, "config", "show", "--json")...)
	cmd.Dir, cmd.Env = filepath.Join(tmp, "home"), env
	var stdout, stderr bytes.Buffer
	cmd.Stdout, cmd.Stderr = &stdout, &stderr
	status := 0
	err := cmd.Run()
	var ee *exec.ExitError
	if errors.As(err, &ee) {
		status = ee.ExitCode()
	} else if err != nil {
		t.Fatal(err)
	}
	errText := strings.NewReplacer(sys, "@SYSTEM@", usr, "@USER@", dir, "@CASE@").Replace(stderr.String())
	write := func(name, content string) {
		p := filepath.Join(dir, name)
		if content == "" {
			os.Remove(p)
			return
		}
		err := os.WriteFile(p, []byte(content), 0o644)
		if err != nil {
			t.Fatal(err)
		}
	}
	write("stdout", stdout.String())
	write("stderr", errText)
	st := ""
	if status != 0 {
		st = strconv.Itoa(status) + "\n"
	}
	write("status", st)
}

// lines returns the lines of path (none when it does not exist), as
// bash's `read -r` loop sees them.
func lines(t *testing.T, path string) []string {
	t.Helper()
	b, err := os.ReadFile(path)
	if errors.Is(err, os.ErrNotExist) {
		return nil
	}
	if err != nil {
		t.Fatal(err)
	}
	s := strings.TrimSuffix(string(b), "\n")
	if s == "" {
		return nil
	}
	return strings.Split(s, "\n")
}
