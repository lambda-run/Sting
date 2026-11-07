//go:build linux

package cgroup

import (
	"bufio"
	"bytes"
	"encoding/binary"
	"encoding/hex"
	"errors"
	"net"
	"os"
	"path/filepath"
	"strings"
	"syscall"
	"testing"
)

func vector(t *testing.T, name string) []byte {
	t.Helper()
	text, err := os.ReadFile("../../../spec/vectors/env/dbus/" + name)
	if err != nil {
		t.Fatal(err)
	}
	b, err := hex.DecodeString(strings.ReplaceAll(string(text), "\n", ""))
	if err != nil {
		t.Fatal(err)
	}
	return b
}

func TestVectors(t *testing.T) {
	got := privateStream(1000, 4242, 8<<30)
	want := vector(t, "private.hex")
	if !bytes.Equal(got, want) {
		t.Errorf("private stream differs:\ngot  %x\nwant %x", got, want)
	}
	got = append(authBytes(1000), busCalls(4242, 8<<30)...)
	want = vector(t, "bus.hex")
	if !bytes.Equal(got, want) {
		t.Errorf("bus stream differs:\ngot  %x\nwant %x", got, want)
	}
	if len(addMatchMsg(2)) != 294 || len(startTransientUnitMsg(1, 0, 4242, 8<<30)) != 360 {
		t.Errorf("AddMatch %d bytes, StartTransientUnit %d bytes", len(addMatchMsg(2)), len(startTransientUnitMsg(1, 0, 4242, 8<<30)))
	}
}

// tenc builds server messages in either byte order.
type tenc struct {
	b     []byte
	order binary.ByteOrder
}

func appendU32(order binary.ByteOrder, b []byte, v uint32) []byte {
	b = append(b, 0, 0, 0, 0)
	order.PutUint32(b[len(b)-4:], v)
	return b
}

func (e *tenc) pad(n int) {
	for len(e.b)%n != 0 {
		e.b = append(e.b, 0)
	}
}

func (e *tenc) u32(v uint32) {
	e.pad(4)
	e.b = appendU32(e.order, e.b, v)
}

func (e *tenc) str(s string) {
	e.u32(uint32(len(s)))
	e.b = append(append(e.b, s...), 0)
}

func (e *tenc) sig(s string) { e.b = append(append(append(e.b, byte(len(s))), s...), 0) }

type tfield struct {
	code byte
	sig  string
	str  string
	u    uint32
}

func serverMsg(order binary.ByteOrder, typ byte, serial uint32, fields []tfield, body func(*tenc)) []byte {
	var be tenc
	be.order = order
	if body != nil {
		body(&be)
	}
	e := tenc{order: order}
	mark := byte('l')
	if order == binary.BigEndian {
		mark = 'B'
	}
	e.b = append(e.b, mark, typ, 0, 1)
	e.b = appendU32(order, e.b, uint32(len(be.b)))
	e.b = appendU32(order, e.b, serial)
	e.b = appendU32(order, e.b, 0)
	start := len(e.b)
	for _, f := range fields {
		e.pad(8)
		e.b = append(e.b, f.code)
		e.sig(f.sig)
		switch f.sig {
		case "u":
			e.u32(f.u)
		case "g":
			e.sig(f.str)
		case "as":
			// An unknown field type to skip: array of two strings.
			e.u32(0)
			at := len(e.b) - 4
			s0 := len(e.b)
			e.str("x")
			e.str("yz")
			order.PutUint32(e.b[at:], uint32(len(e.b)-s0))
		default:
			e.str(f.str)
		}
	}
	order.PutUint32(e.b[12:], uint32(len(e.b)-start))
	e.pad(8)
	return append(e.b, be.b...)
}

func reply(order binary.ByteOrder, serial, to uint32, job string) []byte {
	return serverMsg(order, msgReturn, serial, []tfield{{code: fieldReplySerial, sig: "u", u: to}, {code: 7, sig: "s", str: systemdName}, {code: fieldSignature, sig: "g", str: "o"}},
		func(e *tenc) { e.str(job) })
}

