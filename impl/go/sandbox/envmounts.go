//go:build linux

package sandbox

import (
	"errors"
	"fmt"
	"io/fs"
	"os"
	"path/filepath"
	"strconv"
	"syscall"
)

// mountEnvLayers is steps 1-6 of spec/env.md 8.2, run by the init in its
// mount namespace cloned from the template root R: the sandbox tmpfs, the
// root overlay over the identity layer and the env tree, the project
// overlay at its real path, /proc, /dev, the scratch directories, $HOME,
// the host paths, then pivot_root into the root overlay. It returns O_PATH
// descriptors of the project's upper layer, the project as seen inside,
// and the root's upper layer.
func mountEnvLayers(sizeArg, project, tree, idDir, home string, hostPaths []string) ([]int, error) {
	size, err := strconv.ParseInt(sizeArg, 10, 64)
	if err != nil || size <= 0 {
		return nil, fmt.Errorf("bad tmpfs size %q", sizeArg)
	}
	const a = sandboxTmpfsMountDir
	const r = a + "/r"
	// 1.
	err = syscall.Mount("tmpfs", a, "tmpfs", 0, "size="+sizeArg+",mode=0755")
	if err != nil {
		return nil, mountErr("mount tmpfs", err)
	}
	for _, d := range []string{"u", "w", "pu", "pw", "r"} {
		err = syscall.Mkdir(a+"/"+d, 0o755)
		if err != nil {
			return nil, fmt.Errorf("tmpfs %s: %w", d, err)
		}
	}
	// 2.
	err = syscall.Mount("overlay", r, "overlay", 0, "lowerdir="+idDir+":"+tree+",upperdir="+a+"/u,workdir="+a+"/w,userxattr")
	if err != nil {
		return nil, mountErr("mount overlay on /", err)
	}
	// 3. The project is the template's bind at its real path; the overlay
	// names it through a descriptor (paths may hold ',' or ':').
	lowerFD, lowerMode, err := openDir(project)
	if err != nil {
		return nil, err
	}
	defer syscall.Close(lowerFD)
	err = syscall.Chmod(a+"/pu", lowerMode)
	if err != nil {
		return nil, fmt.Errorf("chmod upper: %w", err)
	}
	err = os.MkdirAll(r+project, 0o755)
	if err != nil {
		return nil, fmt.Errorf("mount point %s: %w", project, err)
	}
	err = overlay(r+project, lowerFD, a+"/pu", a+"/pw")
	if err != nil {
		return nil, err
	}
	// 4.
	err = ensureDir(r+"/proc", 0o555, false)
	if err == nil {
		err = syscall.Mount("proc", r+"/proc", "proc", syscall.MS_NOSUID|syscall.MS_NODEV|syscall.MS_NOEXEC, "")
		if err != nil {
			err = mountErr("mount proc", err)
		}
	}
	if err != nil {
		return nil, err
	}
	err = mountDev(r)
	if err != nil {
		return nil, err
	}
	for _, d := range []string{"/tmp", "/var/tmp", "/dev/shm"} {
		err = ensureDir(r+d, 0o1777, true)
		if err != nil {
			return nil, err
		}
	}
	_, err = os.Lstat(r + home)
	if errors.Is(err, fs.ErrNotExist) {
		err = os.MkdirAll(filepath.Dir(r+home), 0o755)
		if err == nil {
			err = syscall.Mkdir(r+home, 0o700)
		}
		if err == nil {
			err = syscall.Chmod(r+home, 0o700)
		}
	}
	if err != nil {
		return nil, fmt.Errorf("$HOME %s: %w", home, err)
	}
	// 5.
	for _, p := range hostPaths {
		st, err := os.Stat(p)
		if err != nil {
			return nil, fmt.Errorf("host path %s: %w", p, err)
		}
		err = mountPoint(r+p, st.IsDir())
		if err == nil {
			err = roBind(p, r+p, true)
		}
		if err != nil {
			return nil, err
		}
	}
	pu, err := openPath(a + "/pu")
	if err != nil {
		return nil, fmt.Errorf("open upper: %w", err)
	}
	merged, err := openPath(r + project)
	if err != nil {
		syscall.Close(pu)
		return nil, fmt.Errorf("open overlay: %w", err)
	}
	u, err := openPath(a + "/u")
	if err != nil {
		syscall.Close(pu)
		syscall.Close(merged)
		return nil, fmt.Errorf("open root upper: %w", err)
	}
	fds := []int{pu, merged, u}
	// 6. pivot_root(".", ".") stacks the old root on the new one, so it
	// can be detached without a directory in the root overlay.
	err = syscall.Chdir(r)
	if err == nil {
		err = syscall.PivotRoot(".", ".")
	}
	if err == nil {
		err = syscall.Unmount(".", syscall.MNT_DETACH)
	}
	if err == nil {
		err = syscall.Chdir("/")
	}
	if err != nil {
		closeFDs(fds)
		return nil, fmt.Errorf("pivot_root: %w", err)
	}
	return fds, nil
}

// ensureDir makes p a directory with mode (created with its parents when
// missing). An existing directory is changed only when force is set and
// its mode differs, so the root's upper layer gets no needless copy-up.
func ensureDir(p string, mode uint32, force bool) error {
	var st syscall.Stat_t
	err := syscall.Stat(p, &st)
	if err == nil {
		if !force || st.Mode&0o7777 == mode {
			return nil
		}
		err = syscall.Chmod(p, mode)
	} else {
		err = os.MkdirAll(filepath.Dir(p), 0o755)
		if err == nil {
			err = syscall.Mkdir(p, 0o700)
		}
		if err == nil {
			err = syscall.Chmod(p, mode)
		}
	}
	if err != nil {
		return fmt.Errorf("%s: %w", p, err)
	}
	return nil
}

// mountDev builds r/dev (spec/env.md 8.2 step 4): the six nodes bound from
// the template, a private devpts, the standard symlinks and dev/shm.
func mountDev(r string) error {
	dev := r + "/dev"
	err := ensureDir(dev, 0o755, false)
	if err != nil {
		return err
	}
	for _, n := range devNodes {
		err = bindFile("/.sting/dev/"+n, dev+"/"+n)
		if err != nil {
			return err
		}
	}
	err = ensureDir(dev+"/pts", 0o755, false)
	if err == nil {
		err = syscall.Mount("devpts", dev+"/pts", "devpts", syscall.MS_NOSUID|syscall.MS_NOEXEC, "newinstance,ptmxmode=0666,mode=0620")
		if err != nil {
			err = mountErr("mount devpts", err)
		}
	}
	if err != nil {
		return err
	}
	for _, l := range [][2]string{{"ptmx", "pts/ptmx"}, {"fd", "/proc/self/fd"}, {"stdin", "/proc/self/fd/0"}, {"stdout", "/proc/self/fd/1"}, {"stderr", "/proc/self/fd/2"}} {
		err = os.Symlink(l[1], dev+"/"+l[0])
		if err != nil && !errors.Is(err, fs.ErrExist) {
			return fmt.Errorf("dev/%s: %w", l[0], err)
		}
	}
	return nil
}
