package config

import (
	"os"
	"path/filepath"
	"slices"
	"strings"
	"testing"

	"github.com/lambda-run/Sting/hooks"
	"github.com/lambda-run/Sting/spec"
	"github.com/lambda-run/Sting/toml"
)

// env returns a Getenv over m.
func env(m map[string]string) func(string) string {
	return func(k string) string { return m[k] }
}

func write(t *testing.T, path, content string) {
	t.Helper()
	err := os.MkdirAll(filepath.Dir(path), 0o755)
	if err == nil {
		err = os.WriteFile(path, []byte(content), 0o644)
	}
	if err != nil {
		t.Fatal(err)
	}
}

func TestSplitGlobal(t *testing.T) {
	o, rest, err := SplitGlobal([]string{"--config", "a.toml", "--set", "model=openai/x", "--set=judge.enabled=false", "--config=b.toml", "ask", "--set", "x=1"})
	if err != nil || o.File != "b.toml" || !slices.Equal(o.Sets, []string{"model=openai/x", "judge.enabled=false"}) || !slices.Equal(rest, []string{"ask", "--set", "x=1"}) {
		t.Fatalf("%+v %q %v", o, rest, err)
	}
	o, rest, err = SplitGlobal([]string{"--model", "x"})
	if err != nil || o.File != "" || o.Sets != nil || !slices.Equal(rest, []string{"--model", "x"}) {
		t.Fatalf("no globals: %+v %q %v", o, rest, err)
	}
	for args, want := range map[string]string{
		"--config":         "--config: missing FILE",
		"--config=":        "--config: missing FILE",
		"--set":            "--set: missing KEY=VALUE",
		"--set a=1 --set":  "--set: missing KEY=VALUE",
		"--config  ignore": "--config: missing FILE",
	} {
		_, _, err := SplitGlobal(strings.Split(args, " "))
		if err == nil || err.Error() != want {
			t.Errorf("%q: %v, want %s", args, err, want)
		}
	}
}

func TestDefaultsMatchTemplate(t *testing.T) {
	c := Default()
	if c.Model != "anthropic/claude-haiku-4-5" || c.Agent != (Agent{16384, 120}) || c.Judge != (Judge{true, "", true, 5}) ||
		c.Sandbox != (Sandbox{true, true, "50%", "env", 2, "50%"}) || c.Proxy != (Proxy{"127.0.0.1:8787", 4}) || c.History.Size != 1000 ||
		c.Providers.Codex.BaseURL != "https://chatgpt.com/backend-api/codex" {
		t.Fatalf("%+v", c)
	}
	e := c.Env
	if e.Alpine != "3.24" || e.Mirror != "https://dl-cdn.alpinelinux.org/alpine" || !slices.Equal(e.Repositories, []string{"main", "community"}) ||
		len(e.Packages) != 15 || e.Packages[0] != "alpine-base" || e.Packages[14] != "make" || e.NixCache != "https://cache.nixos.org" ||
		!slices.Equal(e.NixKeys, []string{"cache.nixos.org-1:6NCHdD59X431o0gWypbMrAURkbJ16ZPMQFGspcDShjY="}) || e.Store != "ram" ||
		e.RAMStoreMax != "25%" || !e.Scripts || len(e.HostPaths) != 0 || !slices.Equal(e.HomeFiles, []string{".gitconfig"}) ||
		e.User != "root" || e.Keep != 5 || e.IndexTTL != 3600 {
		t.Fatalf("%+v", e)
	}
	s := c.HookSet()
	want := map[int]string{1: "builtin:help", 2: "builtin:diff", 3: "builtin:apply", 4: "builtin:judge", 5: "builtin:agents",
		6: "llm:Explain what happened in the last command and its output, and how to fix any problem:\n{last}", 10: "builtin:stop"}
	for slot := 1; slot <= hooks.Slots; slot++ {
		top, ok := s.Top(hooks.Target{Slot: slot})
		if ok != (want[slot] != "") || (ok && top.String() != want[slot]) {
			t.Errorf("slot %d: %v %v", slot, top, ok)
		}
	}
	if len(s.Targets()) != 7 {
		t.Fatalf("targets %v", s.Targets())
	}
	// Every key of the template is a known key: show's output re-parses to
	// the template's own values.
	doc, err := toml.Parse([]byte(spec.DefaultConfig))
	if err != nil {
		t.Fatal(err)
	}
	if string(doc.TaggedJSON())+"\n" != string(c.JSON()) {
		t.Fatalf("defaults JSON differs from the template:\n%s\n%s", doc.TaggedJSON(), c.JSON())
	}
}

