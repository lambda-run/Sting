//go:build linux

package sandbox

// The in-guest build helper: the Darwin backend's Build serves env build
// scripts (spec/env.md 3.6) inside the VZ guest, where overlayfs and Linux
// interpreters exist. The host spawns it once per Build as an exec of the
// broker binary — /sbin/sting-vmbroker __sandbox-guestbuild — and drives it
// over the exec's channel lanes with the framing of guestbuild.go.
//
// Like every sandboxed process the helper holds no capabilities and the
// bounding set is empty, so it can never gain capabilities across an exec.
// It therefore enters a fresh user namespace at startup, which grants the
// full set over a private mount namespace — all privileged work happens in
// this process, never past an execve. The build's overlay must live on a
// filesystem this namespace owns: an overlayfs mounted in a user namespace
// rejects lowers/upper/work on superboards owned by another namespace (the
// workspace overlay and the sandbox's /tmp tmpfs belong to the sandbox
// init's namespace), so a fresh tmpfs is mounted over /tmp/stingbuild and
// holds low/<n> (imported farms), up, work and the root mount point.
//
// Each Run forks a child (CLONE_NEWPID|CLONE_NEWNET) that chroots into the
// mounted root and execs the script from a sealed memfd as /proc/self/fd/3
// — ForkExec cannot exec the helper itself for the setup: that execve would
// drop capabilities against the empty bounding set. The pid namespace
// leader's exit makes the kernel SIGKILL everything the script left
// behind, which is what makes Unmount's "every leftover process is dead"
// hold. /proc is mounted by the helper and shows the outer (sandbox) pid
// namespace — the one place where this deviates from the native Linux
// build, which mounts proc inside the new namespace.

import (
	"archive/tar"
	"bytes"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"os"
	"path/filepath"
	"runtime"
	"strconv"
	"strings"
	"syscall"
	"time"

	"golang.org/x/sys/unix"
)

// gbHelper is the in-guest build state.
type gbHelper struct {
	base    string            // the tmpfs root (/tmp/stingbuild)
	farms   map[string]string // host farm path -> low/<n>
	next    int
	mounted bool
	mounts  []string // mount points under base, in mount order
}

func runGuestBuild() int {
	// One thread does the namespace work: unshare and the namespace's
	// Pdeathsig both follow the calling thread.
	runtime.LockOSThread()
	h := &gbHelper{base: "/tmp/stingbuild", farms: map[string]string{}}
	if err := h.setup(); err != nil {
		fmt.Fprintln(os.Stderr, "guest-build:", err)
		h.sendErr(err)
		return 1
	}
	if err := h.send(enc{gbReady}); err != nil {
		return 1
	}
	for {
		op, payload, err := h.recv()
		if err != nil {
			h.unmount()
			if errors.Is(err, io.EOF) || errors.Is(err, io.ErrUnexpectedEOF) {
				return 0
			}
			return 1
		}
		switch op {
		case gbOpLowers:
			err = h.setLowers(payload)
		case gbOpRun:
			h.run(payload)
			continue
		case gbOpUnmount:
			h.unmountReply()
			continue
		case gbOpQuit:
			err = h.unmount()
			if err == nil {
				h.send(enc{gbOK})
			} else {
				h.sendErr(err)
			}
			return 0
		default:
			err = errProtocol
		}
		if err != nil {
			h.sendErr(err)
		} else {
			h.send(enc{gbOK})
		}
	}
}

