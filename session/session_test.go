package session

import (
	"bufio"
	"context"
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"testing"
	"time"

	"github.com/lambda-run/Sting/actor"
	"github.com/lambda-run/Sting/types"
)

// start serves a session in a temp dir with a recording "ui" actor; local
// is the in-process terminal's principal ("" = headless).
func start(t *testing.T, local ...string) (*actor.System, string, chan types.Envelope) {
	t.Helper()
	sys := actor.NewSystem()
	got := make(chan types.Envelope, 64)
	_, err := sys.Spawn(DefaultTarget, func() actor.Handler {
		return actor.HandlerFunc(func(c *actor.Context, env types.Envelope) { got <- env })
	}, actor.Options{})
	if err != nil {
		t.Fatal(err)
	}
	dir, err := os.MkdirTemp("", "sting-sess-")
	if err != nil {
		t.Fatal(err)
	}
	path := filepath.Join(dir, "s", "test.sock")
	ctx, cancel := context.WithCancel(context.Background())
	served := make(chan error, 1)
	go func() { served <- Serve(ctx, sys, path, "test", "/work", strings.Join(local, "")) }()
	t.Cleanup(func() {
		cancel()
		err := <-served
		if err != nil {
			t.Errorf("Serve: %v", err)
		}
		sys.Close()
		os.RemoveAll(dir)
	})
	deadline := time.Now().Add(5 * time.Second)
	for {
		_, err := os.Stat(path)
		if err == nil {
			break
		}
		if time.Now().After(deadline) {
			t.Fatal("socket never appeared")
		}
		time.Sleep(time.Millisecond)
	}
	return sys, path, got
}

func dial(t *testing.T, path, principal string) (*Client, types.Welcome) {
	t.Helper()
	c, w, err := Dial(path, types.Hello{Principal: principal, Client: "test"})
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { c.Close() })
	return c, w
}

// next returns the next envelope of kind k, skipping others.
func next(t *testing.T, c *Client, k types.Kind) types.Envelope {
	t.Helper()
	for {
		env, err := c.Recv()
		if err != nil {
			t.Fatalf("waiting for %s: %v", k, err)
		}
		if env.Kind == k {
			return env
		}
	}
}

func TestHandshakeMembersAndBroadcast(t *testing.T) {
	sys, path, _ := start(t)
	a, wa := dial(t, path, "human:alice")
	if wa.Session != "test" || wa.Cwd != "/work" || len(wa.Members) != 1 || wa.Members[0].Principal != "human:alice" {
		t.Fatalf("welcome %+v", wa)
	}
	b, wb := dial(t, path, "agent:bob")
	if len(wb.Members) != 2 {
		t.Fatalf("second welcome members %+v", wb.Members)
	}
	joined := next(t, a, types.KindMember).Body.(types.MemberEvent)
	if joined.Member.Principal != "human:alice" || !joined.Joined {
		t.Fatalf("alice sees %+v first", joined)
	}
	joined = next(t, a, types.KindMember).Body.(types.MemberEvent)
	if joined.Member.Principal != "agent:bob" || !joined.Joined {
		t.Fatalf("alice sees %+v", joined)
	}
	sys.Publish(types.New(types.Address{Actor: "agent1"}, types.Address{}, "", types.Delta{Channel: types.ChannelText, Text: "hi"}))
	for _, c := range []*Client{a, b} {
		d := next(t, c, types.KindDelta).Body.(types.Delta)
		if d.Text != "hi" {
			t.Fatalf("delta %q", d.Text)
		}
	}
	b.Close()
	left := next(t, a, types.KindMember).Body.(types.MemberEvent)
	if left.Member.Principal != "agent:bob" || left.Joined {
		t.Fatalf("leave event %+v", left)
	}
}

