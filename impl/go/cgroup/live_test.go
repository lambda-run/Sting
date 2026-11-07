//go:build linux

package cgroup

import (
	"bufio"
	"fmt"
	"os"
	"os/exec"
	"strconv"
	"strings"
	"syscall"
	"testing"
	"time"
)

// The live tests talk to the real systemd user manager and are run only
// with STING_CGROUP_LIVE=1: go test -v -run Live ./cgroup

func live(t *testing.T) {
	if os.Getenv("STING_CGROUP_LIVE") != "1" {
		t.Skip("STING_CGROUP_LIVE=1 runs the live checks")
	}
}

// TestLiveTemplateHelper is the template when started by TestLiveScope:
// a process in its own user namespace (uid 0) that moves itself into
// D/template and starts processes into leaves whose fds it receives on
// fd 3.
func TestLiveTemplateHelper(t *testing.T) {
	if os.Getenv("STING_CGROUP_TEMPLATE") != "1" {
		t.Skip("helper")
	}
	sock := os.NewFile(3, "control")
	in := bufio.NewReader(sock)
	say := func(f string, a ...any) { fmt.Fprintf(sock, f+"\n", a...) }
	line, _ := in.ReadString('\n')
	if line != "go\n" {
		os.Exit(2)
	}
	start := time.Now()
	tr, err := Open(os.Getpid())
	if err != nil {
		say("error %v", err)
		os.Exit(1)
	}
	err = tr.EnterTemplate()
	if err != nil {
		say("error %v", err)
		os.Exit(1)
	}
	say("entered %d us uid %d", time.Since(start).Microseconds(), os.Getuid())
	for {
		buf := make([]byte, 256)
		oob := make([]byte, syscall.CmsgSpace(4))
		n, oobn, _, _, err := syscall.Recvmsg(3, buf, oob, 0)
		if err != nil || n == 0 {
			os.Exit(0)
		}
		cmd := strings.TrimSpace(string(buf[:n]))
		msgs, _ := syscall.ParseSocketControlMessage(oob[:oobn])
		fds, _ := syscall.ParseUnixRights(&msgs[0])
		script := "sleep 1000"
		if cmd == "oom" {
			script = "mount -t tmpfs -o size=1g t /tmp && echo mounted && head -c 512M /dev/zero > /tmp/f; echo survived"
		}
		var ws syscall.WaitStatus
		pid, err := syscall.ForkExec("/bin/sh", []string{"sh", "-c", script}, &syscall.ProcAttr{
			Env:   []string{"PATH=/usr/bin:/bin"},
			Files: []uintptr{0, 2, 2},
			Sys:   &syscall.SysProcAttr{Cloneflags: syscall.CLONE_NEWNS | syscall.CLONE_NEWPID, UseCgroupFD: true, CgroupFD: fds[0]},
		})
		syscall.Close(fds[0])
		if err != nil {
			say("error %v", err)
			continue
		}
		cg, _ := os.ReadFile("/proc/" + strconv.Itoa(pid) + "/cgroup")
		say("started %d in %s", pid, strings.TrimSpace(string(cg)))
		syscall.Wait4(pid, &ws, 0, nil)
		say("exited signaled=%v signal=%v status=%d", ws.Signaled(), ws.Signal(), ws.ExitStatus())
	}
}