// setup enters a mount namespace, mounts the build tmpfs and creates the
// layer directories. The guest broker runs as root (init userns,
// CAP_SYS_ADMIN), so overlay layers on any superblock are legal and no
// user namespace is needed — the kernel may not even have USER_NS. A
// non-root caller still falls back to a userns where uid 0 maps to the
// caller; in that case layers must live on a superblock the ns owns,
// which the tmpfs mounted afterwards satisfies.
func (h *gbHelper) setup() error {
	if os.Geteuid() == 0 {
		if err := syscall.Unshare(syscall.CLONE_NEWNS); err != nil {
			return fmt.Errorf("cannot create a mount namespace: %w", err)
		}
	} else {
		if err := syscall.Unshare(syscall.CLONE_NEWUSER | syscall.CLONE_NEWNS); err != nil {
			return fmt.Errorf("cannot create a user namespace: %w", err)
		}
		if err := os.WriteFile("/proc/self/setgroups", []byte("deny"), 0); err != nil {
			return fmt.Errorf("setgroups: %w", err)
		}
		if err := os.WriteFile("/proc/self/uid_map",
			[]byte(strconv.Itoa(0)+" "+strconv.Itoa(os.Getuid())+" 1"), 0); err != nil {
			return fmt.Errorf("uid_map: %w", err)
		}
		if err := os.WriteFile("/proc/self/gid_map",
			[]byte(strconv.Itoa(0)+" "+strconv.Itoa(os.Getgid())+" 1"), 0); err != nil {
			return fmt.Errorf("gid_map: %w", err)
		}
	}
	if err := syscall.Mount("", "/", "", syscall.MS_REC|syscall.MS_PRIVATE, ""); err != nil {
		return mountErr("make mounts private", err)
	}
	if err := os.MkdirAll(h.base, 0o755); err != nil {
		return err
	}
	opts := "size=" + strconv.FormatInt(gbTmpfsSize(), 10)
	if err := syscall.Mount("tmpfs", h.base, "tmpfs", 0, opts); err != nil {
		return mountErr("mount build tmpfs", err)
	}
	for _, d := range []string{"low", "up", "work", "root"} {
		if err := os.MkdirAll(filepath.Join(h.base, d), 0o700); err != nil {
			return err
		}
	}
	return nil
}

// gbTmpfsSize caps the build tmpfs at three quarters of guest RAM.
func gbTmpfsSize() int64 {
	b, err := os.ReadFile("/proc/meminfo")
	if err != nil {
		return 512 << 20
	}
	for line := range strings.Lines(string(b)) {
		rest, ok := strings.CutPrefix(line, "MemTotal:")
		if !ok {
			continue
		}
		f := strings.Fields(rest)
		kb, err := strconv.ParseInt(f[0], 10, 64)
		if err == nil && kb > 0 {
			return kb * 1024 * 3 / 4
		}
	}
	return 512 << 20
}

func (h *gbHelper) up() string   { return filepath.Join(h.base, "up") }
func (h *gbHelper) work() string { return filepath.Join(h.base, "work") }
func (h *gbHelper) root() string { return filepath.Join(h.base, "root") }

// send writes one framed payload on the stdout lane (fd 1).
func (h *gbHelper) send(payload []byte) error {
	b := gbFrame(payload)
	for len(b) > 0 {
		n, err := os.Stdout.Write(b)
		if err != nil {
			return err
		}
		b = b[n:]
	}
	return nil
}

func (h *gbHelper) sendErr(err error) {
	h.send(enc{gbErr}.str(err.Error()))
}

// recv reads the next framed request from the stdin lane (fd 0).
func (h *gbHelper) recv() (byte, []byte, error) {
	var hdr [4]byte
	if _, err := io.ReadFull(os.Stdin, hdr[:]); err != nil {
		return 0, nil, err
	}
	n := binary.LittleEndian.Uint32(hdr[:])
	if n == 0 || int64(n) > gbMaxFrame {
		return 0, nil, errProtocol
	}
	payload := make([]byte, n)
	if _, err := io.ReadFull(os.Stdin, payload); err != nil {
		return 0, nil, err
	}
	return payload[0], payload[1:], nil
}