// A principal already in the session (a member or the local terminal) gets
// the first free "#N" suffix; the assigned one stamps everything sent.
func TestDuplicatePrincipalsGetSuffix(t *testing.T) {
	_, path, got := start(t, "human:ana")
	a, wa := dial(t, path, "human:ana")
	if wa.Principal != "human:ana#2" || len(wa.Members) != 2 || wa.Members[0] != (types.Member{Principal: "human:ana", Client: "sting/tty"}) {
		t.Fatalf("first welcome %+v", wa)
	}
	_, wb := dial(t, path, "human:ana")
	if wb.Principal != "human:ana#3" {
		t.Fatalf("second welcome principal %q", wb.Principal)
	}
	_, wc := dial(t, path, "human:bob")
	if wc.Principal != "human:bob" {
		t.Fatalf("free principal changed to %q", wc.Principal)
	}
	err := a.Send(types.New(types.Address{Actor: "human:ana"}, types.Address{}, "", types.Input{Text: "ls"}))
	if err != nil {
		t.Fatal(err)
	}
	for env := range got {
		if env.Kind == types.KindInput {
			if env.Principal != "human:ana#2" || env.From.Actor != "human:ana#2" {
				t.Fatalf("input stamped %q from %q", env.Principal, env.From.Actor)
			}
			break
		}
	}
	a.Close()
	// After ana#2 leaves its suffix is free again.
	_, wd := dial(t, path, "human:ana")
	deadline := time.Now().Add(5 * time.Second)
	for wd.Principal != "human:ana#2" && time.Now().Before(deadline) {
		time.Sleep(10 * time.Millisecond)
		_, wd = dial(t, path, "human:ana")
	}
	if wd.Principal != "human:ana#2" {
		t.Fatalf("freed suffix not reused: %q", wd.Principal)
	}
}

func TestPrincipalStampingAndRouting(t *testing.T) {
	sys, path, got := start(t)
	var rec chan types.Envelope = make(chan types.Envelope, 4)
	_, err := sys.Spawn("agent1", func() actor.Handler {
		return actor.HandlerFunc(func(c *actor.Context, env types.Envelope) { rec <- env })
	}, actor.Options{})
	if err != nil {
		t.Fatal(err)
	}
	a, _ := dial(t, path, "human:alice")
	forged := types.New(types.Address{Actor: "agent1"}, types.Address{}, "", types.Input{Text: "ls"})
	forged.Principal = "human:root"
	err = a.Send(forged)
	if err != nil {
		t.Fatal(err)
	}
	env := <-got
	if env.Principal != "human:alice" || env.From.Actor != "human:alice" || env.To.Actor != DefaultTarget {
		t.Fatalf("not stamped/routed: %+v", env)
	}
	err = a.Send(types.New(types.Address{}, types.Address{Actor: "agent1"}, "", types.Ask{Text: "do it"}))
	if err != nil {
		t.Fatal(err)
	}
	env = <-rec
	if env.Principal != "human:alice" || env.Kind != types.KindAsk {
		t.Fatalf("addressed envelope %+v", env)
	}
	err = a.Send(types.New(types.Address{}, types.Address{}, "", types.Delta{Text: "fake model output"}))
	if err != nil {
		t.Fatal(err)
	}
	e := next(t, a, types.KindError).Body.(types.Error)
	if e.Code != "denied" {
		t.Fatalf("output kinds must be refused: %+v", e)
	}
	err = a.Send(types.New(types.Address{}, types.Address{Actor: "nobody"}, "", types.Ask{Text: "x"}))
	if err != nil {
		t.Fatal(err)
	}
	e = next(t, a, types.KindError).Body.(types.Error)
	if e.Code != "no_actor" {
		t.Fatalf("missing actor: %+v", e)
	}
	_, err = a.conn.Write([]byte("{not json}\n"))
	if err != nil {
		t.Fatal(err)
	}
	e = next(t, a, types.KindError).Body.(types.Error)
	if e.Code != "bad_envelope" {
		t.Fatalf("bad line: %+v", e)
	}
}