func TestLiveScope(t *testing.T) {
	live(t)
	pair, err := syscall.Socketpair(syscall.AF_UNIX, syscall.SOCK_SEQPACKET|syscall.SOCK_CLOEXEC, 0)
	if err != nil {
		t.Fatal(err)
	}
	child := os.NewFile(uintptr(pair[1]), "child")
	helper := exec.Command(os.Args[0], "-test.run=^TestLiveTemplateHelper$", "-test.v")
	helper.Env = append(os.Environ(), "STING_CGROUP_TEMPLATE=1")
	helper.ExtraFiles = []*os.File{child}
	helper.Stderr = os.Stderr
	helper.SysProcAttr = &syscall.SysProcAttr{
		Cloneflags:  syscall.CLONE_NEWUSER,
		UidMappings: []syscall.SysProcIDMap{{ContainerID: 0, HostID: os.Getuid(), Size: 1}},
		GidMappings: []syscall.SysProcIDMap{{ContainerID: 0, HostID: os.Getgid(), Size: 1}},
	}
	err = helper.Start()
	if err != nil {
		t.Fatal(err)
	}
	child.Close()
	defer helper.Process.Kill()
	ctl := pair[0]
	in := bufio.NewReader(os.NewFile(uintptr(ctl), "ctl"))
	expect := func(prefix string) string {
		t.Helper()
		line, err := in.ReadString('\n')
		if err != nil || !strings.HasPrefix(line, prefix) {
			t.Fatalf("helper said %q (%v), want %s", line, err, prefix)
		}
		return strings.TrimSpace(line)
	}
	send := func(cmd string, fd int) {
		t.Helper()
		err := syscall.Sendmsg(ctl, []byte(cmd), syscall.UnixRights(fd), nil, 0)
		if err != nil {
			t.Fatal(err)
		}
	}

	const budget = 1 << 30
	pid := helper.Process.Pid
	start := time.Now()
	err = StartScope(pid, budget)
	scopeTime := time.Since(start)
	if err != nil {
		t.Fatal(Warning(err.Error()))
	}
	t.Logf("StartScope(%d, 1 GiB) over %s/systemd/private: %v", pid, os.Getenv("XDG_RUNTIME_DIR"), scopeTime)
	tr, err := Open(pid)
	if err != nil {
		t.Fatal(err)
	}
	defer tr.Close()
	t.Logf("D = %s", tr.Path())
	for _, f := range []string{"memory.max", "memory.swap.max", "cgroup.controllers"} {
		b, _ := os.ReadFile(tr.Path() + "/" + f)
		t.Logf("scope %s = %s", f, strings.TrimSpace(string(b)))
	}
	b, _ := os.ReadFile(tr.Path() + "/memory.max")
	if strings.TrimSpace(string(b)) != strconv.Itoa(budget) {
		t.Errorf("scope memory.max %q", b)
	}
	b, _ = os.ReadFile(tr.Path() + "/memory.swap.max")
	if strings.TrimSpace(string(b)) != "0" {
		t.Errorf("scope memory.swap.max %q", b)
	}
	_, err = syscall.Write(ctl, []byte("go\n"))
	if err != nil {
		t.Fatal(err)
	}
	t.Logf("template: %s", expect("entered"))
	b, _ = os.ReadFile(tr.Path() + "/cgroup.subtree_control")
	t.Logf("D/cgroup.subtree_control = %s; D/template/cgroup.procs = %s", strings.TrimSpace(string(b)), strings.TrimSpace(readFile(tr.Path()+"/template/cgroup.procs")))

	// Per-leaf setup cost, and how much of it is the kernel's mkdir.
	start = time.Now()
	for i := range 50 {
		err = syscall.Mkdirat(tr.fd, "m"+strconv.Itoa(i), 0o755)
		if err != nil {
			t.Fatal(err)
		}
	}
	mkdirs := time.Since(start) / 50
	for i := range 50 {
		removeDir(tr.fd, "m"+strconv.Itoa(i))
	}
	t.Logf("bare mkdir of a cgroup: %v per directory", mkdirs)
	const n = 50
	leaves := make([]*Leaf, 0, n)
	start = time.Now()
	for i := range n {
		l, err := tr.NewLeaf(100+i, 256<<20)
		if err != nil {
			t.Fatal(err)
		}
		leaves = append(leaves, l)
	}
	setup := time.Since(start)
	start = time.Now()
	for _, l := range leaves {
		err = l.Destroy()
		if err != nil {
			t.Fatal(err)
		}
	}
	t.Logf("NewLeaf: %v per leaf; Destroy (empty leaf): %v per leaf (%d leaves)", setup/n, time.Since(start)/n, n)

	// OOM: 64 MiB leaf, the sandbox writes 512 MiB into its own tmpfs.
	const size = 64 << 20
	l, err := tr.NewLeaf(1, size)
	if err != nil {
		t.Fatal(err)
	}
	for _, f := range []string{"memory.max", "memory.swap.max", "memory.oom.group", "pids.max"} {
		t.Logf("a1/%s = %s", f, strings.TrimSpace(readFile(l.Path()+"/"+f)))
	}
	fired := make(chan time.Time, 1)
	err = l.WatchOOM(func() { fired <- time.Now() })
	if err != nil {
		t.Fatal(err)
	}
	send("oom", l.FD())
	t.Logf("sandbox: %s", expect("started"))
	t.Logf("sandbox: %s", expect("exited"))
	select {
	case <-fired:
	case <-time.After(5 * time.Second):
		t.Fatal("WatchOOM did not fire")
	}
	killed, err := l.OOMKilled()
	if err != nil || !killed {
		t.Fatalf("OOMKilled %v %v", killed, err)
	}
	t.Logf("a1/memory.events: %s", strings.ReplaceAll(strings.TrimSpace(readFile(l.Path()+"/memory.events")), "\n", ", "))
	t.Logf("reported: %s", OOMMessage(l.Size()))
	err = l.Destroy()
	if err != nil {
		t.Fatal(err)
	}

	// cgroup.kill teardown of a running sandbox.
	l, err = tr.NewLeaf(2, size)
	if err != nil {
		t.Fatal(err)
	}
	send("sleep", l.FD())
	t.Logf("sandbox: %s", expect("started"))
	t.Logf("a2/cgroup.events before: %s", strings.ReplaceAll(strings.TrimSpace(readFile(l.Path()+"/cgroup.events")), "\n", ", "))
	path := l.Path()
	start = time.Now()
	err = l.Destroy()
	if err != nil {
		t.Fatal(err)
	}
	t.Logf("Destroy of a running sandbox: %v", time.Since(start))
	t.Logf("sandbox: %s", expect("exited"))
	_, err = os.Stat(path)
	if !os.IsNotExist(err) {
		t.Errorf("%s still exists", path)
	}
	syscall.Close(ctl)
	helper.Wait()
}