// setLowers unmounts a mounted root, imports the request's new farm tars,
// replaces the upper with the host's current copy and mounts the root
// overlay plus the entered-root mounts.
func (h *gbHelper) setLowers(b []byte) error {
	d := dec{b: b}
	order := d.strs()
	nnew := d.num()
	fresh := make(map[string][]byte)
	for i := uint64(0); i < nnew; i++ {
		name := d.str()
		fresh[name] = []byte(d.str())
	}
	upTar := []byte(d.str())
	if d.err != nil {
		return d.err
	}
	if len(order) == 0 {
		return errors.New("no lower layers")
	}
	if nnew > uint64(len(order)) {
		return errProtocol
	}
	if err := h.unmount(); err != nil {
		return err
	}
	for name, data := range fresh {
		if _, ok := h.farms[name]; ok {
			continue
		}
		dir := filepath.Join(h.base, "low", strconv.Itoa(h.next))
		h.next++
		if err := os.Mkdir(dir, 0o700); err != nil {
			return err
		}
		if err := gbUntar(data, dir); err != nil {
			return fmt.Errorf("farm %s: %w", name, err)
		}
		h.farms[name] = dir
	}
	lows := make([]string, 0, len(order))
	for _, name := range order {
		dir, ok := h.farms[name]
		if !ok {
			return fmt.Errorf("lower %s was never sent", name)
		}
		lows = append(lows, dir)
	}
	// The caller edits the host upper while the root is unmounted; the
	// request's tar is the new upper content.
	if err := gbUntar(upTar, h.up()); err != nil {
		return fmt.Errorf("upper: %w", err)
	}
	return h.mount(lows)
}

// mount stacks the root overlay over lows (topmost first) and performs the
// entered-root mounts the Linux build does in its mount namespace: a fresh
// /proc, the six device nodes bound from the guest's /dev, devpts, the
// /dev symlinks and the 1777 scratch directories.
func (h *gbHelper) mount(lows []string) error {
	// Layers named through O_PATH descriptors keep the mount data short
	// and free of separator characters, as buildOverlayOpts does.
	var fds []int
	paths := make([]string, 0, len(lows)+2)
	for _, p := range append(append([]string(nil), lows...), h.up(), h.work()) {
		fd, err := openPath(p)
		if err != nil {
			closeFDs(fds)
			return fmt.Errorf("open %s: %w", p, err)
		}
		fds = append(fds, fd)
		paths = append(paths, "/proc/self/fd/"+strconv.Itoa(fd))
	}
	n := len(lows)
	opts := "lowerdir=" + strings.Join(paths[:n], ":") +
		",upperdir=" + paths[n] + ",workdir=" + paths[n+1] + ",userxattr"
	err := syscall.Mount("overlay", h.root(), "overlay", 0, opts)
	closeFDs(fds)
	if err != nil {
		return mountErr("mount overlay on "+h.root(), err)
	}
	h.mounts = []string{h.root()}
	if err := h.enterMounts(); err != nil {
		h.unmount()
		return err
	}
	h.mounted = true
	return nil
}

// enterMounts prepares the root for a script child: mount points and the
// /dev bind targets are created through the overlay (they land in the
// upper, as the Linux build's do).
func (h *gbHelper) enterMounts() error {
	root := h.root()
	mkdir := func(rel string, mode uint32) error {
		p := filepath.Join(root, rel)
		if err := os.MkdirAll(filepath.Dir(p), 0o755); err != nil {
			return fmt.Errorf("mkdir %s: %w", rel, err)
		}
		if err := syscall.Mkdir(p, mode); err != nil && err != syscall.EEXIST {
			return fmt.Errorf("mkdir %s: %w", rel, err)
		}
		return syscall.Chmod(p, mode)
	}
	for _, d := range []struct {
		rel  string
		mode uint32
	}{
		{"proc", 0o755}, {"dev", 0o755}, {"dev/pts", 0o755},
		{"tmp", 0o1777}, {"var/tmp", 0o1777}, {"dev/shm", 0o1777},
	} {
		if err := mkdir(d.rel, d.mode); err != nil {
			return err
		}
	}
	for _, n := range buildDevices {
		p := filepath.Join(root, "dev", n)
		f, err := os.OpenFile(p, os.O_CREATE, 0o644)
		if err != nil {
			return fmt.Errorf("dev/%s: %w", n, err)
		}
		f.Close()
	}
	for _, l := range [][2]string{
		{"ptmx", "pts/ptmx"}, {"fd", "/proc/self/fd"},
		{"stdin", "/proc/self/fd/0"}, {"stdout", "/proc/self/fd/1"},
		{"stderr", "/proc/self/fd/2"},
	} {
		err := syscall.Symlink(l[1], filepath.Join(root, "dev", l[0]))
		if err != nil && err != syscall.EEXIST {
			return fmt.Errorf("dev/%s: %w", l[0], err)
		}
	}
	mount := func(src, target, fstype string, flags uintptr, data string) error {
		if err := syscall.Mount(src, target, fstype, flags, data); err != nil {
			return mountErr("mount "+fstype+" on "+target, err)
		}
		h.mounts = append(h.mounts, target)
		return nil
	}
	if err := mount("proc", filepath.Join(root, "proc"), "proc",
		syscall.MS_NOSUID|syscall.MS_NODEV|syscall.MS_NOEXEC, ""); err != nil {
		return err
	}
	if err := mount("devpts", filepath.Join(root, "dev", "pts"), "devpts",
		syscall.MS_NOSUID|syscall.MS_NOEXEC,
		"newinstance,ptmxmode=0666,mode=0620"); err != nil {
		return err
	}
	for _, n := range buildDevices {
		if err := mount("/dev/"+n, filepath.Join(root, "dev", n), "", syscall.MS_BIND, ""); err != nil {
			return err
		}
	}
	return nil
}

