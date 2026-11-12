package sandbox

import (
	"fmt"
	"syscall"
	"unsafe"

	"golang.org/x/sys/unix"
)

// denyVsock installs a seccomp filter rejecting socket(AF_VSOCK, …) with
// EACCES. AF_VSOCK is not namespaced by CLONE_NEWNET, so without this a
// no_net workload could still open a vsock connection to the host
// forwarder and bypass NoNet; net-enabled workloads have no legitimate
// vsock use either — egress goes through the broker's TCP loopback
// proxy. Installed after PR_SET_NO_NEW_PRIVS in the sandbox init, so it
// is inherited by every sandbox child and cannot be removed.
func denyVsock() error {
	const (
		// BPF
		ldW   = 0x20 // BPF_LD|BPF_W|BPF_ABS
		jmpEq = 0x15 // BPF_JMP|BPF_JEQ|BPF_K
		ret   = 0x06 // BPF_RET|BPF_K

		// seccomp_data offsets
		offNr   = 0
		offArch = 4
		offArg0 = 16

		// return actions
		retAllow     = 0x7FFF0000
		retKillProc  = 0x80000000
		retErrnoBase = 0x00050000

		errnoEACCES    = 13
		afVsock        = 40
		archAArch64    = 0xC00000B7 // AUDIT_ARCH_AARCH64
		archX86_64     = 0xC000003E // AUDIT_ARCH_X86_64
		nrSocketA64    = 198        // __NR_socket on arm64
		nrSocketX86_64 = 41         // __NR_socket on amd64

		prSetSeccomp      = 22
		seccompModeFilter = 2
	)

	// Labeled program — jump offsets resolved below, not by hand.
	type insn struct {
		code   uint16
		k      uint32
		jt, jf string // labels; "" = next instruction
		label  string
	}
	prog := []insn{
		{code: ldW, k: offArch},
		{code: jmpEq, k: archAArch64, jt: "a64nr", jf: "x64arch"},
		// arm64: nr==socket && arg0==AF_VSOCK → deny
		{code: ldW, k: offNr, label: "a64nr"},
		{code: jmpEq, k: nrSocketA64, jt: "a64arg", jf: "allow"},
		{code: ldW, k: offArg0, label: "a64arg"},
		{code: jmpEq, k: afVsock, jt: "deny", jf: "allow"},
		// x86_64: same check
		{code: jmpEq, k: archX86_64, jt: "x64nr", jf: "kill", label: "x64arch"},
		{code: ldW, k: offNr, label: "x64nr"},
		{code: jmpEq, k: nrSocketX86_64, jt: "x64arg", jf: "allow"},
		{code: ldW, k: offArg0, label: "x64arg"},
		{code: jmpEq, k: afVsock, jt: "deny", jf: "allow"},
		{code: ret, k: retAllow, label: "allow"},
		{code: ret, k: retErrnoBase | errnoEACCES, label: "deny"},
		{code: ret, k: retKillProc, label: "kill"},
	}
	idx := map[string]int{}
	for i, in := range prog {
		if in.label != "" {
			idx[in.label] = i
		}
	}
	flat := make([]unix.SockFilter, len(prog))
	for i, in := range prog {
		resolve := func(l string) uint8 {
			if l == "" {
				return 0
			}
			off := idx[l] - (i + 1)
			if off < 0 || off > 255 {
				panic("bad jump")
			}
			return uint8(off)
		}
		flat[i] = unix.SockFilter{Code: in.code, K: in.k,
			Jt: resolve(in.jt), Jf: resolve(in.jf)}
	}
	fprog := unix.SockFprog{Len: uint16(len(flat)), Filter: &flat[0]}
	_, _, errno := syscall.RawSyscall6(syscall.SYS_PRCTL, prSetSeccomp,
		seccompModeFilter, uintptr(unsafe.Pointer(&fprog)), 0, 0, 0)
	if errno != 0 {
		return fmt.Errorf("prctl(PR_SET_SECCOMP): %w", errno)
	}
	return nil
}
