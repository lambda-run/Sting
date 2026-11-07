//go:build linux

package cgroup

import (
	"bytes"
	"errors"
	"os"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"unsafe"

	"github.com/lambda-run/Sting/env/store"
)

// PidsMax is every sandbox leaf's pids.max.
const PidsMax = 4096

// Tree is the scope's cgroup directory D, held as an open directory so
// that every operation is relative to it (the template has no /sys after
// pivot_root).
type Tree struct {
	fd   int
	path string
}

// Leaf is the cgroup D/a<N> of one sandbox.
type Leaf struct {
	tree   *Tree
	n      int
	size   uint64
	fd     int // the leaf directory, for SysProcAttr.CgroupFD
	events int // memory.events, read with pread
	base   uint64
}

// Test seams: what the kernel adds to a new cgroup directory, and rmdir.
var (
	afterMkdir = func(string) {}
	removeDir  = func(dirfd int, name string) error {
		p, err := syscall.BytePtrFromString(name)
		if err != nil {
			return err
		}
		_, _, errno := syscall.Syscall(syscall.SYS_UNLINKAT, uintptr(dirfd), uintptr(unsafe.Pointer(p)), 0x200) // AT_REMOVEDIR
		if errno != 0 {
			return errno
		}
		return nil
	}
	procRoot = "/proc"
)

// Open opens D = /sys/fs/cgroup + the 0:: line of /proc/<pid>/cgroup.
// Failures are *Unavailable; a D without the memory controller in
// cgroup.controllers is "the memory controller is not delegated".
func Open(pid int) (*Tree, error) {
	return openTree(Root, pid)
}

func openTree(root string, pid int) (*Tree, error) {
	name := procRoot + "/" + strconv.Itoa(pid) + "/cgroup"
	data, err := os.ReadFile(name)
	if err != nil {
		return nil, unavailable(name + ": " + errText(err))
	}
	rel := ""
	found := false
	for line := range strings.SplitSeq(string(data), "\n") {
		rel, found = strings.CutPrefix(line, "0::")
		if found {
			break
		}
	}
	if !found {
		return nil, unavailable(reasonNoV2)
	}
	return OpenDir(strings.TrimSuffix(root+rel, "/"))
}

// OpenDir opens the cgroup directory path as a Tree.
func OpenDir(path string) (*Tree, error) {
	fd, err := syscall.Open(path, syscall.O_RDONLY|syscall.O_DIRECTORY|syscall.O_CLOEXEC, 0)
	if err != nil {
		return nil, unavailable(path + ": " + errText(err))
	}
	t := &Tree{fd: fd, path: path}
	ctl, err := t.read("cgroup.controllers")
	if err != nil {
		t.Close()
		return nil, unavailable(path + "/cgroup.controllers: " + errText(err))
	}
	for c := range strings.FieldsSeq(string(ctl)) {
		if c == "memory" {
			return t, nil
		}
	}
	t.Close()
	return nil, unavailable(reasonNoMemory)
}

// Path is D.
func (t *Tree) Path() string { return t.path }

// Close releases D.
func (t *Tree) Close() error { return syscall.Close(t.fd) }

// EnterTemplate is run by the template process: mkdir D/template, move
// the calling process there and enable memory and pids for the children
// of D. Failures are *Unavailable ("<path>: <error>").
func (t *Tree) EnterTemplate() error {
	err := t.mkdir("template")
	if err != nil {
		return unavailable(t.path + "/template: " + errText(err))
	}
	for _, w := range [...][2]string{{"template/cgroup.procs", "0"}, {"cgroup.subtree_control", "+memory +pids"}} {
		err = writeAt(t.fd, w[0], w[1])
		if err != nil {
			return unavailable(t.path + "/" + w[0] + ": " + errText(err))
		}
	}
	return nil
}

// MemoryCurrent is the scope's memory.current.
func (t *Tree) MemoryCurrent() (uint64, error) {
	b, err := t.read("memory.current")
	if err != nil {
		return 0, t.leafErr("memory.current", err)
	}
	return strconv.ParseUint(string(bytes.TrimSpace(b)), 10, 64)
}

