package hooks

import (
	"os"
	"path/filepath"
	"slices"
	"strings"
	"testing"
)

func TestParseTarget(t *testing.T) {
	good := map[string]Target{
		"F1": {Slot: 1}, "f10": {Slot: 10}, "alt-1": {Slot: 1}, "Alt-0": {Slot: 10}, "alt-9": {Slot: 9},
		"7": {Slot: 7}, "shell.fail": {Event: EventShellFail}, "agent.failed": {Event: EventAgentFailed},
	}
	for in, want := range good {
		got, err := ParseTarget(in)
		if err != nil || got != want {
			t.Errorf("%q: %+v %v", in, got, err)
		}
	}
	for _, in := range []string{"F0", "F11", "f01", "alt-10", "alt-", "ctrl-1", "shell.start", ""} {
		_, err := ParseTarget(in)
		if err == nil {
			t.Errorf("%q accepted", in)
		}
	}
}

func TestParseAction(t *testing.T) {
	for _, in := range []string{"builtin:diff", "builtin: last-output", "shell:make test", "llm:explain {last}"} {
		_, err := ParseAction(in)
		if err != nil {
			t.Errorf("%q: %v", in, err)
		}
	}
	for _, in := range []string{"builtin:nope", "shell:", "llm:  ", "run:ls", "ls"} {
		_, err := ParseAction(in)
		if err == nil {
			t.Errorf("%q accepted", in)
		}
	}
	a, _ := ParseAction("shell: a=b c ")
	if a.Kind != KindShell || a.Arg != "a=b c" || a.String() != "shell:a=b c" {
		t.Fatalf("%+v", a)
	}
}

func TestParseFileOrderAndStacks(t *testing.T) {
	src := `# comment
F3 = builtin:apply

alt-3 = shell:make test   
F3 = llm:why did {last} fail
shell.fail = llm:explain {last}
shell.fail = builtin:last-output
`
	s, err := Parse(strings.NewReader(src))
	if err != nil {
		t.Fatal(err)
	}
	st := Strings(s.Stack(Target{Slot: 3}))
	want := []string{"builtin:apply", "shell:make test", "llm:why did {last} fail"}
	if !slices.Equal(st, want) {
		t.Fatalf("slot 3 %q", st)
	}
	top, ok := s.Top(Target{Event: EventShellFail})
	if !ok || top.String() != "builtin:last-output" {
		t.Fatalf("event top %v", top)
	}
	_, ok = s.Top(Target{Slot: 1})
	if ok {
		t.Fatal("file config must not include defaults")
	}
	got, err := s.Pop(Target{Slot: 3})
	if err != nil || got.String() != "llm:why did {last} fail" {
		t.Fatalf("pop %v %v", got, err)
	}
	top, _ = s.Top(Target{Slot: 3})
	if top.String() != "shell:make test" {
		t.Fatalf("after pop top %v", top)
	}
	s.Pop(Target{Slot: 3})
	s.Pop(Target{Slot: 3})
	_, err = s.Pop(Target{Slot: 3})
	if err == nil {
		t.Fatal("pop of empty stack succeeded")
	}
	ts := s.Targets()
	if len(ts) != 1 || ts[0].Event != EventShellFail {
		t.Fatalf("targets %v", ts)
	}
}

func TestParseErrorsNameLine(t *testing.T) {
	for src, want := range map[string]string{
		"F1 = builtin:help\nbogus line\n":  "line 2",
		"F1 = builtin:help\nF12 = shell:x": "line 2",
		"F1 = builtin:frobnicate":          "line 1",
	} {
		_, err := Parse(strings.NewReader(src))
		if err == nil || !strings.Contains(err.Error(), want) {
			t.Errorf("%q: %v", src, err)
		}
	}
}

func TestLoadDefaultsWhenMissing(t *testing.T) {
	dir := t.TempDir()
	s, err := Load(filepath.Join(dir, "nope"))
	if err != nil {
		t.Fatal(err)
	}
	want := map[int]string{1: "builtin:help", 2: "builtin:diff", 3: "builtin:apply", 4: "builtin:judge", 5: "builtin:agents", 6: DefaultExplain, 10: "builtin:stop"}
	for slot := 1; slot <= Slots; slot++ {
		top, ok := s.Top(Target{Slot: slot})
		if want[slot] == "" {
			if ok {
				t.Errorf("slot %d unexpectedly bound to %v", slot, top)
			}
			continue
		}
		if !ok || top.String() != want[slot] {
			t.Errorf("slot %d = %v", slot, top)
		}
	}
	path := filepath.Join(dir, "hooks")
	os.WriteFile(path, []byte("F9 = shell:git status\n"), 0o644)
	s, err = Load(path)
	if err != nil {
		t.Fatal(err)
	}
	if len(s.Targets()) != 1 {
		t.Fatalf("file + defaults mixed: %v", s.Targets())
	}
	os.WriteFile(path, []byte("F9 = nope\n"), 0o644)
	_, err = Load(path)
	if err == nil {
		t.Fatal("bad file accepted")
	}
}

func TestExpandCapsLast(t *testing.T) {
	if Expand("why: {last}", "ls\nerr") != "why: ls\nerr" {
		t.Fatal("simple expand")
	}
	long := strings.Repeat("é", LastCap) // 2 bytes each
	got := Expand("{last}", long)
	if len(got) > LastCap || !strings.HasSuffix(got, "é") || strings.ContainsRune(got, '\uFFFD') {
		t.Fatalf("cap: len %d", len(got))
	}
	if Expand("no placeholder", "x") != "no placeholder" {
		t.Fatal("placeholder-free prompt changed")
	}
}
