//go:build linux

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
	"strings"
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

	// devtmpfs has no fd convenience links; bash process substitution and
	// shells that reopen stdio through /dev/fd need them (the shell
	// contract's report path uses <(compgen ...) substitutions).
	for _, l := range [][2]string{
		{"/proc/self/fd", "/dev/fd"},
		{"/proc/self/fd/0", "/dev/stdin"},
		{"/proc/self/fd/1", "/dev/stdout"},
		{"/proc/self/fd/2", "/dev/stderr"},
	} {
		if err := os.Symlink(l[0], l[1]); err != nil {
			fmt.Fprintf(os.Stderr, "vminit: symlink %s: %v\n", l[1], err)
		}
	}

	// Load the virtio-vsock modules — AF_VSOCK is the only host↔guest
	// transport; the modules are gzip'd .ko images in the initramfs.
	// virtio_mmio first: arm64 VZ exposes the socket device on the
	// device-tree virtio-mmio transport, and the vsock transport driver
	// only binds once the device is registered.
	for _, m := range []string{"virtio_mmio", "vsock", "vmw_vsock_virtio_transport_common",
		"vmw_vsock_virtio_transport", "overlay"} {
		loadModule("/modules/" + m + ".ko.gz")
	}
	// lo must be up for sandbox↔broker loopback traffic — the CONNECT proxy
	// and any intra-guest service live on 127.0.0.1, and a fresh netns
	// brings lo up only when told.
	loUp()
	devs, _ := filepath.Glob("/sys/bus/virtio/devices/*/device")
	for _, dev := range devs {
		if id, err := os.ReadFile(dev); err == nil {
			drv, _ := os.Readlink(filepath.Join(filepath.Dir(dev), "driver"))
			fmt.Fprintf(os.Stderr, "vminit: virtio device %s id=%s driver=%s\n",
				dev, id[:len(id)-1], filepath.Base(drv))
		}
	}
	if mods, err := os.ReadFile("/proc/modules"); err == nil {
		fmt.Fprintf(os.Stderr, "vminit: modules:\n%s", mods)
	}

	// Daemon args come from /etc/sting/daemon.args (baked into the
	// initramfs): one flag per whitespace token, "#" comments ignored.
	// The kernel's "--" argv splitting can't carry the full flag set.
	args := os.Args[1:]
	if data, err := os.ReadFile("/etc/sting/daemon.args"); err == nil {
		for _, tok := range strings.Fields(string(data)) {
			if !strings.HasPrefix(tok, "#") {
				args = append(args, tok)
			}
		}
	}
	cmd := exec.Command("/sbin/sting-vmbroker", args...)
	// The virtio-console can backpressure-block the daemon's stderr once
	// the ring fills; keep its log on tmpfs and dump it on exit instead.
	brokerLog, lerr := os.OpenFile("/var/log/vmbroker.log",
		os.O_CREATE|os.O_WRONLY|os.O_TRUNC, 0o644)
	cmd.Stdout, cmd.Stdin = os.Stdout, os.Stdin
	// Tee the broker's log to the file AND the console — a guest-side
	// rejection is otherwise invisible on the host.
	if lerr == nil {
		cmd.Stderr = io.MultiWriter(brokerLog, os.Stderr)
	} else {
		cmd.Stderr = os.Stderr
	}
	cmd.Env = os.Environ()
	if err := cmd.Run(); err != nil {
		fmt.Fprintf(os.Stderr, "vminit: broker exited: %v\n", err)
	}
	_ = syscall.Reboot(syscall.LINUX_REBOOT_CMD_POWER_OFF)
	for {
		select {}
	}
}

// loUp brings the loopback interface up via SIOCSIFFLAGS — equivalent to
// `ip link set lo up` without an ip binary in the initramfs.
func loUp() {
	fd, err := unix.Socket(unix.AF_INET, unix.SOCK_DGRAM, 0)
	if err != nil {
		fmt.Fprintf(os.Stderr, "vminit: lo socket: %v\n", err)
		return
	}
	defer unix.Close(fd)
	var ifr [40]byte
	copy(ifr[:], "lo")
	if _, _, errno := unix.Syscall(unix.SYS_IOCTL, uintptr(fd),
		unix.SIOCGIFFLAGS, uintptr(unsafe.Pointer(&ifr[0]))); errno != 0 {
		fmt.Fprintf(os.Stderr, "vminit: lo getflags: %v\n", errno)
		return
	}
	flags := *(*uint32)(unsafe.Pointer(&ifr[16]))
	*(*uint32)(unsafe.Pointer(&ifr[16])) = flags | unix.IFF_UP | unix.IFF_RUNNING
	if _, _, errno := unix.Syscall(unix.SYS_IOCTL, uintptr(fd),
		unix.SIOCSIFFLAGS, uintptr(unsafe.Pointer(&ifr[0]))); errno != 0 {
		fmt.Fprintf(os.Stderr, "vminit: lo setflags: %v\n", errno)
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