func TestLayersSourcesAndShow(t *testing.T) {
	dir := t.TempDir()
	sys1, sys2 := filepath.Join(dir, "s1"), filepath.Join(dir, "s2")
	write(t, filepath.Join(sys1, "sting", "config.toml"), "[agent]\nmax_tokens = 1000\n")
	write(t, filepath.Join(sys2, "sting", "config.toml"), "[agent]\nmax_tokens = 2000\nbash_timeout = 60\n")
	user := filepath.Join(dir, "home", ".config", "sting", "config.toml")
	write(t, user, "model = \"openai/u\"\n\n[hooks]\nf6 = []\nf7 = [\"shell:make\", \"llm:say \\\"hi\\\"\"]\n\n[hooks.on]\nshell.fail = \"builtin:last-output\"\n")
	c, diags, err := Load(Options{
		Sets:   []string{"judge.enabled=false"},
		Getenv: env(map[string]string{"HOME": filepath.Join(dir, "home"), "XDG_CONFIG_HOME": "rel", "XDG_CONFIG_DIRS": sys1 + ":relative:" + sys2, "STING_OPENAI_BASE_URL": "http://localhost:1"}),
	})
	if err != nil || len(diags) != 0 {
		t.Fatalf("%v %v", diags, err)
	}
	if c.Agent.MaxTokens != 1000 || c.Agent.BashTimeout != 60 || c.Model != "openai/u" || c.Judge.Enabled {
		t.Fatalf("%+v", c)
	}
	wantFiles := []File{
		{"default", "(built in)", StateLoaded},
		{"system", filepath.Join(sys2, "sting", "config.toml"), StateLoaded},
		{"system", filepath.Join(sys1, "sting", "config.toml"), StateLoaded},
		{"user", user, StateLoaded},
	}
	if !slices.Equal(c.Files, wantFiles) {
		t.Fatalf("files %+v", c.Files)
	}
	for key, want := range map[string]string{
		"agent.max_tokens":          filepath.Join(sys1, "sting", "config.toml") + ":2",
		"agent.bash_timeout":        filepath.Join(sys2, "sting", "config.toml") + ":3",
		"model":                     user + ":1",
		"judge.enabled":             "--set",
		"providers.openai.base_url": "$STING_OPENAI_BASE_URL",
		"history.size":              "default",
		"hooks.f8":                  "",
	} {
		if c.Source(key) != want {
			t.Errorf("source of %s = %q, want %q", key, c.Source(key), want)
		}
	}
	show := c.TOML(true)
	for _, want := range []string{
		"model = \"openai/u\"  # " + user + ":1\n\n[agent]\nmax_tokens = 1000  # ",
		"\n[judge]\nenabled = false  # --set\n",
		"base_url = \"http://localhost:1\"  # $STING_OPENAI_BASE_URL\n",
		"f5 = \"builtin:agents\"  # default\nf6 = []  # " + user + ":4\nf7 = [\"shell:make\", \"llm:say \\\"hi\\\"\"]  # " + user + ":5\nf10 = \"builtin:stop\"  # default\n\n[hooks.on]\nshell.fail = \"builtin:last-output\"  # " + user + ":8\n",
	} {
		if !strings.Contains(show, want) {
			t.Errorf("show lacks %q:\n%s", want, show)
		}
	}
	if !strings.HasSuffix(show, "  # "+user+":8\n") {
		t.Fatalf("show must end with the last value line:\n%s", show)
	}
	s := c.HookSet()
	if s.Stack(hooks.Target{Slot: 6}) != nil || len(s.Stack(hooks.Target{Slot: 7})) != 2 {
		t.Fatalf("hook stacks %v", s.Targets())
	}
	top, _ := s.Top(hooks.Target{Event: hooks.EventShellFail})
	if top.String() != "builtin:last-output" {
		t.Fatalf("event %v", top)
	}
}