func TestBadHelloRefused(t *testing.T) {
	_, path, _ := start(t)
	for _, p := range []string{"root", "human:", "robot:x", "human:a\x01"} {
		_, _, err := Dial(path, types.Hello{Principal: p})
		if err == nil || !strings.Contains(err.Error(), "bad_hello") {
			t.Fatalf("principal %q: %v", p, err)
		}
	}
	conn, err := net.Dial("unix", path)
	if err != nil {
		t.Fatal(err)
	}
	defer conn.Close()
	line, _ := types.Encode(types.New(types.Address{}, types.Address{}, "", types.Input{Text: "skip hello"}))
	conn.Write(line)
	env, err := ReadEnvelope(bufio.NewReader(conn))
	if err != nil {
		t.Fatal(err)
	}
	e, ok := env.Body.(types.Error)
	if !ok || e.Code != "bad_hello" {
		t.Fatalf("got %+v", env)
	}
}

func TestSlowConsumerDisconnected(t *testing.T) {
	old := queueLen
	queueLen, slowGrace = 16, time.Minute
	defer func() { queueLen, slowGrace = old, 2*time.Second }()
	sys, path, _ := start(t)
	slow, _ := dial(t, path, "human:slow")
	fast, _ := dial(t, path, "human:fast")

	payload := strings.Repeat("x", 4096)
	const total = 2000
	for i := range total {
		sys.Publish(types.New(types.Address{Actor: "pty"}, types.Address{}, types.ID(rune('a'+i%26)), types.Delta{Text: payload}))
		next(t, fast, types.KindDelta) // pace on the fast member only
	}
	// The slow member reads now: a prefix of the stream, the reason, EOF.
	deltas := 0
	var last types.Envelope
	for {
		env, err := slow.Recv()
		if errors.Is(err, io.EOF) {
			break
		}
		if err != nil {
			t.Fatalf("slow client: %v", err)
		}
		if env.Kind == types.KindDelta {
			deltas++
		}
		last = env
	}
	e, ok := last.Body.(types.Error)
	if !ok || e.Code != "slow_consumer" {
		t.Fatalf("last envelope %+v, want error{slow_consumer}", last)
	}
	if deltas == 0 || deltas >= total {
		t.Fatalf("slow member got %d of %d deltas", deltas, total)
	}
	// The fast member was never affected and still works.
	sys.Publish(types.New(types.Address{Actor: "pty"}, types.Address{}, "", types.Delta{Text: "after"}))
	for {
		d := next(t, fast, types.KindDelta).Body.(types.Delta)
		if d.Text == "after" {
			break
		}
	}
}

func TestForeignUIDRefused(t *testing.T) {
	err := Authorize(1001, 1000)
	if err == nil || !strings.Contains(err.Error(), "1001") {
		t.Fatalf("foreign uid accepted: %v", err)
	}
	if Authorize(1000, 1000) != nil {
		t.Fatal("owner refused")
	}
	// PeerCred reports this process's uid and pid for a local connection.
	dir := t.TempDir()
	ln, err := net.ListenUnix("unix", &net.UnixAddr{Name: filepath.Join(dir, "p.sock"), Net: "unix"})
	if err != nil {
		t.Fatal(err)
	}
	defer ln.Close()
	go func() {
		c, err := net.Dial("unix", filepath.Join(dir, "p.sock"))
		if err == nil {
			time.Sleep(100 * time.Millisecond)
			c.Close()
		}
	}()
	conn, err := ln.AcceptUnix()
	if err != nil {
		t.Fatal(err)
	}
	defer conn.Close()
	peer, err := PeerCred(conn)
	if err != nil {
		t.Fatal(err)
	}
	defer peer.Close()
	if peer.UID != uint32(os.Getuid()) || peer.PID != int32(os.Getpid()) {
		t.Fatalf("peer %+v, want uid %d pid %d", peer, os.Getuid(), os.Getpid())
	}
}

