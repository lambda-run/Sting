package fsat

import (
	"bufio"
	"encoding/hex"
	"errors"
	"os"
	"path/filepath"
	"runtime"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"testing"

	"golang.org/x/sys/unix"
)

func beneathVectors(t *testing.T, file string, columns int, fn func([]string)) int {
	t.Helper()
	f, err := os.Open("../../../../spec/vectors/" + file)
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	scanner := bufio.NewScanner(f)
	count := 0
	for scanner.Scan() {
		if strings.HasPrefix(scanner.Text(), "#") {
			continue
		}
		fields := strings.Split(scanner.Text(), "\t")
		if len(fields) != columns || fields[1] != "accept" && fields[1] != "reject" {
			t.Fatal("invalid filesystem vector")
		}
		fn(fields)
		count++
	}
	if scanner.Err() != nil {
		t.Fatal(scanner.Err())
	}
	return count
}

func TestBeneathDarwinReleaseVectors(t *testing.T) {
	count := beneathVectors(t, "fs-beneath-release.tsv", 3, func(fields []string) {
		release := fields[2]
		if release == "-" {
			release = ""
		}
		if beneathDarwinRelease(release) != (fields[1] == "accept") {
			t.Fatal("release vector:", fields[0])
		}
	})
	if count != 18 {
		t.Fatal("missing release vectors:", count)
	}
}

func beneathFixture(t *testing.T) (string, int) {
	t.Helper()
	parent := t.TempDir()
	for _, path := range []string{"root", "root/sub", "root/sp ace", "outside"} {
		err := os.Mkdir(filepath.Join(parent, path), 0700)
		if err != nil {
			t.Fatal(err)
		}
	}
	for _, path := range []string{"root/file", "root/sub/file", "root/sub/mutable", "root/sp ace/é", "root/truncate"} {
		put(t, filepath.Join(parent, path), "inside")
	}
	put(t, filepath.Join(parent, "outside/file"), "outside")
	put(t, filepath.Join(parent, "outside/mutable"), "outside")
	for name, target := range map[string]string{"leaf": "file", "link": "sub", "escape": "../outside", "abs": filepath.Join(parent, "outside/file")} {
		err := os.Symlink(target, filepath.Join(parent, "root", name))
		if err != nil {
			t.Fatal(err)
		}
	}
	f, err := os.Open(filepath.Join(parent, "root"))
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { f.Close() })
	return parent, int(f.Fd())
}

func beneathSupported(t *testing.T, fd int) bool {
	t.Helper()
	opened, err := OpenBeneath(fd, "file", unix.O_RDONLY, 0)
	if runtime.GOOS == "darwin" && errors.Is(err, unix.ENOTSUP) {
		return false
	}
	if err != nil {
		t.Fatal("native beneath unavailable:", err)
	}
	unix.Close(opened)
	return true
}

func TestOpenBeneathSharedVectors(t *testing.T) {
	parent, rootfd := beneathFixture(t)
	supported := beneathSupported(t, rootfd)
	flagValues := map[string]int{"read": unix.O_RDONLY, "write": unix.O_WRONLY, "create": unix.O_CREAT, "truncate": unix.O_TRUNC, "append": unix.O_APPEND,
		"exclusive": unix.O_EXCL, "directory": unix.O_DIRECTORY, "nofollow": unix.O_NOFOLLOW, "nonblock": unix.O_NONBLOCK, "invalid": 1 << 30, "access-invalid": unix.O_ACCMODE}
	count := beneathVectors(t, "fs-beneath.tsv", 5, func(fields []string) {
		var path []byte
		var err error
		if fields[2] != "-" {
			path, err = hex.DecodeString(fields[2])
			if err != nil {
				t.Fatal(err)
			}
		}
		flags := 0
		for _, flag := range strings.Split(fields[3], ",") {
			value, ok := flagValues[flag]
			if !ok {
				t.Fatal("unknown vector flag")
			}
			flags |= value
		}
		mode, err := strconv.ParseUint(fields[4], 8, 32)
		if err != nil {
			t.Fatal(err)
		}
		fd, err := OpenBeneath(rootfd, string(path), flags, uint32(mode))
		accept := supported && fields[1] == "accept"
		if (err == nil) != accept {
			t.Fatalf("%s: fd=%d err=%v", fields[0], fd, err)
		}
		if fd >= 0 {
			fdflags, err := unix.FcntlInt(uintptr(fd), unix.F_GETFD, 0)
			if err != nil || fdflags&unix.FD_CLOEXEC == 0 {
				t.Fatal("descriptor not CLOEXEC")
			}
			unix.Close(fd)
		}
		if !supported && fields[1] == "accept" && err != unix.ENOTSUP {
			t.Fatal("unsupported kernel did not fail closed:", err)
		}
	})
	if count != 31 {
		t.Fatal("missing path vectors:", count)
	}
	if content(t, filepath.Join(parent, "outside/file")) != "outside" || content(t, filepath.Join(parent, "root/file")) != "inside" {
		t.Fatal("rejected path changed contents")
	}
	if supported {
		if content(t, filepath.Join(parent, "root/truncate")) != "" {
			t.Fatal("truncate not applied")
		}
		st, err := os.Stat(filepath.Join(parent, "root/new"))
		if err != nil || st.Mode().Perm() != 0600 {
			t.Fatal("creation mode changed:", err)
		}
	} else {
		_, err := os.Stat(filepath.Join(parent, "root/new"))
		if !os.IsNotExist(err) || content(t, filepath.Join(parent, "root/truncate")) != "inside" {
			t.Fatal("unsupported kernel performed mutation")
		}
	}
}