func errReply(serial, to uint32, name, text string) []byte {
	return serverMsg(binary.LittleEndian, msgError, serial, []tfield{{code: fieldErrorName, sig: "s", str: name}, {code: fieldReplySerial, sig: "u", u: to}, {code: fieldSignature, sig: "g", str: "s"}},
		func(e *tenc) { e.str(text) })
}

func jobRemoved(order binary.ByteOrder, serial uint32, job, unit, result string) []byte {
	return serverMsg(order, msgSignal, serial, []tfield{
		{code: fieldPath, sig: "o", str: systemdPath},
		{code: fieldInterface, sig: "s", str: managerIface},
		{code: fieldMember, sig: "s", str: "JobRemoved"},
		{code: 42, sig: "as"},
		{code: fieldSignature, sig: "g", str: "uoss"},
	}, func(e *tenc) {
		e.u32(7)
		e.str(job)
		e.str(unit)
		e.str(result)
	})
}

func jobNew(serial uint32, job string) []byte {
	return serverMsg(binary.LittleEndian, msgSignal, serial, []tfield{
		{code: fieldPath, sig: "o", str: systemdPath},
		{code: fieldInterface, sig: "s", str: managerIface},
		{code: fieldMember, sig: "s", str: "JobNew"},
		{code: fieldSignature, sig: "g", str: "uos"},
	}, func(e *tenc) {
		e.u32(7)
		e.str(job)
		e.str("sting-4242.scope")
	})
}

func TestReadMsg(t *testing.T) {
	for _, order := range []binary.ByteOrder{binary.LittleEndian, binary.BigEndian} {
		r := bufio.NewReader(bytes.NewReader(append(reply(order, 5, 1, "/org/freedesktop/systemd1/job/7"), jobRemoved(order, 6, "/org/freedesktop/systemd1/job/7", "sting-4242.scope", "done")...)))
		m, err := readMsg(r)
		if err != nil {
			t.Fatal(err)
		}
		a, ok := m.args("o")
		if m.typ != msgReturn || m.serial != 5 || m.replySerial != 1 || !ok || a[0] != "/org/freedesktop/systemd1/job/7" {
			t.Fatalf("%v: reply %+v %q", order, m, a)
		}
		m, err = readMsg(r)
		if err != nil {
			t.Fatal(err)
		}
		a, ok = m.args("uoss")
		if m.typ != msgSignal || m.member != "JobRemoved" || m.iface != managerIface || m.path != systemdPath || !ok ||
			strings.Join(a, " ") != "7 /org/freedesktop/systemd1/job/7 sting-4242.scope done" {
			t.Fatalf("%v: signal %+v %q", order, m, a)
		}
	}
	m, err := readMsg(bufio.NewReader(bytes.NewReader(errReply(9, 1, "org.freedesktop.systemd1.UnitExists", "Unit sting-4242.scope already exists."))))
	if err != nil || m.typ != msgError || m.errName != "org.freedesktop.systemd1.UnitExists" {
		t.Fatalf("%+v %v", m, err)
	}
	// Truncated and corrupt input.
	full := reply(binary.LittleEndian, 5, 1, "/j")
	_, err = readMsg(bufio.NewReader(bytes.NewReader(full[:len(full)-1])))
	if err == nil {
		t.Error("truncated message accepted")
	}
	bad := append([]byte(nil), full...)
	bad[0] = 'x'
	_, err = readMsg(bufio.NewReader(bytes.NewReader(bad)))
	if err == nil {
		t.Error("bad byte order accepted")
	}
}

// fakeServer answers one connection with the messages of respond, after
// checking that the client wrote want (for the private socket: auth and
// call in one stream; for the bus: auth, then the three calls).
func fakeServer(t *testing.T, c net.Conn, bus bool, respond [][]byte) {
	defer c.Close()
	r := bufio.NewReader(c)
	auth := make([]byte, len(authBytes(1000)))
	_, err := r.Read(auth[:1])
	if err == nil {
		_, err = ioReadFull(r, auth[1:])
	}
	if err != nil || !bytes.Equal(auth, authBytes(1000)) {
		t.Errorf("auth %q %v", auth, err)
		return
	}
	c.Write([]byte("OK 0123456789abcdef0123456789abcdef\r\n"))
	want := startTransientUnitMsg(1, 0, 4242, 8<<30)
	if bus {
		want = busCalls(4242, 8<<30)
	}
	got := make([]byte, len(want))
	_, err = ioReadFull(r, got)
	if err != nil || !bytes.Equal(got, want) {
		t.Errorf("calls %x %v", got, err)
		return
	}
	for _, m := range respond {
		c.Write(m)
	}
}