func TestSameNamespace(t *testing.T) {
	own := "user:[4026531837]"
	cases := []struct {
		pid   int32
		ns    string
		nsErr error
		want  string
	}{
		{42, own, nil, ""},
		{42, "user:[4026532999]", nil, "is in user namespace user:[4026532999]"},
		{42, "", os.ErrPermission, "cannot read its user namespace"},
		{0, own, nil, "not visible"},
	}
	for _, c := range cases {
		err := SameNamespace(c.pid, c.ns, c.nsErr, own)
		if c.want == "" && err != nil || c.want != "" && (err == nil || !strings.Contains(err.Error(), c.want)) {
			t.Errorf("pid %d ns %q err %v: got %v, want %q", c.pid, c.ns, c.nsErr, err, c.want)
		}
	}
}

// dialEnv makes the test binary act as a session client (see TestMain).
const dialEnv = "STING_SESSION_TEST_DIAL"

func TestMain(m *testing.M) {
	path := os.Getenv(dialEnv)
	if path == "" {
		os.Exit(m.Run())
	}
	c, w, err := Dial(path, types.Hello{Principal: "agent:child", Client: "test"})
	if err != nil {
		fmt.Println(err)
		os.Exit(3)
	}
	c.Close()
	fmt.Println("welcome", w.Session)
	os.Exit(0)
}

// TestForeignUserNamespaceRefused connects from two child processes with
// the same uid: one in the session's user namespace (accepted) and one in
// a fresh user namespace made by `unshare -Ur` (refused), the position a
// sandboxed agent is in.
func TestForeignUserNamespaceRefused(t *testing.T) {
	probe, err := exec.Command("unshare", "-Ur", "true").CombinedOutput()
	if err != nil {
		t.Skipf("unprivileged user namespaces unavailable: %v %s", err, probe)
	}
	_, path, _ := start(t)
	run := func(argv ...string) (string, error) {
		cmd := exec.Command(argv[0], argv[1:]...)
		cmd.Env = append(os.Environ(), dialEnv+"="+path)
		out, err := cmd.CombinedOutput()
		return strings.TrimSpace(string(out)), err
	}
	out, err := run(os.Args[0])
	if err != nil || out != "welcome test" {
		t.Fatalf("same-namespace client: %v: %s", err, out)
	}
	out, err = run("unshare", "-Ur", os.Args[0])
	if err == nil || !strings.Contains(out, "refused: foreign_namespace") || !strings.Contains(out, "is in user namespace") {
		t.Fatalf("foreign-namespace client: %v: %s", err, out)
	}
}

func TestSocketDirAndStaleSocket(t *testing.T) {
	t.Setenv("XDG_RUNTIME_DIR", "/run/user/test")
	if SocketPath("main") != "/run/user/test/sting/main.sock" {
		t.Fatal(SocketPath("main"))
	}
	t.Setenv("XDG_RUNTIME_DIR", "")
	want := filepath.Join(os.TempDir(), "sting-"+strconv.Itoa(os.Getuid()), "main.sock")
	if SocketPath("main") != want {
		t.Fatal(SocketPath("main"))
	}
	dir := t.TempDir()
	open := filepath.Join(dir, "open")
	err := os.Mkdir(open, 0o755)
	if err != nil {
		t.Fatal(err)
	}
	_, err = listen(filepath.Join(open, "x.sock"))
	if err == nil {
		t.Fatal("group/other-accessible socket directory accepted")
	}
	priv := filepath.Join(dir, "priv")
	stale := filepath.Join(priv, "x.sock")
	ln, err := listen(stale)
	if err != nil {
		t.Fatal(err)
	}
	ln.SetUnlinkOnClose(false)
	ln.Close()
	ln, err = listen(stale)
	if err != nil {
		t.Fatalf("stale socket not replaced: %v", err)
	}
	defer ln.Close()
	_, err = listen(stale)
	if err == nil {
		t.Fatal("live socket replaced")
	}
}