// NewLeaf creates D/a<n> with memory.max = size, memory.swap.max = 0,
// memory.oom.group = 1 and pids.max = 4096. Errors read
// "cgroup <path>: <error>".
func (t *Tree) NewLeaf(n int, size uint64) (*Leaf, error) {
	name := "a" + strconv.Itoa(n)
	err := t.mkdir(name)
	if err != nil {
		return nil, t.leafErr(name, err)
	}
	l := &Leaf{tree: t, n: n, size: size, fd: -1, events: -1}
	for _, w := range [...][2]string{
		{"memory.max", strconv.FormatUint(size, 10)},
		{"memory.swap.max", "0"},
		{"memory.oom.group", "1"},
		{"pids.max", strconv.Itoa(PidsMax)},
	} {
		err = writeAt(t.fd, name+"/"+w[0], w[1])
		if err != nil {
			return nil, l.abandon(t.leafErr(name+"/"+w[0], err))
		}
	}
	l.fd, err = syscall.Openat(t.fd, name, syscall.O_RDONLY|syscall.O_DIRECTORY|syscall.O_CLOEXEC, 0)
	if err != nil {
		return nil, l.abandon(t.leafErr(name, err))
	}
	l.events, err = syscall.Openat(l.fd, "memory.events", syscall.O_RDONLY|syscall.O_CLOEXEC, 0)
	if err != nil {
		return nil, l.abandon(t.leafErr(name+"/memory.events", err))
	}
	l.base, err = l.oomGroupKills()
	if err != nil {
		return nil, l.abandon(t.leafErr(name+"/memory.events", err))
	}
	return l, nil
}

// abandon removes a leaf that could not be set up and returns err.
func (l *Leaf) abandon(err error) error {
	l.closeFDs()
	_ = removeDir(l.tree.fd, l.name())
	return err
}

func (l *Leaf) name() string { return "a" + strconv.Itoa(l.n) }

// FD is the leaf directory (O_RDONLY|O_DIRECTORY|O_CLOEXEC) for
// SysProcAttr{UseCgroupFD: true, CgroupFD: l.FD()}.
func (l *Leaf) FD() int { return l.fd }

// N is the sandbox number of the leaf.
func (l *Leaf) N() int { return l.n }

// Size is the leaf's memory.max.
func (l *Leaf) Size() uint64 { return l.size }

// Path is D/a<N>.
func (l *Leaf) Path() string { return l.tree.path + "/" + l.name() }

// OOMMessage is the text for a sandbox the OOM killer ended.
func OOMMessage(size uint64) string {
	return "sandbox out of memory (limit " + store.FmtSize(int64(size)) + "): every process was killed and its changes are lost"
}

// OOMKilled reports whether oom_group_kill in memory.events has grown
// since the leaf was created.
func (l *Leaf) OOMKilled() (bool, error) {
	n, err := l.oomGroupKills()
	if err != nil {
		return false, l.tree.leafErr(l.name()+"/memory.events", err)
	}
	return n > l.base, nil
}

func (l *Leaf) oomGroupKills() (uint64, error) {
	var buf [512]byte
	k, err := syscall.Pread(l.events, buf[:], 0)
	if err != nil {
		return 0, err
	}
	v, ok := keyed(buf[:k], "oom_group_kill")
	if !ok {
		return 0, errors.New("no oom_group_kill line")
	}
	return v, nil
}

// keyed finds "key value" in a flat-keyed cgroup file.
func keyed(b []byte, key string) (uint64, bool) {
	for line := range strings.SplitSeq(string(b), "\n") {
		v, ok := strings.CutPrefix(line, key+" ")
		if ok {
			n, err := strconv.ParseUint(v, 10, 64)
			return n, err == nil
		}
	}
	return 0, false
}

// Destroy writes 1 to cgroup.kill, waits for "populated 0" in
// cgroup.events, removes the leaf and stops its OOM watch.
func (l *Leaf) Destroy() error {
	unwatch(l)
	defer l.closeFDs()
	if l.fd < 0 {
		return nil
	}
	err := writeAt(l.fd, "cgroup.kill", "1")
	if err != nil {
		return l.tree.leafErr(l.name()+"/cgroup.kill", err)
	}
	err = waitEmpty(l.fd)
	if err != nil {
		return l.tree.leafErr(l.name()+"/cgroup.events", err)
	}
	l.closeFDs()
	err = removeDir(l.tree.fd, l.name())
	if err != nil {
		return l.tree.leafErr(l.name(), err)
	}
	return nil
}

func (l *Leaf) closeFDs() {
	if l.events >= 0 {
		syscall.Close(l.events)
		l.events = -1
	}
	if l.fd >= 0 {
		syscall.Close(l.fd)
		l.fd = -1
	}
}

// waitEmpty blocks until cgroup.events of the directory dirfd says
// "populated 0"; the kernel signals changes with POLLPRI.
func waitEmpty(dirfd int) error {
	fd, err := syscall.Openat(dirfd, "cgroup.events", syscall.O_RDONLY|syscall.O_CLOEXEC, 0)
	if err != nil {
		return err
	}
	defer syscall.Close(fd)
	ep := -1
	defer func() {
		if ep >= 0 {
			syscall.Close(ep)
		}
	}()
	var buf [256]byte
	for {
		n, err := syscall.Pread(fd, buf[:], 0)
		if err != nil {
			return err
		}
		v, ok := keyed(buf[:n], "populated")
		if !ok {
			return errors.New("no populated line")
		}
		if v == 0 {
			return nil
		}
		if ep < 0 {
			ep, err = syscall.EpollCreate1(syscall.EPOLL_CLOEXEC)
			if err != nil {
				return err
			}
			err = syscall.EpollCtl(ep, syscall.EPOLL_CTL_ADD, fd, &syscall.EpollEvent{Events: syscall.EPOLLPRI})
			if err != nil {
				return err
			}
		}
		var ev [1]syscall.EpollEvent
		_, err = syscall.EpollWait(ep, ev[:], -1)
		if err != nil && err != syscall.EINTR {
			return err
		}
	}
}