// unmount detaches every mount made for the root, last first.
func (h *gbHelper) unmount() error {
	var first error
	for i := len(h.mounts) - 1; i >= 0; i-- {
		if err := syscall.Unmount(h.mounts[i], unix.MNT_DETACH); err != nil && first == nil {
			first = fmt.Errorf("umount %s: %w", h.mounts[i], err)
		}
	}
	h.mounts = nil
	h.mounted = false
	return first
}

// unmountReply unmounts the root and streams the upper back as a tar so
// the host's upper directory tracks the guest's.
func (h *gbHelper) unmountReply() {
	err := h.unmount()
	var data []byte
	if err == nil {
		data, err = gbTarDir(h.up())
	}
	if err != nil {
		h.sendErr(err)
		return
	}
	h.send(enc{gbPull}.str(string(data)))
}

// run executes one script as the memfd /proc/self/fd/3 in a child that
// chroots into the mounted root: argv as given, environment exactly env,
// cwd /, umask 022, stdin /dev/null and merged output streamed back as
// gbLog frames. The child starts a new pid namespace — its exit makes the
// kernel kill whatever the script left behind — and a new network
// namespace with only loopback, as the Linux build does.
func (h *gbHelper) run(b []byte) {
	d := dec{b: b}
	script := []byte(d.str())
	argv := d.strs()
	env := d.strs()
	timeout := time.Duration(d.num())
	if d.err != nil {
		h.sendErr(d.err)
		return
	}
	if !h.mounted {
		h.sendErr(errors.New("the root overlay is not mounted"))
		return
	}
	if len(argv) == 0 {
		h.sendErr(errors.New("empty argv"))
		return
	}
	memfd, err := buildMemfd(script)
	if err != nil {
		h.sendErr(err)
		return
	}
	defer syscall.Close(memfd)
	devnull, err := os.Open("/dev/null")
	if err != nil {
		h.sendErr(fmt.Errorf("open /dev/null: %w", err))
		return
	}
	defer devnull.Close()
	r, w, err := os.Pipe()
	if err != nil {
		h.sendErr(err)
		return
	}
	defer r.Close()
	old := syscall.Umask(0o022)
	pid, err := syscall.ForkExec("/proc/self/fd/3", argv, &syscall.ProcAttr{
		Dir:   "/",
		Env:   env,
		Files: []uintptr{devnull.Fd(), w.Fd(), w.Fd(), uintptr(memfd)},
		Sys: &syscall.SysProcAttr{
			Chroot:     h.root(),
			Cloneflags: syscall.CLONE_NEWPID | syscall.CLONE_NEWNET,
			Pdeathsig:  syscall.SIGKILL,
		},
	})
	syscall.Umask(old)
	w.Close()
	if err != nil {
		// As apk's script_panic: a script that cannot run is exit 127 with
		// "execve: <error>" on the log.
		h.sendLog("execve: " + err.Error() + "\n")
		h.sendResult(buildExecFailed, 0, false)
		return
	}
	// Stream the merged output while the script runs; a writer the script
	// left behind keeps the pipe open, so draining only ends with the pid
	// namespace's teardown at the leader's exit.
	pump := make(chan []byte, 16)
	go func() {
		buf := make([]byte, 1<<15)
		for {
			n, rerr := r.Read(buf)
			if n > 0 {
				pump <- append([]byte(nil), buf[:n]...)
			}
			if rerr != nil {
				close(pump)
				return
			}
		}
	}()
	var ws syscall.WaitStatus
	wait := make(chan error, 1)
	go func() {
		for {
			_, werr := syscall.Wait4(pid, &ws, 0, nil)
			if werr != syscall.EINTR {
				wait <- werr
				return
			}
		}
	}()
	killed := make(chan struct{})
	var timer *time.Timer
	if timeout > 0 {
		timer = time.AfterFunc(timeout, func() {
			syscall.Kill(pid, syscall.SIGKILL)
			close(killed)
		})
	}
	// Drain and forward while the script runs — waiting first would let a
	// full log pipe block the script itself. The pipe's writers are the
	// script and whatever it left behind, all dead once the namespace
	// leader exits, so the pump's close follows its death.
	for b := range pump {
		h.sendLogBytes(b)
	}
	werr := <-wait
	if timer != nil {
		timer.Stop()
	}
	if werr != nil {
		h.sendErr(fmt.Errorf("wait: %w", werr))
		return
	}
	timedOut := false
	select {
	case <-killed:
		timedOut = true
	default:
	}
	if ws.Exited() {
		h.sendResult(ws.ExitStatus(), 0, timedOut)
	} else if ws.Signaled() {
		h.sendResult(0, int(ws.Signal()), timedOut)
	} else {
		h.sendErr(fmt.Errorf("wait status %x", int(ws)))
	}
}