func readFile(p string) string {
	b, err := os.ReadFile(p)
	if err != nil {
		return err.Error()
	}
	return string(b)
}

// TestLiveFallback points the private socket at a missing path: the user
// bus is used; then both are missing.
func TestLiveFallback(t *testing.T) {
	live(t)
	sleep := exec.Command("sleep", "60")
	err := sleep.Start()
	if err != nil {
		t.Fatal(err)
	}
	defer sleep.Process.Kill()
	q := scopeRequest{
		cgroupRoot: Root,
		runtimeDir: os.Getenv("XDG_RUNTIME_DIR"),
		busAddress: os.Getenv("DBUS_SESSION_BUS_ADDRESS"),
		private:    "/nonexistent/systemd/private",
		euid:       os.Geteuid(),
		pid:        sleep.Process.Pid,
		budget:     512 << 20,
	}
	start := time.Now()
	err = q.start()
	if err != nil {
		t.Fatal(Warning(err.Error()))
	}
	t.Logf("StartScope over the user bus %s (private socket %s missing): %v", q.busPath(), q.private, time.Since(start))
	tr, err := Open(sleep.Process.Pid)
	if err != nil {
		t.Fatal(err)
	}
	t.Logf("D = %s, memory.max = %s, memory.swap.max = %s", tr.Path(), strings.TrimSpace(readFile(tr.Path()+"/memory.max")), strings.TrimSpace(readFile(tr.Path()+"/memory.swap.max")))
	tr.Close()

	err = q.start()
	t.Logf("same unit again: %v", err)
	q.busAddress = "unix:path=/nonexistent/bus"
	err = q.start()
	if err == nil {
		t.Fatal("no error without sockets")
	}
	t.Logf("both missing: %s", Warning(err.Error()))
}