// watcher is the shared epoll loop behind WatchOOM.
var watcher struct {
	once  sync.Once
	err   error
	ep    int
	mu    sync.Mutex
	leafs map[int]*watch // by memory.events fd
}

type watch struct {
	leaf *Leaf
	fn   func()
}

// WatchOOM calls fn once when the leaf's oom_group_kill grows (the
// sandbox is then gone): from a background goroutine, or before WatchOOM
// returns when the kill already happened. Destroy ends the watch.
func (l *Leaf) WatchOOM(fn func()) error {
	watcher.once.Do(func() {
		watcher.ep, watcher.err = syscall.EpollCreate1(syscall.EPOLL_CLOEXEC)
		if watcher.err == nil {
			watcher.leafs = map[int]*watch{}
			go watchLoop()
		}
	})
	if watcher.err != nil {
		return l.tree.leafErr(l.name()+"/memory.events", watcher.err)
	}
	watcher.mu.Lock()
	watcher.leafs[l.events] = &watch{leaf: l, fn: fn}
	err := syscall.EpollCtl(watcher.ep, syscall.EPOLL_CTL_ADD, l.events, &syscall.EpollEvent{Events: syscall.EPOLLPRI, Fd: int32(l.events)})
	if err != nil {
		delete(watcher.leafs, l.events)
	}
	watcher.mu.Unlock()
	if err != nil {
		return l.tree.leafErr(l.name()+"/memory.events", err)
	}
	// An OOM kill before the registration.
	check(l.events)
	return nil
}

func unwatch(l *Leaf) {
	watcher.mu.Lock()
	defer watcher.mu.Unlock()
	if watcher.leafs == nil || l.events < 0 {
		return
	}
	w := watcher.leafs[l.events]
	if w != nil && w.leaf == l {
		delete(watcher.leafs, l.events)
		_ = syscall.EpollCtl(watcher.ep, syscall.EPOLL_CTL_DEL, l.events, nil)
	}
}

func watchLoop() {
	var evs [16]syscall.EpollEvent
	for {
		n, err := syscall.EpollWait(watcher.ep, evs[:], -1)
		if err != nil {
			continue // EINTR
		}
		for _, ev := range evs[:n] {
			check(int(ev.Fd))
		}
	}
}

// check re-reads memory.events of a watched leaf (which also re-arms the
// kernel's notification) and fires its callback after an OOM group kill.
func check(fd int) {
	watcher.mu.Lock()
	w := watcher.leafs[fd]
	fired := false
	if w != nil {
		killed, err := w.leaf.OOMKilled()
		fired = err == nil && killed
		if fired {
			delete(watcher.leafs, fd)
			_ = syscall.EpollCtl(watcher.ep, syscall.EPOLL_CTL_DEL, fd, nil)
		}
	}
	watcher.mu.Unlock()
	if fired {
		w.fn()
	}
}

func (t *Tree) mkdir(name string) error {
	err := syscall.Mkdirat(t.fd, name, 0o755)
	if err != nil {
		return err
	}
	afterMkdir(t.path + "/" + name)
	return nil
}

func (t *Tree) read(name string) ([]byte, error) {
	fd, err := syscall.Openat(t.fd, name, syscall.O_RDONLY|syscall.O_CLOEXEC, 0)
	if err != nil {
		return nil, err
	}
	defer syscall.Close(fd)
	var buf [4096]byte
	n, err := syscall.Read(fd, buf[:])
	if err != nil {
		return nil, err
	}
	return append([]byte(nil), buf[:n]...), nil
}

func (t *Tree) leafErr(name string, err error) error {
	return errors.New("cgroup " + t.path + "/" + name + ": " + errText(err))
}

// writeAt writes s to the existing file name below dirfd in one write.
func writeAt(dirfd int, name, s string) error {
	fd, err := syscall.Openat(dirfd, name, syscall.O_WRONLY|syscall.O_CLOEXEC, 0)
	if err != nil {
		return err
	}
	_, err = syscall.Write(fd, []byte(s))
	cerr := syscall.Close(fd)
	if err != nil {
		return err
	}
	return cerr
}

// errText is the error without Go's "open <path>:" prefix.
func errText(err error) string {
	var pe *os.PathError
	if errors.As(err, &pe) {
		err = pe.Err
	}
	return err.Error()
}