func (h *gbHelper) sendLog(s string)      { h.send(enc{gbLog}.str(s)) }
func (h *gbHelper) sendLogBytes(b []byte) { h.send(enc{gbLog}.str(string(b))) }

func (h *gbHelper) sendResult(exit, signal int, timedOut bool) {
	h.send(enc{gbResult}.num(uint64(exit)).num(uint64(signal)).num(b2u(timedOut)))
}

// gbUntar replaces dir's contents with the entries of data, the tar the
// host streams for a farm or the upper: directories, regular files and
// symlinks plus the device nodes and xattrs a host upper can only name —
// this side materializes the real thing (mknod on our own tmpfs,
// user.overlay.* xattrs) where the host materializes placeholder files.
func gbUntar(data []byte, dir string) error {
	ents, err := os.ReadDir(dir)
	if err != nil {
		return err
	}
	for _, e := range ents {
		if err := os.RemoveAll(filepath.Join(dir, e.Name())); err != nil {
			return err
		}
	}
	var dirModes []struct {
		path string
		mode uint32
	}
	tr := tar.NewReader(bytes.NewReader(data))
	for {
		hdr, err := tr.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			return err
		}
		name := filepath.FromSlash(hdr.Name)
		if !filepath.IsLocal(name) {
			return fmt.Errorf("tar entry %q escapes the directory", hdr.Name)
		}
		target := filepath.Join(dir, name)
		mode := uint32(hdr.Mode & 0o7777)
		switch hdr.Typeflag {
		case tar.TypeDir:
			if err := os.MkdirAll(target, 0o755); err != nil {
				return err
			}
			dirModes = append(dirModes, struct {
				path string
				mode uint32
			}{target, mode})
		case tar.TypeReg:
			if err := os.MkdirAll(filepath.Dir(target), 0o755); err != nil {
				return err
			}
			f, err := os.OpenFile(target, os.O_WRONLY|os.O_CREATE|os.O_TRUNC, 0o666)
			if err != nil {
				return err
			}
			_, err = io.Copy(f, tr)
			cerr := f.Close()
			if err == nil {
				err = cerr
			}
			if err == nil {
				err = syscall.Chmod(target, mode)
			}
			if err != nil {
				return err
			}
		case tar.TypeSymlink:
			if err := os.MkdirAll(filepath.Dir(target), 0o755); err != nil {
				return err
			}
			os.Remove(target)
			if err := syscall.Symlink(hdr.Linkname, target); err != nil {
				return err
			}
		case tar.TypeChar, tar.TypeBlock, tar.TypeFifo:
			var kind uint32
			dev := 0
			switch hdr.Typeflag {
			case tar.TypeChar:
				kind = syscall.S_IFCHR
				dev = int(unix.Mkdev(uint32(hdr.Devmajor), uint32(hdr.Devminor)))
			case tar.TypeBlock:
				kind = syscall.S_IFBLK
				dev = int(unix.Mkdev(uint32(hdr.Devmajor), uint32(hdr.Devminor)))
			case tar.TypeFifo:
				kind = syscall.S_IFIFO
			}
			if err := os.MkdirAll(filepath.Dir(target), 0o755); err != nil {
				return err
			}
			os.Remove(target)
			if err := syscall.Mknod(target, kind|mode, dev); err != nil {
				return err
			}
		default:
			continue // sockets and friends: no host-side representation
		}
		for k, v := range hdr.Xattrs {
			if err := unix.Setxattr(target, k, []byte(v), 0); err != nil {
				return fmt.Errorf("setxattr %s on %s: %w", k, name, err)
			}
		}
	}
	// Directory modes apply last: a recorded mode may remove the write
	// bit the extraction itself needs.
	for i := len(dirModes) - 1; i >= 0; i-- {
		if err := syscall.Chmod(dirModes[i].path, dirModes[i].mode); err != nil {
			return err
		}
	}
	return nil
}

