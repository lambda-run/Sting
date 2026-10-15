package main

import (
	"slices"
	"testing"
)

func TestParseTerminal(t *testing.T) {
	cases := []struct {
		args []string
		want termOpts
		bad  string
		err  string
	}{
		{args: nil},
		{args: []string{"--session", "s", "--model=anthropic/x", "--no-sandbox", "--no-net"},
			want: termOpts{session: "s", model: "anthropic/x", noSandbox: true, noNet: true}},
		{args: []string{"-li", "--noprofile", "--norc", "--rcfile", "f"},
			want: termOpts{login: true, interactive: true, noProfile: true, noRC: true, rcFile: "f"}},
		{args: []string{"--login", "-i", "--init-file", "g"}, want: termOpts{login: true, interactive: true, rcFile: "g"}},
		{args: []string{"-l", "-c", "x"}, want: termOpts{login: true}, bad: "-c"},
		{args: []string{"-lx"}, bad: "-lx"},
		{args: []string{"-"}, bad: "-"},
		{args: []string{"script"}, bad: "script"},
		{args: []string{"--rcfile"}, bad: "--rcfile"},
		{args: []string{"--model"}, err: "flag needs an argument: --model"},
		{args: []string{"-i", "--session"}, want: termOpts{interactive: true}, err: "flag needs an argument: --session"},
	}
	for _, c := range cases {
		got, bad, err := parseTerminal(c.args)
		msg := ""
		if err != nil {
			msg = err.Error()
		}
		if got != c.want || bad != c.bad || msg != c.err {
			t.Errorf("%q: got %+v bad %q err %q; want %+v bad %q err %q", c.args, got, bad, msg, c.want, c.bad, c.err)
		}
	}
}

func TestFirstTerminalOnly(t *testing.T) {
	cases := []struct {
		args []string
		want string
	}{
		{[]string{"--model", "m", "-c", "x"}, "--model"},
		{[]string{"-x", "--no-net", "-c", "x"}, "--no-net"},
		{[]string{"-c", "x", "--model"}, ""},
		{[]string{"script", "--model", "m"}, ""},
		{[]string{"-o", "--model", "-c", "x"}, ""}, // -o's value
		{[]string{"-eo", "pipefail", "--session=s"}, "--session"},
		{[]string{"+O", "extglob", "--no-sandbox"}, "--no-sandbox"},
		{[]string{"--rcfile", "--model", "-i"}, ""},
		{[]string{"--", "--model"}, ""},
		{[]string{"-", "--model"}, ""},
		{[]string{"", "--model"}, ""},
		{[]string{"--norc", "--model=x"}, "--model"},
	}
	for _, c := range cases {
		got := firstTerminalOnly(c.args)
		if got != c.want {
			t.Errorf("%q: got %q want %q", c.args, got, c.want)
		}
	}
}

func TestStripTerminalOnly(t *testing.T) {
	got := stripTerminalOnly([]string{"--model", "m", "-l", "--session=s", "--rcfile", "--no-net", "--no-sandbox", "--norc"})
	want := []string{"-l", "--rcfile", "--no-net", "--norc"}
	if !slices.Equal(got, want) {
		t.Fatalf("got %q want %q", got, want)
	}
}

func TestCheckModel(t *testing.T) {
	err := checkModel("x")
	if err == nil || err.Error() != `model "x" is not provider/<id>` {
		t.Fatalf("got %v", err)
	}
	err = checkModel("openai/gpt-5")
	if err != nil {
		t.Fatal(err)
	}
	err = checkModel("amazon-bedrock-custom-provider/organization/model")
	if err != nil {
		t.Fatal(err)
	}
	err = checkModel("openai/gpt-5.5 # not a comment")
	if err != nil {
		t.Fatal(err)
	}
}