func ioReadFull(r *bufio.Reader, b []byte) (int, error) {
	n := 0
	for n < len(b) {
		k, err := r.Read(b[n:])
		n += k
		if err != nil {
			return n, err
		}
	}
	return n, nil
}

func converseWith(t *testing.T, bus bool, respond ...[]byte) error {
	t.Helper()
	client, server := net.Pipe()
	go fakeServer(t, server, bus, respond)
	defer client.Close()
	return converse(client, bus, 1000, 4242, 8<<30)
}

func TestConverse(t *testing.T) {
	const job = "/org/freedesktop/systemd1/job/31"
	le := binary.LittleEndian
	err := converseWith(t, false, jobNew(1, job), reply(le, 2, 1, job), jobRemoved(binary.BigEndian, 3, job, "sting-4242.scope", "done"))
	if err != nil {
		t.Errorf("private: %v", err)
	}
	// JobRemoved before the reply, and another job's JobRemoved skipped.
	err = converseWith(t, false, jobRemoved(le, 1, "/x/9", "other.scope", "failed"), jobRemoved(le, 2, job, "sting-4242.scope", "done"), reply(le, 3, 1, job))
	if err != nil {
		t.Errorf("early signal: %v", err)
	}
	err = converseWith(t, false, reply(le, 2, 1, job), jobRemoved(le, 3, job, "sting-4242.scope", "failed"))
	if err == nil || err.Error() != `the scope job ended with "failed"` {
		t.Errorf("failed job: %v", err)
	}
	err = converseWith(t, false, errReply(2, 1, "org.freedesktop.systemd1.UnitExists", "Unit sting-4242.scope already exists."))
	if err == nil || err.Error() != "systemd refused the scope: org.freedesktop.systemd1.UnitExists: Unit sting-4242.scope already exists." {
		t.Errorf("refused: %v", err)
	}
	err = converseWith(t, false, reply(le, 2, 1, job)) // then EOF
	if err == nil || err.Error() != "no systemd user manager" {
		t.Errorf("eof: %v", err)
	}
	hello := reply(le, 1, 1, ":1.42")
	nameAcquired := serverMsg(le, msgSignal, 2, []tfield{{code: fieldMember, sig: "s", str: "NameAcquired"}, {code: fieldSignature, sig: "g", str: "s"}}, func(e *tenc) { e.str(":1.42") })
	addMatch := serverMsg(le, msgReturn, 3, []tfield{{code: fieldReplySerial, sig: "u", u: 2}}, nil)
	err = converseWith(t, true, hello, nameAcquired, addMatch, reply(le, 4, 3, job), jobRemoved(le, 5, job, "sting-4242.scope", "done"))
	if err != nil {
		t.Errorf("bus: %v", err)
	}
	for _, name := range []string{"org.freedesktop.DBus.Error.ServiceUnknown", "org.freedesktop.DBus.Error.NameHasNoOwner"} {
		err = converseWith(t, true, hello, addMatch, errReply(4, 3, name, "The name is not activatable"))
		if err == nil || err.Error() != "the user bus has no systemd user manager" {
			t.Errorf("%s: %v", name, err)
		}
	}
	// Authentication refused: the next socket is tried.
	client, server := net.Pipe()
	go func() {
		bufio.NewReader(server).Read(make([]byte, 1))
		server.Write([]byte("REJECTED EXTERNAL\r\n"))
		server.Close()
	}()
	err = converse(client, false, 1000, 4242, 8<<30)
	if !errors.Is(err, errNoPeer) {
		t.Errorf("rejected: %v", err)
	}
}

