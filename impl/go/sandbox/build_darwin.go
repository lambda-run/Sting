//go:build darwin

package sandbox

// Build sandbox for Alpine package scripts on the Darwin backend
// (spec/env.md section 3.6): the scripts are Linux binaries run against a
// Linux rootfs, so the whole build executes inside the VZ guest. Each
// Build owns a dedicated guest sandbox and one long-lived helper exec —
// the broker binary re-executed as __sandbox-guestbuild — driven over the
// exec's channel lanes with the framing of guestbuild.go. The helper
// mounts the root overlay on a tmpfs inside its own user+mount namespace:
// an overlayfs mounted in a user namespace only accepts layers on
// superblocks that namespace owns, which rules out the workspace overlay
// and the sandbox tmpfs — and means the upper cannot just sit on a
// guest-visible directory either. So the upper and the lowers ride the
// lane protocol as tars: SetLowers pushes each not-yet-seen farm plus the
// current host upper, Unmount pulls the guest upper back, and the host
// upper directory tracks the overlay's upper across the cycle exactly as
// on Linux — the installer edits it only while unmounted.
//
// The two sides keep the upper's overlayfs markers faithfully: a whiteout
// is a character device 0/0 in the guest and a zero-size file with the
// user.overlay.whiteout xattr on the host (Darwin cannot mknod), another
// device node is a user.sting.devnode placeholder, and an opaque
// directory's user.overlay.opaque xattr crosses as a tar SCHILY record.
// install.go's isWhiteout/layerEntries read the placeholder encodings.

import (
	"archive/tar"
	"bytes"
	"context"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/lambda-run/Sting/internal/vmclient"
	"github.com/lambda-run/Sting/internal/vmwire"
	"golang.org/x/sys/unix"
)

// Build is a guest-side build sandbox: a dedicated Sandbox plus the helper
// exec serving it. Its methods are safe for concurrent use; they run one
// at a time.
type Build struct {
	mu      sync.Mutex
	sb      *Sandbox
	conn    *vmclient.Conn
	ed      *vmclient.ExecData
	upper   string
	farms   map[string]bool // host farm paths already streamed
	mounted bool            // the guest root overlay is mounted
	buf     []byte          // reassembly buffer for the reply lane
	diag    bytes.Buffer    // the helper's stderr lane
	closed  bool
}

// BuildResult is how a script ended. Exit is valid when Signal == 0 and
// !TimedOut; a script killed at its timeout has TimedOut set (and Signal
// 9).
type BuildResult struct {
	Exit, Signal int
	TimedOut     bool
}

// guestBuildBin is the broker binary's path inside the guest image; the
// sandbox's read-only host root keeps it visible and executable to a
// sandboxed exec, which re-runs it as the build helper.
const guestBuildBin = "/sbin/sting-vmbroker"

// NewBuild starts a guest build sandbox whose root overlay carries
// upperDir's content as its upper. upperDir and workDir are existing host
// directories; workDir lends the guest workspace its (empty) seed and is
// otherwise unused, as no host-side work directory exists.
func NewBuild(upperDir, workDir string) (*Build, error) {
	upper, err := gbHostDir(upperDir)
	if err != nil {
		return nil, err
	}
	work, err := gbHostDir(workDir)
	if err != nil {
		return nil, err
	}
	sb, err := New(work, Options{NoNet: true, ExecUnconfined: true})
	if err != nil {
		return nil, err
	}
	ctx := context.Background()
	conn, err := sb.conn(ctx)
	if err != nil {
		sb.Close()
		return nil, err
	}
	ed, err := conn.Exec(ctx, vmwire.BrokerRequest{Binding: sb.cfg.Binding,
		Target: sb.target, Operation: vmwire.ExecSandbox,
		Exec: &vmwire.ExecRequest{Stdin: 1, Stdout: 2, Stderr: 3, Cwd: "",
			Argv: []string{guestBuildBin, guestBuildArg},
			Env:  []vmwire.EnvEntry{{Name: "PATH", Value: "/bin:/sbin"}}}},
		[]vmwire.WindowChannel{
			{ID: 1, Capacity: vmwire.MaxChannelWindow, Direction: vmwire.WindowSend},
			{ID: 2, Capacity: vmwire.MaxChannelWindow, Direction: vmwire.WindowReceive},
			{ID: 3, Capacity: 16384, Direction: vmwire.WindowReceive},
		})
	if err != nil {
		releaseConn(conn)
		sb.Close()
		return nil, err
	}
	_ = ed.GrantCredit(ctx, 2, vmwire.MaxChannelWindow)
	_ = ed.GrantCredit(ctx, 3, 16384)
	b := &Build{sb: sb, conn: conn, ed: ed, upper: upper, farms: map[string]bool{}}
	// The helper reports ready after its namespace and tmpfs setup; a
	// startup failure is one gbErr frame followed by its exit.
	rctx, cancel := context.WithTimeout(ctx, time.Minute)
	op, payload, err := b.next(rctx)
	cancel()
	if err == nil && op == gbReady {
		return b, nil
	}
	if err == nil && op == gbErr {
		err = errors.New("sandbox: guest build: " + gbStr(payload))
	}
	releaseConn(conn)
	sb.Close()
	if err == nil {
		err = errors.New("sandbox: guest build: unexpected reply")
	}
	return nil, err
}