func TestOpenBeneathRootBindingAndBadInputs(t *testing.T) {
	parent, rootfd := beneathFixture(t)
	for _, bad := range []int{-1, Cwd} {
		fd, err := OpenBeneath(bad, "file", unix.O_RDONLY, 0)
		if fd != -1 || err != unix.EINVAL {
			t.Fatal("ambient/invalid root accepted")
		}
	}
	fd, err := OpenBeneath(rootfd, strings.Repeat("x", 4096), unix.O_RDONLY, 0)
	if fd != -1 || err != unix.ENAMETOOLONG {
		t.Fatal("unbounded path accepted")
	}
	if !beneathSupported(t, rootfd) {
		t.Skip("Darwin kernel older than verified minimum: mutations rejected")
	}
	plain, err := OpenBeneath(rootfd, "file", unix.O_RDONLY, 0)
	if err != nil {
		t.Fatal(err)
	}
	fd, err = OpenBeneath(plain, "file", unix.O_RDONLY, 0)
	unix.Close(plain)
	if fd != -1 || err != unix.ENOTDIR {
		t.Fatal("non-directory root accepted:", err)
	}
	err = os.Rename(filepath.Join(parent, "root"), filepath.Join(parent, "moved"))
	if err != nil {
		t.Fatal(err)
	}
	err = os.Symlink("outside", filepath.Join(parent, "root"))
	if err != nil {
		t.Fatal(err)
	}
	fd, err = OpenBeneath(rootfd, "file", unix.O_RDONLY, 0)
	if err != nil {
		t.Fatal(err)
	}
	f := os.NewFile(uintptr(fd), "anchored-file")
	data := make([]byte, 6)
	_, err = f.Read(data)
	f.Close()
	if err != nil || string(data) != "inside" {
		t.Fatal("root descriptor followed replacement")
	}
	closed, err := unix.Dup(rootfd)
	if err != nil {
		t.Fatal(err)
	}
	unix.Close(closed)
	fd, err = OpenBeneath(closed, "file", unix.O_RDONLY, 0)
	if fd != -1 || err != unix.EBADF {
		t.Fatal("closed descriptor accepted:", err)
	}
}

func TestOpenBeneathRejectsSymlinkSwapRace(t *testing.T) {
	parent, rootfd := beneathFixture(t)
	if !beneathSupported(t, rootfd) {
		t.Skip("Darwin kernel older than verified minimum: no secure lookup offered")
	}
	const iterations = 2000
	var stopped atomic.Bool
	var swaps atomic.Int64
	started := make(chan struct{})
	errors := make(chan error, 1)
	var startOnce sync.Once
	var wg sync.WaitGroup
	wg.Add(1)
	go func() {
		defer wg.Done()
		defer startOnce.Do(func() { close(started) })
		check := func(err error) bool {
			if err != nil {
				errors <- err
				return false
			}
			return true
		}
		for !stopped.Load() {
			if !check(os.Rename(filepath.Join(parent, "root/sub"), filepath.Join(parent, "root/parked"))) {
				return
			}
			if !check(os.Symlink("../outside", filepath.Join(parent, "root/sub"))) {
				return
			}
			swaps.Add(1)
			startOnce.Do(func() { close(started) })
			if !check(os.Remove(filepath.Join(parent, "root/sub"))) {
				return
			}
			if !check(os.Rename(filepath.Join(parent, "root/parked"), filepath.Join(parent, "root/sub"))) {
				return
			}
		}
	}()
	defer func() {
		stopped.Store(true)
		wg.Wait()
		select {
		case err := <-errors:
			t.Error("swap fixture failed:", err)
		default:
		}
		if swaps.Load() == 0 {
			t.Error("symlink attack never ran")
		}
		if content(t, filepath.Join(parent, "outside/mutable")) != "outside" {
			t.Error("raced truncate escaped root")
		}
	}()
	<-started
	for i := 0; i < iterations; i++ {
		if i%4 == 0 {
			fd, err := OpenBeneath(rootfd, "sub/mutable", unix.O_WRONLY|unix.O_TRUNC, 0)
			if err == nil {
				unix.Close(fd)
			} else if !beneathRaceError(err) {
				t.Fatal("unexpected truncate race error:", err)
			}
		}
		fd, err := OpenBeneath(rootfd, "sub/file", unix.O_RDONLY, 0)
		if err != nil {
			if !beneathRaceError(err) {
				t.Fatal("unexpected read race error:", err)
			}
			continue
		}
		f := os.NewFile(uintptr(fd), "raced-file")
		data := make([]byte, 7)
		n, err := f.Read(data)
		f.Close()
		if err != nil || string(data[:n]) != "inside" {
			t.Fatal("symlink race escaped root:", err)
		}
	}
}

func beneathRaceError(err error) bool {
	return err == unix.ENOENT || err == unix.ENOTDIR || err == unix.ELOOP || err == unix.EACCES || err == unix.EXDEV || err == unix.EAGAIN
}
