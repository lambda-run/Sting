package config

import (
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"testing"
)

// Exercise the production loader against the shared fixtures without importing
// the CLI's Linux execution backend. The separate cmd/sting test still runs the
// complete CLI/shell harness; this is library conformance, not a native binary.
func TestSharedConfigVectors(t *testing.T) {
	root, err := filepath.Abs("../../../spec/vectors/config")
	if err != nil {
		t.Fatal(err)
	}
	dirs, err := os.ReadDir(root)
	if err != nil {
		t.Fatal(err)
	}
	read := func(t *testing.T, path string) string {
		t.Helper()
		b, err := os.ReadFile(path)
		if errors.Is(err, os.ErrNotExist) {
			return ""
		}
		if err != nil {
			t.Fatal(err)
		}
		return string(b)
	}
	lines := func(s string) []string {
		if s == "" {
			return nil
		}
		return strings.Split(strings.TrimSuffix(s, "\n"), "\n")
	}
	runs := 0
	for _, entry := range dirs {
		if !entry.IsDir() {
			continue
		}
		runs++
		t.Run(entry.Name(), func(t *testing.T) {
			dir := filepath.Join(root, entry.Name())
			tmp := t.TempDir()
			sys, usr := filepath.Join(tmp, "system/sting/config.toml"), filepath.Join(tmp, "user/sting/config.toml")
			for _, sub := range []string{"system/sting", "user/sting", "home"} {
				err := os.MkdirAll(filepath.Join(tmp, sub), 0o755)
				if err != nil {
					t.Fatal(err)
				}
			}
			for src, dst := range map[string]string{"system.toml": sys, "user.toml": usr} {
				b, err := os.ReadFile(filepath.Join(dir, src))
				if errors.Is(err, os.ErrNotExist) {
					continue
				}
				if err != nil {
					t.Fatal(err)
				}
				err = os.WriteFile(dst, b, 0o644)
				if err != nil {
					t.Fatal(err)
				}
			}
			t.Chdir(filepath.Join(tmp, "home"))
			e := map[string]string{"HOME": filepath.Join(tmp, "home"), "PATH": os.Getenv("PATH"), "XDG_CONFIG_HOME": filepath.Join(tmp, "user"), "XDG_CONFIG_DIRS": filepath.Join(tmp, "system")}
			replace := strings.NewReplacer("@TMP@", tmp, "@CASE@", dir)
			for _, line := range lines(read(t, filepath.Join(dir, "env"))) {
				if line == "" {
					continue
				}
				key, val, ok := strings.Cut(replace.Replace(line), "=")
				if !ok {
					t.Fatalf("invalid fixture environment: %q", line)
				}
				e[key] = val
			}
			args := lines(strings.ReplaceAll(read(t, filepath.Join(dir, "args")), "@CASE@", dir))
			opts, rest, err := SplitGlobal(append(args, "config", "show", "--json"))
			if err == nil && strings.Join(rest, " ") != "config show --json" {
				t.Fatalf("unexpected fixture command: %q", rest)
			}
			opts.Getenv = func(k string) string { return e[k] }
			var stdout, stderr strings.Builder
			status := 0
			if err == nil {
				var cfg *Config
				var diags []Diag
				cfg, diags, err = Load(opts)
				if err == nil {
					for _, d := range diags {
						fmt.Fprintln(&stderr, d)
					}
					stdout.Write(cfg.JSON())
				}
			}
			if err != nil {
				fmt.Fprintln(&stderr, "sting:", err)
				status = 2
			}
			wantStatus := 0
			s := read(t, filepath.Join(dir, "status"))
			if s != "" {
				wantStatus, err = strconv.Atoi(strings.TrimSpace(s))
				if err != nil {
					t.Fatal(err)
				}
			}
			wantErr := strings.NewReplacer("@SYSTEM@", sys, "@USER@", usr, "@CASE@", dir).Replace(read(t, filepath.Join(dir, "stderr")))
			want := read(t, filepath.Join(dir, "stdout"))
			if stdout.String() != want {
				t.Errorf("stdout:\n%s\nwant:\n%s", stdout.String(), want)
			}
			if stderr.String() != wantErr {
				t.Errorf("stderr:\n%s\nwant:\n%s", stderr.String(), wantErr)
			}
			if status != wantStatus {
				t.Errorf("status %d, want %d", status, wantStatus)
			}
		})
	}
	if runs == 0 {
		t.Fatal("no shared configuration cases found")
	}
	t.Logf("shared config library vectors: %d", runs)
}
