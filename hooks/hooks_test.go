package hooks

import (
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
	for in, want := range map[string]string{
		"builtin:nope":   `unknown builtin "nope"`,
		"builtin:":       `unknown builtin ""`,
		"builtin:a\"\tb": `unknown builtin "a\"\tb"`,
		"shell:":         "empty shell command",
		"llm:  ":         "empty prompt",
		"run:ls":         "action must start with builtin:, shell: or llm:",
		"ls":             "action must start with builtin:, shell: or llm:",
	} {
		_, err := ParseAction(in)
		if err == nil || err.Error() != want {
			t.Errorf("%q: %v, want %s", in, err, want)
		}
	}
	a, _ := ParseAction("shell: a=b c ")
	if a.Kind != KindShell || a.Arg != "a=b c" || a.String() != "shell:a=b c" {
		t.Fatalf("%+v", a)
	}
}

func TestStacks(t *testing.T) {
	s := &Set{}
	for _, p := range []struct {
		t Target
		a string
	}{
		{Target{Slot: 3}, "builtin:apply"}, {Target{Slot: 3}, "shell:make test"}, {Target{Slot: 3}, "llm:why did {last} fail"},
		{Target{Event: EventShellFail}, "llm:explain {last}"}, {Target{Event: EventShellFail}, "builtin:last-output"},
	} {
		a, err := ParseAction(p.a)
		if err != nil {
			t.Fatal(err)
		}
		s.Push(p.t, a)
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
		t.Fatal("empty slot fires")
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