func TestDiagnostics(t *testing.T) {
	dir := t.TempDir()
	user := filepath.Join(dir, "u.toml")
	write(t, user, "[judge]\nmax_failures = 0\nenable = true\n\n[agent]\nmax_tokens = \"x\"\n")
	c, diags, err := Load(Options{File: user, Getenv: env(map[string]string{"XDG_CONFIG_DIRS": "relative-only", "STING_MODEL": "x"})})
	if err != nil {
		t.Fatal(err)
	}
	var got []string
	for _, d := range diags {
		got = append(got, d.String())
	}
	want := []string{
		user + ":2:1: error: judge.max_failures: must be between 1 and 100, got 0",
		user + ":3:1: warning: unknown key \"judge.enable\" (did you mean \"judge.enabled\"?)",
		user + ":6:1: error: agent.max_tokens: expected integer, got string",
		"$STING_MODEL: error: model: \"x\" is not anthropic/<id> or openai/<id>",
	}
	if !slices.Equal(got, want) {
		t.Fatalf("diags\n%s\nwant\n%s", strings.Join(got, "\n"), strings.Join(want, "\n"))
	}
	if c.Judge.MaxFailures != 5 || c.Agent.MaxTokens != 16384 || c.Model != "anthropic/claude-haiku-4-5" || len(c.Files) != 2 {
		t.Fatalf("bad values must keep the lower layer: %+v", c)
	}
	if diags[1].Severity != Warning || diags[0].Severity != Error {
		t.Fatal("severities")
	}
	missing := filepath.Join(dir, "nope.toml")
	d := CheckFile(missing)
	if len(d) != 1 || d[0].String() != missing+": error: no such file" {
		t.Fatalf("%v", d)
	}
	_, diags, _ = Load(Options{Getenv: env(map[string]string{"HOME": dir, "XDG_CONFIG_DIRS": "x"})})
	if len(diags) != 0 {
		t.Fatalf("an ambient missing file is silent: %v", diags)
	}
}

func TestSetErrors(t *testing.T) {
	for arg, want := range map[string]string{
		"model":                "--set model: expected KEY=VALUE",
		"a b=1":                `--set a b=1: invalid key "a b"`,
		"=1":                   `--set =1: invalid key ""`,
		"[x]\ny=1":             "--set [x]\ny=1: invalid key \"[x]\\ny\"",
		"judge.enable=false":   `--set judge.enable=false: unknown key "judge.enable" (did you mean "judge.enabled"?)`,
		"agent.max_tokens=abc": "--set agent.max_tokens=abc: agent.max_tokens: expected integer, got string",
		"proxy.per_account=0":  "--set proxy.per_account=0: proxy.per_account: must be between 1 and 64, got 0",
		"hooks.f1=[1, \"x\"]":  "--set hooks.f1=[1, \"x\"]: hooks.f1[0]: expected string, got integer",
		"agent.max_tokens=1\nagent.bash_timeout=2": "--set agent.max_tokens=1\nagent.bash_timeout=2: agent.max_tokens: expected integer, got string",
	} {
		_, _, err := Load(Options{Sets: []string{arg}, Getenv: env(nil)})
		if err == nil || err.Error() != want {
			t.Errorf("%q: %v\nwant %s", arg, err, want)
		}
	}
	c, _, err := Load(Options{Sets: []string{"model=openai/gpt-5.5", "hooks.on.agent.failed=[\"builtin:agents\"]", "agent={max_tokens=7, bash_timeout=8}", " sandbox . size = '2G'"}, Getenv: env(nil)})
	if err != nil || c.Model != "openai/gpt-5.5" || !c.Hooks.On[4].Array || c.Agent != (Agent{7, 8}) || c.Sandbox.Size != "2G" {
		t.Fatalf("%+v %v", c, err)
	}
}