// gbTarDir streams dir's tree as a tar: the upper's whiteout character
// devices and opaque-directory xattrs become real tar device entries and
// SCHILY xattr records, which the host side re-encodes as placeholder
// files (it cannot mknod).
func gbTarDir(dir string) ([]byte, error) {
	var buf bytes.Buffer
	tw := tar.NewWriter(&buf)
	err := filepath.WalkDir(dir, func(path string, d fs.DirEntry, err error) error {
		if err != nil {
			return err
		}
		rel, err := filepath.Rel(dir, path)
		if err != nil || rel == "." {
			return err
		}
		fi, err := d.Info()
		if err != nil {
			return err
		}
		st, ok := fi.Sys().(*syscall.Stat_t)
		if !ok {
			return fmt.Errorf("stat %s", rel)
		}
		hdr := &tar.Header{
			Name:    filepath.ToSlash(rel),
			Mode:    int64(st.Mode & 0o7777),
			ModTime: fi.ModTime(),
		}
		switch {
		case fi.IsDir():
			hdr.Typeflag = tar.TypeDir
			var x [8]byte
			if n, xerr := syscall.Getxattr(path, opaqueXattrTar, x[:]); xerr == nil && n == 1 && x[0] == 'y' {
				hdr.Xattrs = map[string]string{opaqueXattrTar: "y"}
			}
		case fi.Mode()&os.ModeSymlink != 0:
			link, lerr := os.Readlink(path)
			if lerr != nil {
				return lerr
			}
			hdr.Typeflag, hdr.Linkname = tar.TypeSymlink, link
		case fi.Mode().IsRegular():
			hdr.Typeflag, hdr.Size = tar.TypeReg, fi.Size()
		case fi.Mode()&os.ModeCharDevice != 0:
			hdr.Typeflag = tar.TypeChar
			hdr.Devmajor = int64(unix.Major(uint64(st.Rdev)))
			hdr.Devminor = int64(unix.Minor(uint64(st.Rdev)))
		case fi.Mode()&os.ModeDevice != 0:
			hdr.Typeflag = tar.TypeBlock
			hdr.Devmajor = int64(unix.Major(uint64(st.Rdev)))
			hdr.Devminor = int64(unix.Minor(uint64(st.Rdev)))
		case fi.Mode()&os.ModeNamedPipe != 0:
			hdr.Typeflag = tar.TypeFifo
		default:
			return nil // sockets and the like have no tar entry
		}
		if err := tw.WriteHeader(hdr); err != nil {
			return err
		}
		if hdr.Typeflag != tar.TypeReg {
			return nil
		}
		f, err := os.Open(path)
		if err != nil {
			return err
		}
		_, err = io.Copy(tw, f)
		f.Close()
		return err
	})
	if err != nil {
		return nil, err
	}
	if err := tw.Close(); err != nil {
		return nil, err
	}
	return buf.Bytes(), nil
}