func gbHostDir(p string) (string, error) {
	abs, err := filepath.Abs(p)
	if err != nil {
		return "", fmt.Errorf("sandbox: %w", err)
	}
	st, err := os.Stat(abs)
	if err != nil {
		return "", fmt.Errorf("sandbox: %w", err)
	}
	if !st.IsDir() {
		return "", fmt.Errorf("sandbox: %s is not a directory", abs)
	}
	return abs, nil
}

// send writes one framed payload on the request lane.
func (b *Build) send(ctx context.Context, payload []byte) error {
	return sendStream(ctx, b.ed, 1, gbFrame(payload))
}

// next returns the next reply frame, polling the output lanes until one
// reassembles. A settled exec means the helper exited: its reply and
// stderr become the error.
func (b *Build) next(ctx context.Context) (byte, []byte, error) {
	for {
		if n := gbFrameLen(b.buf); n >= 0 {
			if n == 0 || n > gbMaxFrame {
				return 0, nil, errors.New("sandbox: guest build: bad frame")
			}
			if int64(len(b.buf))-4 >= n {
				payload := append([]byte(nil), b.buf[4:4+n]...)
				b.buf = append([]byte(nil), b.buf[4+n:]...)
				return payload[0], payload[1:], nil
			}
		}
		if b.ed.ChannelsSettled() {
			reply, rerr := b.ed.WaitReply(ctx, time.Now().Add(time.Minute))
			if rerr != nil {
				return 0, nil, rerr
			}
			return 0, nil, fmt.Errorf("sandbox: guest build: helper exited %v/%d: %s",
				reply.Outcome, reply.ExitCode, strings.TrimSpace(b.diag.String()))
		}
		pollCtx, cancel := context.WithTimeout(ctx, 50*time.Millisecond)
		rerr := b.ed.Poll(pollCtx, func(ev vmwire.ChannelEvent2) error {
			if ev.Kind == vmwire.Data {
				if ev.Channel == 2 {
					b.buf = append(b.buf, ev.Data...)
				} else if ev.Channel == 3 {
					b.diag.Write(ev.Data)
				}
			}
			return nil
		})
		cancel()
		if rerr != nil && !errors.Is(rerr, vmwire.ErrIdle) {
			return 0, nil, rerr
		}
		if err := refillReceive(ctx, b.ed); err != nil {
			return 0, nil, err
		}
		if err := drainAck(ctx, b.ed); err != nil {
			return 0, nil, err
		}
		if err := ctx.Err(); err != nil {
			return 0, nil, fmt.Errorf("sandbox: guest build: %w", err)
		}
	}
}

// request sends one op and returns the expected reply frame.
func (b *Build) request(ctx context.Context, payload []byte, want byte) (byte, []byte, error) {
	if err := b.send(ctx, payload); err != nil {
		return 0, nil, err
	}
	for {
		op, data, err := b.next(ctx)
		if err != nil {
			return 0, nil, err
		}
		if op == gbErr {
			return 0, nil, errors.New("sandbox: guest build: " + gbStr(data))
		}
		if op == want {
			return op, data, nil
		}
	}
}