func TestParseSize(t *testing.T) {
	for s, want := range map[string][2]int64{
		"50%": {0, 50}, "1%": {0, 1}, "100%": {0, 100}, "007%": {0, 7},
		"1": {1, 0}, "512k": {512 << 10, 0}, "64M": {64 << 20, 0}, "2G": {2 << 30, 0}, "1T": {1 << 40, 0},
		"8388607T": {8388607 << 40, 0},
	} {
		b, p, ok := ParseSize(s)
		if !ok || b != want[0] || int64(p) != want[1] {
			t.Errorf("%q: %d %d %v", s, b, p, ok)
		}
	}
	for _, s := range []string{"", "0", "0%", "101%", "5K", "5m", "5g", "%", "k", " 5", "5 ", "-1", "+1", "1.5G", "8388608T", "99999999999999999999", "5%k"} {
		_, _, ok := ParseSize(s)
		if ok {
			t.Errorf("%q accepted", s)
		}
	}
}

func TestHostPort(t *testing.T) {
	for _, s := range []string{"127.0.0.1:8787", "localhost:1", "[::1]:65535", "0.0.0.0:00080", "[fe80::1%eth0]:80"} {
		if !validHostPort(s) {
			t.Errorf("%q refused", s)
		}
	}
	for _, s := range []string{"", ":80", "host", "host:", "host:0", "host:65536", "host:123456", "a:b:80", "::1:80", "[::1]", "[]:80", "[a]b]:80", "[::1:80", "host:+80", "h[x]:80"} {
		if validHostPort(s) {
			t.Errorf("%q accepted", s)
		}
	}
}

func TestUnknownKeySuggestions(t *testing.T) {
	for path, want := range map[string]string{
		"modle":             `unknown key "modle" (did you mean "model"?)`,
		"providers.mistral": `unknown key "providers.mistral"`,
		"hook":              `unknown key "hook" (did you mean "hooks"?)`,
		"hooks.f11":         `unknown key "hooks.f11" (did you mean "hooks.f1"?)`,
		"hooks.on.shel":     `unknown key "hooks.on.shel" (did you mean "hooks.on.shell"?)`,
		"agent.frobnicate":  `unknown key "agent.frobnicate"`,
		"judge.max_failure": `unknown key "judge.max_failure" (did you mean "judge.max_failures"?)`,
		"sändbox":           `unknown key "sändbox" (did you mean "sandbox"?)`,
		"a\tb":              `unknown key "a\tb"`,
	} {
		got := unknownKey(path)
		if got != want {
			t.Errorf("%q: %s, want %s", path, got, want)
		}
	}
}

func TestQuote(t *testing.T) {
	got := toml.Quote("a\"b\\c\b\t\n\f\r\x01\x7fé\xff")
	want := `"a\"b\\c\b\t\n\f\r\u0001\u007Fé` + "\uFFFD" + `"`
	if got != want {
		t.Fatalf("%s, want %s", got, want)
	}
}

func TestUserPath(t *testing.T) {
	for _, c := range []struct {
		o    Options
		want string
	}{
		{Options{File: "x.toml", Getenv: env(map[string]string{"STING_CONFIG": "/s"})}, "x.toml"},
		{Options{Getenv: env(map[string]string{"STING_CONFIG": "/s", "XDG_CONFIG_HOME": "/x"})}, "/s"},
		{Options{Getenv: env(map[string]string{"XDG_CONFIG_HOME": "/x/", "HOME": "/h"})}, "/x/sting/config.toml"},
		{Options{Getenv: env(map[string]string{"XDG_CONFIG_HOME": "x", "HOME": "/h"})}, "/h/.config/sting/config.toml"},
		{Options{Getenv: env(nil)}, ""},
	} {
		got := UserPath(c.o)
		if got != c.want {
			t.Errorf("%+v: %q, want %q", c.o, got, c.want)
		}
	}
}
