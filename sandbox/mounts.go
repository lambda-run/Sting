package sandbox

import (
	"errors"
	"fmt"
	"io/fs"
	"os"
	"runtime"
	"slices"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"unsafe"
)

// mount_setattr(2), identical on every Linux architecture
// (reference/go-plan/repos/go.googlesource.com__sys/unix/zsysnum_linux_amd64.go:364,
// zsysnum_linux_arm64.go:307; flags from ztypes_linux.go:884-895,
// zerrors_linux.go:2088).
const (
	sysMountSetattr = 442

	atFDCWD              = -0x64 // ztypes_linux.go:884
	atSymlinkNofollow    = 0x100
	atNoAutomount        = 0x800
	atRecursive          = 0x8000
	mountAttrRdonly      = 0x1
	mountAttrSize        = 32 // struct mount_attr: attr_set, attr_clr, propagation, userns_fd
	writableScratchModes = 0o1777
)

// fdcwd is AT_FDCWD as a variable, so it converts to uintptr.
var fdcwd = atFDCWD

// mountLayers builds the sandbox inside the fresh user+mount namespace, so
// that every write lands in one size-capped tmpfs:
//
//  1. mounts become private and every existing mount read-only, except
//     the kernel's own trees (/proc, /sys, /dev) which keep their mode;
//     a fresh proc for the sandbox's pid namespace covers /proc;
//  2. a tmpfs (size= per reference/todo/docs/git.kernel.org/
//     Documentation__filesystems__tmpfs.rst:92) is mounted on /tmp; its
//     subdirectories hold the overlay layers and are bind-mounted on /tmp,
//     /var/tmp, /dev/shm and the user's runtime directory;
//  3. $HOME gets RAM overlays whose upper layers are discarded at Close:
//     one over $HOME, or per entry when submounts lie below it (homePlan);
//  4. the project gets the overlay that Diff and Apply read, at its own
//     path. Overlays are stacked shallowest path first, lowerdir naming
//     the real directories through descriptors opened before any mount.
//
// Overlay options and the user.overlay.* xattr namespace follow
// Documentation__filesystems__overlayfs.rst:882-885 ("userxattr ... useful
// for unprivileged mounting"). It returns O_PATH descriptors of the
// project's upper layer and overlay root.
func mountLayers(lower, home, runtimeDir, sizeArg string) (int, int, error) {
	size, err := strconv.ParseInt(sizeArg, 10, 64)
	if err != nil || size <= 0 {
		return -1, -1, fmt.Errorf("bad tmpfs size %q", sizeArg)
	}
	err = syscall.Mount("", "/", "", syscall.MS_REC|syscall.MS_PRIVATE, "")
	if err != nil {
		return -1, -1, mountErr("make mounts private", err)
	}
	lowerFD, lowerMode, err := openDir(lower)
	if err != nil {
		return -1, -1, err
	}
	defer syscall.Close(lowerFD)
	homeFD := -1
	if home != "" && home != lower {
		homeFD, _, err = openDir(home)
		if err != nil {
			return -1, -1, err
		}
		defer syscall.Close(homeFD)
	}

	mounts, err := readMountinfo()
	if err != nil {
		return -1, -1, err
	}
	// overlayfs refuses a lower directory with (locked) mounts below it.
	inside := pointsBelow(mounts, lower)
	if len(inside) > 0 {
		return -1, -1, fmt.Errorf("%s contains mount points (%s)", lower, inside[0])
	}
	err = readOnlyHost(mounts)
	if err != nil {
		return -1, -1, err
	}
	// Init is pid 1 of the sandbox's pid namespace: a /proc for that
	// namespace hides every host process. The kernel requires the flags
	// locked on the existing /proc (nosuid, nodev, noexec) on a new one.
	err = syscall.Mount("proc", "/proc", "proc", syscall.MS_NOSUID|syscall.MS_NODEV|syscall.MS_NOEXEC, "")
	if err != nil {
		return -1, -1, mountErr("mount proc", err)
	}
	var plan []string
	if homeFD >= 0 {
		plan, err = homePlan(homeFD, home, lower, pointsBelow(mounts, home))
		if err != nil {
			return -1, -1, err
		}
	}

	scratchFD, err := mountScratch(sizeArg)
	if err != nil {
		return -1, -1, err
	}
	defer syscall.Close(scratchFD)
	scratch := "/proc/self/fd/" + strconv.Itoa(scratchFD)
	// An overlay root takes its attributes from its upper directory.
	err = syscall.Chmod(scratch+"/upper", lowerMode)
	if err != nil {
		return -1, -1, fmt.Errorf("chmod upper: %w", err)
	}

	mountHome := func() error {
		base := "/proc/self/fd/" + strconv.Itoa(homeFD)
		// The plan's directories are disjoint, and most of an overlay
		// mount's cost is superblock setup outside the namespace lock, so
		// a few threads mount concurrently.
		const workers = 4
		prev := runtime.GOMAXPROCS(workers)
		defer runtime.GOMAXPROCS(prev)
		errs := make([]error, workers)
		var wg sync.WaitGroup
		for w := range workers {
			wg.Go(func() {
				for i := w; i < len(plan); i += workers {
					errs[w] = homeOverlay(scratch+"/home/"+strconv.Itoa(i), home+plan[i], base+plan[i])
					if errs[w] != nil {
						return
					}
				}
			})
		}
		wg.Wait()
		return errors.Join(errs...)
	}
	mountProject := func() error {
		return overlay(lower, lowerFD, scratch+"/upper", scratch+"/work")
	}
	switch {
	case homeFD < 0:
		err = mountProject()
	case strings.HasPrefix(home, lower+"/"):
		err = mountProject()
		if err == nil {
			err = mountHome()
		}
	default:
		err = mountHome()
		if err == nil {
			err = mountProject()
		}
	}
	if err != nil {
		return -1, -1, err
	}
	if runtimeDir != "" {
		err = coverRuntimeDir(scratch, runtimeDir)
		if err != nil {
			return -1, -1, err
		}
	}

	upper, err := openPath(scratch + "/upper")
	if err != nil {
		return -1, -1, fmt.Errorf("open upper: %w", err)
	}
	merged, err := openPath(lower)
	if err != nil {
		syscall.Close(upper)
		return -1, -1, fmt.Errorf("open overlay: %w", err)
	}
	err = syscall.Chdir("/")
	if err != nil {
		syscall.Close(upper)
		syscall.Close(merged)
		return -1, -1, err
	}
	return upper, merged, nil
}