// SetLowers (re)mounts the root overlay with farms as lower layers,
// topmost first. Farms are streamed to the helper once each; the host
// upper is re-synced on every call, as the caller edits it while the root
// is unmounted.
func (b *Build) SetLowers(farms []string) error {
	if len(farms) == 0 {
		return errors.New("sandbox: no lower layers")
	}
	abs := make([]string, len(farms))
	var fresh []string
	for i, f := range farms {
		a, err := filepath.Abs(f)
		if err != nil {
			return fmt.Errorf("sandbox: %w", err)
		}
		st, err := os.Stat(a)
		if err != nil {
			return fmt.Errorf("sandbox: %w", err)
		}
		if !st.IsDir() {
			return fmt.Errorf("sandbox: %s is not a directory", a)
		}
		abs[i] = a
		if !b.farms[a] {
			fresh = append(fresh, a)
		}
	}
	tars := make(map[string][]byte, len(fresh))
	for _, f := range fresh {
		data, err := gbHostTar(f)
		if err != nil {
			return err
		}
		tars[f] = data
	}
	upper, err := gbHostTar(b.upper)
	if err != nil {
		return fmt.Errorf("sandbox: %w", err)
	}
	e := enc{gbOpLowers}.strs(abs).num(uint64(len(fresh)))
	for _, f := range fresh {
		e = e.str(f).str(string(tars[f]))
	}
	e = e.str(string(upper))
	b.mu.Lock()
	defer b.mu.Unlock()
	if b.closed {
		return ErrClosed
	}
	ctx, cancel := context.WithTimeout(context.Background(), 10*time.Minute)
	defer cancel()
	_, _, err = b.request(ctx, e, gbOK)
	if err != nil {
		return err
	}
	for _, f := range fresh {
		b.farms[f] = true
	}
	b.mounted = true
	return nil
}

// Unmount kills every process left in the sandbox and unmounts the root,
// then pulls the guest upper back over the host upper directory so the
// caller may edit it, as the Linux Unmount exposes the upper directly.
// It does nothing when nothing is mounted.
func (b *Build) Unmount() error {
	b.mu.Lock()
	defer b.mu.Unlock()
	if b.closed {
		return ErrClosed
	}
	if !b.mounted {
		return nil
	}
	ctx, cancel := context.WithTimeout(context.Background(), 10*time.Minute)
	defer cancel()
	_, data, err := b.request(ctx, enc{gbOpUnmount}, gbPull)
	if err != nil {
		return err
	}
	b.mounted = false
	return b.applyPull(data)
}

// applyPull decodes a gbPull reply's str-encoded upper tar and extracts
// it over the host upper.
func (b *Build) applyPull(data []byte) error {
	d := dec{b: data}
	tar := []byte(d.str())
	if d.err != nil {
		return fmt.Errorf("sandbox: guest build: pull: %w", d.err)
	}
	return gbHostUntar(tar, b.upper)
}

// Run executes script as /proc/self/fd/3 (a sealed memfd, needing a #!
// line naming an interpreter of the root) in a chrooted child of the
// helper: argv as given, environment exactly env, cwd /, umask 022, stdin
// /dev/null, stdout and stderr copied to log (nil discards). After
// timeout (none when <= 0) the script is killed with SIGKILL and every
// process it left behind dies with the pid namespace teardown. A script
// that cannot be executed is reported as exit status 127 with an
// "execve: <error>" line on log, as apk does.
func (b *Build) Run(script []byte, argv, env []string, log io.Writer, timeout time.Duration) (BuildResult, error) {
	if len(argv) == 0 {
		return BuildResult{}, errors.New("sandbox: empty argv")
	}
	if log == nil {
		log = io.Discard
	}
	b.mu.Lock()
	defer b.mu.Unlock()
	if b.closed {
		return BuildResult{}, errors.New("sandbox: build sandbox is closed")
	}
	payload := enc{gbOpRun}.str(string(script)).strs(argv).strs(env)
	if timeout > 0 {
		payload = payload.num(uint64(timeout))
	} else {
		payload = payload.num(0)
	}
	if err := b.send(context.Background(), payload); err != nil {
		return BuildResult{}, err
	}
	// The helper enforces the real timeout; the host bound only fences a
	// wedged exec, so it is the script timeout plus a generous grace.
	ctx := context.Background()
	var cancel context.CancelFunc = func() {}
	if timeout > 0 {
		ctx, cancel = context.WithTimeout(ctx, timeout+2*time.Minute)
	}
	defer cancel()
	for {
		op, data, err := b.next(ctx)
		if err != nil {
			return BuildResult{}, err
		}
		switch op {
		case gbLog:
			if _, err := log.Write([]byte(gbStr(data))); err != nil {
				return BuildResult{}, fmt.Errorf("sandbox: build log: %w", err)
			}
		case gbResult:
			d := dec{b: data}
			res := BuildResult{Exit: int(d.num()), Signal: int(d.num()), TimedOut: d.num() == 1}
			if d.err != nil {
				return BuildResult{}, d.err
			}
			return res, nil
		case gbErr:
			return BuildResult{}, errors.New("sandbox: guest build: " + gbStr(data))
		}
	}
}

