// vminit — the production no-NIC guest's initramfs /init. It brings up the
// minimal mount table, hands off to the broker daemon on the host-private
// vsock port and reports fatal boots on the console. It is the only process;
// if the broker exits the guest halts.
package main

import (
	"compress/gzip"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"syscall"
	"unsafe"

	"golang.org/x/sys/unix"
)

func mount(fstype, target, source string, flags uintptr) {
	if err := syscall.Mount(source, target, fstype, flags, ""); err != nil {
		fmt.Fprintf(os.Stderr, "vminit: mount %s: %v\n", target, err)
	}
}

func main() {
	mount("proc", "/proc", "proc", 0)
	mount("sysfs", "/sys", "sysfs", 0)
	mount("devtmpfs", "/dev", "devtmpfs", 0)
	mount("tmpfs", "/tmp", "tmpfs", 0)
	mount("tmpfs", "/run", "tmpfs", 0)
	mount("tmpfs", "/var", "tmpfs", 0)

	// Load the virtio-vsock modules — AF_VSOCK is the only host↔guest
	// transport; the modules are gzip'd .ko images in the initramfs.
	for _, m := range []string{"vsock", "vmw_vsock_virtio_transport_common",
		"vmw_vsock_virtio_transport"} {
		loadModule("/modules/" + m + ".ko.gz")
	}

	// The kernel delivers everything after the "--" cmdline separator to
	// init as os.Args[1:] — the daemon's flags verbatim. Pass them through.
	cmd := exec.Command("/sbin/sting-vmbroker", os.Args[1:]...)
	cmd.Stdout, cmd.Stderr, cmd.Stdin = os.Stdout, os.Stderr, os.Stdin
	cmd.Env = os.Environ()
	if err := cmd.Run(); err != nil {
		fmt.Fprintf(os.Stderr, "vminit: broker exited: %v\n", err)
	}
	_ = syscall.Reboot(syscall.LINUX_REBOOT_CMD_POWER_OFF)
	for {
		select {}
	}
}

// loadModule decompresses a gzip'd kernel module and installs it via
// init_module; failures are reported but non-fatal (the transport may be
// built-in or already loaded).
func loadModule(path string) {
	f, err := os.Open(path)
	if err != nil {
		return
	}
	gz, err := gzip.NewReader(f)
	if err != nil {
		f.Close()
		return
	}
	data, err := io.ReadAll(gz)
	gz.Close()
	f.Close()
	if err != nil {
		return
	}
	// finit_module needs the .ko on a real fd — write the decompressed
	// image to tmpfs, open it, and hand the fd to the kernel.
	tmp := "/tmp/" + filepath.Base(path)[:len(filepath.Base(path))-3]
	if err := os.WriteFile(tmp, data, 0o600); err != nil {
		fmt.Fprintf(os.Stderr, "vminit: write %s: %v\n", tmp, err)
		return
	}
	ko, err := os.Open(tmp)
	if err != nil {
		return
	}
	defer ko.Close()
	// param_values is a const char* — NULL faults the kernel's copy; a
	// pointer to an empty NUL string loads the module with no params.
	empty := []byte{0}
	_, _, errno := unix.RawSyscall(unix.SYS_FINIT_MODULE, ko.Fd(),
		uintptr(unsafe.Pointer(&empty[0])), 0)
	if errno != 0 && errno != unix.EEXIST {
		fmt.Fprintf(os.Stderr, "vminit: load %s: %v\n", path, errno)
	}
}