func TestStartFallback(t *testing.T) {
	dir := t.TempDir()
	q := scopeRequest{cgroupRoot: Root, runtimeDir: dir, private: dir + "/missing", euid: 1000, pid: 4242, budget: 8 << 30}
	var st syscall.Statfs_t
	if syscall.Statfs(Root, &st) != nil || st.Type != cgroup2Magic {
		t.Skip("no cgroup2 at " + Root)
	}
	err := q.start()
	if err == nil || err.Error() != "no systemd user manager" {
		t.Fatalf("both missing: %v", err)
	}
	if Warning(err.Error()) != "sting: warning: per-sandbox memory limits are unavailable: no systemd user manager; sandboxes are capped only by their tmpfs size and their pages can be swapped to disk" {
		t.Error(Warning(err.Error()))
	}
	l, err := net.Listen("unix", dir+"/b%us")
	if err != nil {
		t.Fatal(err)
	}
	defer l.Close()
	const job = "/org/freedesktop/systemd1/job/1"
	go func() {
		c, err := l.Accept()
		if err != nil {
			return
		}
		le := binary.LittleEndian
		fakeServer(t, c, true, [][]byte{reply(le, 1, 1, ":1.1"), reply(le, 2, 2, ""), reply(le, 3, 3, job), jobRemoved(le, 4, job, "sting-4242.scope", "done")})
	}()
	q.busAddress = "unix:abstract=/x;unix:guid=1,path=" + dir + "/b%25us"
	err = q.start()
	if err != nil {
		t.Fatalf("bus fallback: %v", err)
	}
	q.runtimeDir = ""
	err = q.start()
	if err == nil || err.Error() != "$XDG_RUNTIME_DIR is not set" {
		t.Errorf("no runtime dir: %v", err)
	}
	q.cgroupRoot = dir
	err = q.start()
	if err == nil || err.Error() != "cgroup v2 is not mounted at /sys/fs/cgroup" {
		t.Errorf("no cgroup2: %v", err)
	}
}

func TestBusPath(t *testing.T) {
	for addr, want := range map[string]string{
		"":                          "/run/user/7/bus",
		"unix:path=/run/user/7/bus": "/run/user/7/bus",
		"tcp:host=x;unix:path=/tmp/a%2cb,guid=00": "/tmp/a,b",
	} {
		got := scopeRequest{runtimeDir: "/run/user/7", busAddress: addr}.busPath()
		if got != want {
			t.Errorf("%q: %q", addr, got)
		}
	}
}

// fakeCgroup makes dir look like a delegated scope: the files the kernel
// creates appear on mkdir, rmdir removes the whole directory.
func fakeCgroup(t *testing.T, controllers string) (string, int) {
	t.Helper()
	dir := t.TempDir()
	scope := dir + "/sys/user.slice/sting-1.scope"
	proc := dir + "/proc/77"
	for _, d := range []string{scope, proc} {
		os.MkdirAll(d, 0o755)
	}
	os.WriteFile(proc+"/cgroup", []byte("0::/user.slice/sting-1.scope\n"), 0o644)
	os.WriteFile(scope+"/cgroup.controllers", []byte(controllers+"\n"), 0o644)
	os.WriteFile(scope+"/cgroup.subtree_control", nil, 0o644)
	os.WriteFile(scope+"/memory.current", []byte("123456\n"), 0o644)
	oldProc, oldMkdir, oldRemove := procRoot, afterMkdir, removeDir
	procRoot = dir + "/proc"
	afterMkdir = func(p string) {
		for _, f := range []string{"cgroup.procs", "memory.max", "memory.swap.max", "memory.oom.group", "pids.max", "cgroup.kill"} {
			os.WriteFile(p+"/"+f, nil, 0o644)
		}
		os.WriteFile(p+"/cgroup.events", []byte("populated 0\nfrozen 0\n"), 0o644)
		os.WriteFile(p+"/memory.events", []byte("low 0\nhigh 0\nmax 0\noom 0\noom_kill 0\noom_group_kill 2\n"), 0o644)
	}
	removeDir = func(fd int, name string) error {
		return os.RemoveAll(scope + "/" + name)
	}
	t.Cleanup(func() { procRoot, afterMkdir, removeDir = oldProc, oldMkdir, oldRemove })
	return dir, 77
}

func readText(t *testing.T, p string) string {
	t.Helper()
	b, err := os.ReadFile(p)
	if err != nil {
		t.Fatal(err)
	}
	return string(b)
}