// Close ends the helper exec — pulling the upper back first when the root
// is still mounted — and destroys the guest sandbox. Further calls are a
// no-op.
func (b *Build) Close() error {
	b.mu.Lock()
	if b.closed {
		b.mu.Unlock()
		return nil
	}
	b.closed = true
	b.mu.Unlock()
	var first error
	ctx, cancel := context.WithTimeout(context.Background(), 10*time.Minute)
	if b.mounted {
		if _, data, err := b.request(ctx, enc{gbOpUnmount}, gbPull); err == nil {
			b.mounted = false
			if uerr := b.applyPull(data); uerr != nil {
				first = uerr
			}
		} else {
			first = err
		}
	}
	// Best effort: a dead helper has already lost its request lane.
	_ = b.send(ctx, enc{gbOpQuit})
	_ = b.ed.SendEnd(ctx, 1)
	cancel()
	releaseConn(b.conn)
	if err := b.sb.Close(); err != nil && first == nil {
		first = err
	}
	return first
}

// gbStr decodes a reply payload's single string.
func gbStr(b []byte) string {
	d := dec{b: b}
	return d.str()
}

// gbHostTar streams a host directory as a tar: regular files, directories
// and symlinks natively, the placeholder xattrs of a pulled upper back as
// device entries and the opaque marker as a SCHILY record.
func gbHostTar(root string) ([]byte, error) {
	var buf bytes.Buffer
	tw := tar.NewWriter(&buf)
	err := filepath.WalkDir(root, func(path string, d fs.DirEntry, err error) error {
		if err != nil {
			return err
		}
		rel, err := filepath.Rel(root, path)
		if err != nil || rel == "." {
			return err
		}
		fi, err := d.Info()
		if err != nil {
			return err
		}
		var link string
		if fi.Mode()&os.ModeSymlink != 0 {
			link, err = os.Readlink(path)
			if err != nil {
				return err
			}
		}
		hdr, err := tar.FileInfoHeader(fi, link)
		if err != nil {
			return err
		}
		hdr.Name = filepath.ToSlash(rel)
		switch {
		case fi.IsDir():
			if gbXattr(path, opaqueXattrTar) {
				hdr.Xattrs = map[string]string{opaqueXattrTar: "y"}
			}
		case fi.Mode().IsRegular():
			if gbXattr(path, whiteoutXattrName) {
				hdr.Typeflag, hdr.Size = tar.TypeChar, 0
				hdr.Devmajor, hdr.Devminor = 0, 0
			} else if node, ok := gbXattrValue(path, devnodeXattrName); ok {
				tf, maj, min, perr := gbParseDevnode(string(node))
				if perr != nil {
					return perr
				}
				hdr.Typeflag, hdr.Size = tf, 0
				hdr.Devmajor, hdr.Devminor = int64(maj), int64(min)
			}
		case fi.Mode()&os.ModeNamedPipe != 0:
			hdr.Typeflag = tar.TypeFifo
		case !fi.Mode().IsRegular() && fi.Mode()&os.ModeSymlink == 0:
			return nil // sockets and devices have no host representation
		}
		if err := tw.WriteHeader(hdr); err != nil {
			return err
		}
		if hdr.Typeflag != tar.TypeReg {
			return nil
		}
		f, restore, err := gbReadFile(path, fi.Mode())
		if err != nil {
			return err
		}
		_, err = io.Copy(tw, f)
		f.Close()
		restore()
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

// gbReadFile opens path for reading, borrowing owner-read when the file
// denies it: farm entries are hardlinks to content-addressed objects the
// store keeps under their manifest mode (an execute-only suid helper has
// no owner-read bit), so the open gets a temporary chmod that the restore
// func reverts — verify checks the object inode mode against its name.
func gbReadFile(path string, mode os.FileMode) (*os.File, func(), error) {
	f, err := os.Open(path)
	if err == nil {
		return f, func() {}, nil
	}
	if !errors.Is(err, fs.ErrPermission) || mode&0o400 != 0 {
		return nil, nil, err
	}
	if cerr := os.Chmod(path, mode|0o400); cerr != nil {
		return nil, nil, err
	}
	f, err = os.Open(path)
	if err != nil {
		_ = os.Chmod(path, mode)
		return nil, nil, err
	}
	return f, func() { _ = os.Chmod(path, mode) }, nil
}

// gbHostUntar replaces dir's contents with a pulled tar: the guest's real
// device nodes and fifo become placeholder files bearing the marker
// xattrs isWhiteout and the push path re-encode.
func gbHostUntar(data []byte, dir string) error {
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
	put := func(target string) (*os.File, error) {
		if err := os.MkdirAll(filepath.Dir(target), 0o755); err != nil {
			return nil, err
		}
		return os.OpenFile(target, os.O_WRONLY|os.O_CREATE|os.O_TRUNC, 0o666)
	}
	tr := tar.NewReader(bytes.NewReader(data))
	for {
		hdr, err := tr.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			head := data
			if len(head) > 96 {
				head = head[:96]
			}
			return fmt.Errorf("sandbox: guest build: untar %w (head %q)", err, head)
		}
		name := filepath.FromSlash(hdr.Name)
		if !filepath.IsLocal(name) {
			return fmt.Errorf("sandbox: tar entry %q escapes the directory", hdr.Name)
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
			f, err := put(target)
			if err != nil {
				return err
			}
			_, err = io.Copy(f, tr)
			cerr := f.Close()
			if err == nil {
				err = cerr
			}
			if err == nil {
				err = os.Chmod(target, gbFileMode(mode))
			}
			if err != nil {
				return err
			}
		case tar.TypeSymlink:
			if err := os.MkdirAll(filepath.Dir(target), 0o755); err != nil {
				return err
			}
			os.Remove(target)
			if err := os.Symlink(hdr.Linkname, target); err != nil {
				return err
			}
		case tar.TypeChar, tar.TypeBlock, tar.TypeFifo:
			if hdr.Typeflag == tar.TypeFifo {
				if err := os.MkdirAll(filepath.Dir(target), 0o755); err != nil {
					return err
				}
				os.Remove(target)
				if err := unix.Mkfifo(target, mode); err != nil {
					return err
				}
				break
			}
			// A device node cannot be recreated on the host: keep it as a
			// zero-size placeholder carrying the marker xattr the next
			// push turns back into a real node.
			f, err := put(target)
			if err != nil {
				return err
			}
			if err := f.Close(); err != nil {
				return err
			}
			if err := os.Chmod(target, gbFileMode(mode)); err != nil {
				return err
			}
			var name2 string
			var val []byte
			if hdr.Devmajor == 0 && hdr.Devminor == 0 && hdr.Typeflag == tar.TypeChar {
				name2, val = whiteoutXattrName, []byte("y")
			} else {
				kind := "c"
				if hdr.Typeflag == tar.TypeBlock {
					kind = "b"
				}
				name2 = devnodeXattrName
				val = []byte(fmt.Sprintf("%s:%d:%d", kind, hdr.Devmajor, hdr.Devminor))
			}
			if err := unix.Setxattr(target, name2, val, 0); err != nil {
				return fmt.Errorf("sandbox: setxattr %s on %s: %w", name2, name, err)
			}
		default:
			continue
		}
		for k, v := range hdr.Xattrs {
			if err := unix.Setxattr(target, k, []byte(v), 0); err != nil {
				return fmt.Errorf("sandbox: setxattr %s on %s: %w", k, name, err)
			}
		}
	}
	for i := len(dirModes) - 1; i >= 0; i-- {
		if err := os.Chmod(dirModes[i].path, gbFileMode(dirModes[i].mode)); err != nil {
			return err
		}
	}
	return nil
}

// gbFileMode is permission bits plus the setuid/setgid/sticky mode bits
// as an os.FileMode.
func gbFileMode(m uint32) os.FileMode {
	fm := os.FileMode(m & 0o777)
	if m&0o4000 != 0 {
		fm |= os.ModeSetuid
	}
	if m&0o2000 != 0 {
		fm |= os.ModeSetgid
	}
	if m&0o1000 != 0 {
		fm |= os.ModeSticky
	}
	return fm
}

// gbXattr reports whether path carries the marker xattr.
func gbXattr(path, name string) bool {
	_, err := unix.Getxattr(path, name, nil)
	return err == nil
}

func gbXattrValue(path, name string) ([]byte, bool) {
	buf := make([]byte, 64)
	n, err := unix.Getxattr(path, name, buf)
	if err != nil {
		return nil, false
	}
	return buf[:n], true
}

// gbParseDevnode reads the "c|b:major:minor" of a devnode placeholder.
func gbParseDevnode(s string) (byte, int, int, error) {
	parts := strings.Split(s, ":")
	if len(parts) != 3 || (parts[0] != "c" && parts[0] != "b") {
		return 0, 0, 0, fmt.Errorf("sandbox: bad devnode marker %q", s)
	}
	maj, err := strconv.Atoi(parts[1])
	if err != nil {
		return 0, 0, 0, fmt.Errorf("sandbox: bad devnode marker %q", s)
	}
	min, err := strconv.Atoi(parts[2])
	if err != nil {
		return 0, 0, 0, fmt.Errorf("sandbox: bad devnode marker %q", s)
	}
	tf := byte(tar.TypeChar)
	if parts[0] == "b" {
		tf = tar.TypeBlock
	}
	return tf, maj, min, nil
}