func openDir(p string) (int, uint32, error) {
	var st syscall.Stat_t
	err := syscall.Stat(p, &st)
	if err != nil {
		return -1, 0, fmt.Errorf("stat %s: %w", p, err)
	}
	fd, err := openPath(p)
	if err != nil {
		return -1, 0, fmt.Errorf("open %s: %w", p, err)
	}
	return fd, st.Mode & 0o7777, nil
}

// mountEntry is one line of /proc/self/mountinfo.
type mountEntry struct {
	point string
	rw    bool // per-mount option
}

// readMountinfo parses /proc/self/mountinfo (proc(5): field 5 is the mount
// point with octal escapes, field 6 the per-mount options).
func readMountinfo() ([]mountEntry, error) {
	b, err := os.ReadFile("/proc/self/mountinfo")
	if err != nil {
		return nil, err
	}
	var out []mountEntry
	for line := range strings.Lines(string(b)) {
		f := strings.Fields(line)
		if len(f) < 6 {
			continue
		}
		rw := slices.Contains(strings.Split(f[5], ","), "rw")
		out = append(out, mountEntry{point: unescapeMount(f[4]), rw: rw})
	}
	return out, nil
}

// mountEscapes undoes the kernel's escaping of space, tab, newline and
// backslash in mount points (proc(5), /proc/[pid]/mountinfo).
var mountEscapes = strings.NewReplacer(`\040`, " ", `\011`, "\t", `\012`, "\n", `\134`, `\`)

func unescapeMount(s string) string { return mountEscapes.Replace(s) }

func under(p, dir string) bool {
	return p == dir || strings.HasPrefix(p, dir+"/")
}

// readOnlyHost makes every mount read-only, then restores write access on
// the mounts at or under /proc, /sys and /dev that had it (device nodes,
// PTYs and /proc stay usable). mount_setattr leaves locked flags alone.
func readOnlyHost(mounts []mountEntry) error {
	err := mountSetattr("/", atRecursive, mountAttrRdonly, 0)
	if err != nil {
		return fmt.Errorf("make mounts read-only: %w", setattrErr(err))
	}
	for _, m := range mounts {
		if !m.rw || !(under(m.point, "/proc") || under(m.point, "/sys") || under(m.point, "/dev")) {
			continue
		}
		err = mountSetattr(m.point, atNoAutomount|atSymlinkNofollow, 0, mountAttrRdonly)
		if err == syscall.ENOENT || err == syscall.EACCES {
			continue // not reachable by path, so not by sandbox processes either
		}
		if err != nil {
			return fmt.Errorf("keep %s writable: %w", m.point, err)
		}
	}
	return nil
}

func mountSetattr(path string, flags uintptr, set, clr uint64) error {
	p, err := syscall.BytePtrFromString(path)
	if err != nil {
		return err
	}
	attr := [4]uint64{set, clr, 0, 0}
	_, _, errno := syscall.Syscall6(sysMountSetattr, uintptr(fdcwd), uintptr(unsafe.Pointer(p)), flags, uintptr(unsafe.Pointer(&attr[0])), mountAttrSize, 0)
	if errno != 0 {
		return errno
	}
	return nil
}

func setattrErr(err error) error {
	if err == syscall.ENOSYS {
		return fmt.Errorf("%w (mount_setattr needs Linux >= 5.12, kernel is %s)", err, kernelRelease())
	}
	return err
}

// mountScratch mounts the sandbox's single tmpfs on /tmp, creates the
// layer and scratch directories in it, and bind-mounts the scratch ones on
// /tmp, /var/tmp and /dev/shm (1777, the latter two when they exist),
// which also hides the tmpfs root. It returns an O_PATH descriptor of the
// tmpfs root.
func mountScratch(sizeArg string) (int, error) {
	type bind struct {
		dir, target string
		mode        uint32
	}
	binds := []bind{{"tmp", "/tmp", writableScratchModes}}
	if isDir("/var/tmp") {
		binds = append(binds, bind{"var-tmp", "/var/tmp", writableScratchModes})
	}
	if isDir("/dev/shm") {
		binds = append(binds, bind{"shm", "/dev/shm", writableScratchModes})
	}
	err := syscall.Mount("tmpfs", "/tmp", "tmpfs", syscall.MS_NOSUID|syscall.MS_NODEV, "mode=0700,size="+sizeArg)
	if err != nil {
		return -1, mountErr("mount tmpfs", err)
	}
	fd, err := openPath("/tmp")
	if err != nil {
		return -1, fmt.Errorf("open tmpfs: %w", err)
	}
	root := "/proc/self/fd/" + strconv.Itoa(fd)
	for _, d := range []string{"upper", "work", "home"} {
		err = syscall.Mkdir(root+"/"+d, 0o700)
		if err != nil {
			syscall.Close(fd)
			return -1, fmt.Errorf("tmpfs %s: %w", d, err)
		}
	}
	for _, b := range binds {
		err = syscall.Mkdir(root+"/"+b.dir, 0o700)
		if err == nil {
			// Explicit chmod: the mkdir mode is filtered by the umask.
			err = syscall.Chmod(root+"/"+b.dir, b.mode)
		}
		if err != nil {
			syscall.Close(fd)
			return -1, fmt.Errorf("tmpfs %s: %w", b.dir, err)
		}
		err = syscall.Mount(root+"/"+b.dir, b.target, "", syscall.MS_BIND, "")
		if err != nil {
			syscall.Close(fd)
			return -1, mountErr("bind scratch on "+b.target, err)
		}
	}
	return fd, nil
}

func isDir(p string) bool {
	st, err := os.Stat(p)
	return err == nil && st.IsDir()
}

// overlay mounts an overlay at target with the directory open as lowerFD
// as its lower layer. A target missing from the current view (a path
// below the fresh /tmp) is created first.
func overlay(target string, lowerFD int, upper, work string) error {
	_, err := os.Stat(target)
	if errors.Is(err, fs.ErrNotExist) {
		err = os.MkdirAll(target, 0o755)
	}
	if err != nil {
		return fmt.Errorf("overlay target %s: %w", target, err)
	}
	opts := "lowerdir=/proc/self/fd/" + strconv.Itoa(lowerFD) + ",upperdir=" + upper + ",workdir=" + work + ",userxattr"
	err = syscall.Mount("overlay", target, "overlay", 0, opts)
	if err != nil {
		return mountErr("mount overlay on "+target, err)
	}
	return nil
}

// pointsBelow lists the distinct mount points strictly below dir, sorted.
func pointsBelow(mounts []mountEntry, dir string) []string {
	var out []string
	for _, m := range mounts {
		if strings.HasPrefix(m.point, dir+"/") {
			out = append(out, m.point)
		}
	}
	slices.Sort(out)
	return slices.Compact(out)
}

// homePlan lists the directories of home (as "" for home itself or
// "/rel") that get a discarded RAM overlay. overlayfs refuses a lower
// directory with mounts below it, so when submounts lie below home the
// overlays go on its entries instead, descending only into directories
// that contain submounts: their plain files and symlinks stay read-only,
// the submounts themselves stay in place (read-only), and the project
// directory is left to its own overlay. Entries are taken in bytewise
// order from the real directory (opened as homeFD before any mount);
// symlinks are never followed.
func homePlan(homeFD int, home, lower string, sub []string) ([]string, error) {
	if len(sub) == 0 {
		return []string{""}, nil
	}
	base := "/proc/self/fd/" + strconv.Itoa(homeFD)
	var plan []string
	var walk func(rel string) error
	walk = func(rel string) error {
		d, err := os.Open(base + rel)
		if err != nil {
			return fmt.Errorf("read %s: %w", home+rel, err)
		}
		names, err := d.Readdirnames(-1)
		d.Close()
		if err != nil {
			return fmt.Errorf("read %s: %w", home+rel, err)
		}
		slices.Sort(names)
		for _, name := range names {
			r := rel + "/" + name
			p := home + r
			fi, err := os.Lstat(base + r)
			if err != nil || !fi.IsDir() || p == lower {
				continue
			}
			_, isMount := slices.BinarySearch(sub, p)
			switch {
			case isMount:
			case slices.ContainsFunc(sub, func(q string) bool { return strings.HasPrefix(q, p+"/") }):
				err = walk(r)
				if err != nil {
					return err
				}
			default:
				plan = append(plan, r)
			}
		}
		return nil
	}
	err := walk("")
	return plan, err
}

// homeOverlay mounts a discarded RAM overlay of the real directory
// lowerPath at target, with its layers in the tmpfs directory layer.
func homeOverlay(layer, target, lowerPath string) error {
	for _, d := range []string{layer, layer + "/upper", layer + "/work"} {
		err := syscall.Mkdir(d, 0o700)
		if err != nil {
			return fmt.Errorf("tmpfs %s: %w", d, err)
		}
	}
	fd, mode, err := openDir(lowerPath)
	if err != nil {
		return err
	}
	defer syscall.Close(fd)
	err = syscall.Chmod(layer+"/upper", mode)
	if err != nil {
		return fmt.Errorf("chmod %s/upper: %w", layer, err)
	}
	return overlay(target, fd, layer+"/upper", layer+"/work")
}

// coverRuntimeDir mounts an empty 0700 directory of the tmpfs over the
// user's runtime directory, hiding the session socket, ssh/gpg agents and
// D-Bus. It is the last mount, so it also covers the directory when it
// lies below $HOME, the project or /tmp; a target missing from the fresh
// view (below /tmp) is created first.
func coverRuntimeDir(scratch, dir string) error {
	empty := scratch + "/run"
	err := syscall.Mkdir(empty, 0o700)
	if err == nil {
		err = syscall.Chmod(empty, 0o700)
	}
	if err == nil {
		err = os.MkdirAll(dir, 0o755)
	}
	if err != nil {
		return fmt.Errorf("cover %s: %w", dir, err)
	}
	err = syscall.Mount(empty, dir, "", syscall.MS_BIND, "")
	if err != nil {
		return mountErr("cover "+dir, err)
	}
	return nil
}