func TestLayout(t *testing.T) {
	dir, pid := fakeCgroup(t, "cpu memory pids")
	tr, err := openTree(dir+"/sys", pid)
	if err != nil {
		t.Fatal(err)
	}
	defer tr.Close()
	d := dir + "/sys/user.slice/sting-1.scope"
	if tr.Path() != d {
		t.Fatal(tr.Path())
	}
	err = tr.EnterTemplate()
	if err != nil {
		t.Fatal(err)
	}
	for f, want := range map[string]string{"template/cgroup.procs": "0", "cgroup.subtree_control": "+memory +pids"} {
		s := readText(t, d+"/"+f)
		if s != want {
			t.Errorf("%s = %q, want %q", f, s, want)
		}
	}
	n, err := tr.MemoryCurrent()
	if n != 123456 || err != nil {
		t.Errorf("memory.current %d %v", n, err)
	}
	l, err := tr.NewLeaf(3, 512<<20)
	if err != nil {
		t.Fatal(err)
	}
	for f, want := range map[string]string{"memory.max": "536870912", "memory.swap.max": "0", "memory.oom.group": "1", "pids.max": "4096"} {
		s := readText(t, d+"/a3/"+f)
		if s != want {
			t.Errorf("%s = %q, want %q", f, s, want)
		}
	}
	if l.FD() < 0 || l.N() != 3 || l.Size() != 512<<20 || l.Path() != d+"/a3" {
		t.Errorf("leaf %+v", l)
	}
	var st syscall.Stat_t
	if syscall.Fstat(l.FD(), &st) != nil || st.Mode&syscall.S_IFMT != syscall.S_IFDIR {
		t.Error("FD is not the leaf directory")
	}
	k, err := l.OOMKilled()
	if k || err != nil {
		t.Errorf("OOMKilled before %v %v", k, err)
	}
	os.WriteFile(d+"/a3/memory.events", []byte("low 0\nhigh 0\nmax 4\noom 1\noom_kill 1\noom_group_kill 3\n"), 0o644)
	k, err = l.OOMKilled()
	if !k || err != nil {
		t.Errorf("OOMKilled after %v %v", k, err)
	}
	if OOMMessage(l.Size()) != "sandbox out of memory (limit 512.0 MiB): every process was killed and its changes are lost" {
		t.Error(OOMMessage(l.Size()))
	}
	err = l.Destroy()
	if err != nil {
		t.Fatal(err)
	}
	_, err = os.Stat(d + "/a3")
	if !os.IsNotExist(err) {
		t.Error("leaf not removed")
	}
	if l.FD() != -1 || l.Destroy() != nil {
		t.Error("second Destroy")
	}
	_, err = tr.NewLeaf(3, 1<<30)
	if err != nil {
		t.Fatal(err)
	}
	_, err = tr.NewLeaf(3, 1<<30)
	if err == nil || err.Error() != "cgroup "+d+"/a3: file exists" {
		t.Errorf("duplicate leaf: %v", err)
	}
}

func TestOpenFailures(t *testing.T) {
	dir, pid := fakeCgroup(t, "pids")
	_, err := openTree(dir+"/sys", pid)
	var u *Unavailable
	if !errors.As(err, &u) || u.Reason != "the memory controller is not delegated" {
		t.Errorf("no memory: %v", err)
	}
	os.WriteFile(dir+"/proc/77/cgroup", []byte("1:name=systemd:/x\n"), 0o644)
	_, err = openTree(dir+"/sys", pid)
	if err == nil || err.Error() != "cgroup v2 is not mounted at /sys/fs/cgroup" {
		t.Errorf("no 0:: line: %v", err)
	}
	_, err = openTree(dir+"/sys", 78)
	if err == nil || err.Error() != filepath.Join(dir, "proc/78/cgroup")+": no such file or directory" {
		t.Errorf("no proc: %v", err)
	}
	os.WriteFile(dir+"/proc/77/cgroup", []byte("0::/gone\n"), 0o644)
	_, err = openTree(dir+"/sys", pid)
	if err == nil || err.Error() != dir+"/sys/gone: no such file or directory" {
		t.Errorf("gone: %v", err)
	}
}
