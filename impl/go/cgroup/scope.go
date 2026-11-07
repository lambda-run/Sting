//go:build linux

// Package cgroup gives the sandboxes of a session the memory limits of
// spec/env.md section 8.5: a delegated transient scope from the systemd
// user manager (requested over D-Bus, standard library only), a template
// leaf, and one leaf per sandbox with its own memory.max, no swap, group
// OOM kills and a pids limit.
package cgroup

import (
	"bufio"
	"errors"
	"net"
	"os"
	"strconv"
	"strings"
	"syscall"
	"time"
)

// Root is where cgroup v2 must be mounted.
const Root = "/sys/fs/cgroup"

const (
	cgroup2Magic = 0x63677270
	callTimeout  = 25 * time.Second // the sd-bus default method timeout
)

// Unavailable is a reason why the session runs without cgroup limits;
// Error returns the reason of spec/env.md section 8.5 verbatim.
type Unavailable struct{ Reason string }

func (e *Unavailable) Error() string { return e.Reason }

// Warning is the line printed once per session when cgroups are
// unavailable (without a trailing newline).
func Warning(reason string) string {
	return "sting: warning: per-sandbox memory limits are unavailable: " + reason + "; sandboxes are capped only by their tmpfs size and their pages can be swapped to disk"
}

func unavailable(reason string) error { return &Unavailable{Reason: reason} }

const (
	reasonNoV2      = "cgroup v2 is not mounted at /sys/fs/cgroup"
	reasonNoRuntime = "$XDG_RUNTIME_DIR is not set"
	reasonNoManager = "no systemd user manager"
	reasonNoOnBus   = "the user bus has no systemd user manager"
	reasonNoMemory  = "the memory controller is not delegated"
)

// scopeRequest holds every input of the scope request, so tests can
// point it at other sockets.
type scopeRequest struct {
	cgroupRoot string
	runtimeDir string
	busAddress string // $DBUS_SESSION_BUS_ADDRESS
	private    string // empty: <runtimeDir>/systemd/private
	euid       int
	pid        int
	budget     uint64
}

// StartScope asks the systemd user manager for the transient scope
// "sting-<pid>.scope" holding pid (the template) with Delegate=yes,
// MemoryMax=budget and MemorySwapMax=0, and waits until its job is done.
// Every failure is an *Unavailable.
func StartScope(pid int, budget uint64) error {
	slice, err := benchmarkSlice()
	if err != nil {
		return err
	}
	if slice != "" {
		err = benchmarkAncestry(pid, slice, false)
		if err != nil {
			return err
		}
	}
	err = scopeRequest{
		cgroupRoot: Root,
		runtimeDir: os.Getenv("XDG_RUNTIME_DIR"),
		busAddress: os.Getenv("DBUS_SESSION_BUS_ADDRESS"),
		euid:       os.Geteuid(),
		pid:        pid,
		budget:     budget,
	}.start()
	if err == nil && slice != "" {
		err = benchmarkAncestry(pid, slice, true)
	}
	return err
}

// The benchmark driver creates an exclusive slice and starts its case worker
// inside it. This private routing hook keeps new delegated scopes beneath that
// same accounting ancestor; it cannot move a process out of its existing slice.
func benchmarkSlice() (string, error) {
	slice := os.Getenv("STING_BENCH_SLICE")
	if slice == "" {
		return "", nil
	}
	const prefix = "stingbench"
	const suffix = ".slice"
	if len(slice) != len(prefix)+32+len(suffix) || !strings.HasPrefix(slice, prefix) || !strings.HasSuffix(slice, suffix) {
		return "", unavailable("invalid STING_BENCH_SLICE")
	}
	for _, c := range slice[len(prefix) : len(prefix)+32] {
		if !(c >= '0' && c <= '9' || c >= 'a' && c <= 'f') {
			return "", unavailable("invalid STING_BENCH_SLICE")
		}
	}
	return slice, nil
}

func benchmarkAncestry(pid int, slice string, scoped bool) error {
	data, err := os.ReadFile("/proc/" + strconv.Itoa(pid) + "/cgroup")
	if err != nil {
		return unavailable("cannot verify benchmark cgroup ancestry: " + err.Error())
	}
	want := "/" + slice + "/"
	if scoped {
		want += scopeName(pid)
	}
	for line := range strings.SplitSeq(string(data), "\n") {
		if !strings.HasPrefix(line, "0::/") {
			continue
		}
		path := line[3:]
		at := strings.Index(path, want)
		if at >= 0 && (!scoped || at+len(want) == len(path) || path[at+len(want)] == '/') {
			return nil
		}
	}
	return unavailable("benchmark scope is outside its dedicated accounting slice")
}

func (q scopeRequest) start() error {
	var st syscall.Statfs_t
	err := syscall.Statfs(q.cgroupRoot, &st)
	if err != nil || st.Type != cgroup2Magic {
		return unavailable(reasonNoV2)
	}
	if q.runtimeDir == "" {
		return unavailable(reasonNoRuntime)
	}
	private := q.private
	if private == "" {
		private = q.runtimeDir + "/systemd/private"
	}
	err = q.over(private, false)
	if !errors.Is(err, errNoPeer) {
		return err
	}
	err = q.over(q.busPath(), true)
	if errors.Is(err, errNoPeer) {
		return unavailable(reasonNoManager)
	}
	return err
}

// busPath is the first unix:path= address of $DBUS_SESSION_BUS_ADDRESS,
// else $XDG_RUNTIME_DIR/bus.
func (q scopeRequest) busPath() string {
	for addr := range strings.SplitSeq(q.busAddress, ";") {
		rest, ok := strings.CutPrefix(addr, "unix:")
		if !ok {
			continue
		}
		for kv := range strings.SplitSeq(rest, ",") {
			v, ok := strings.CutPrefix(kv, "path=")
			if ok {
				return unescapeAddr(v)
			}
		}
	}
	return q.runtimeDir + "/bus"
}

// unescapeAddr decodes the %XX escapes of a D-Bus address value.
func unescapeAddr(s string) string {
	if !strings.Contains(s, "%") {
		return s
	}
	b := make([]byte, 0, len(s))
	for i := 0; i < len(s); i++ {
		if s[i] == '%' && i+2 < len(s) && isHex(s[i+1]) && isHex(s[i+2]) {
			b = append(b, unhex(s[i+1])<<4|unhex(s[i+2]))
			i += 2
			continue
		}
		b = append(b, s[i])
	}
	return string(b)
}

func isHex(c byte) bool {
	return c >= '0' && c <= '9' || c >= 'a' && c <= 'f' || c >= 'A' && c <= 'F'
}

func unhex(c byte) byte {
	switch {
	case c >= 'a':
		return c - 'a' + 10
	case c >= 'A':
		return c - 'A' + 10
	}
	return c - '0'
}

// errNoPeer: no usable peer on this socket (connection refused or
// missing, or the SASL exchange failed); the next socket is tried.
var errNoPeer = errors.New("no peer")

func (q scopeRequest) over(path string, bus bool) error {
	c, err := net.DialTimeout("unix", path, callTimeout)
	if err != nil {
		return errNoPeer
	}
	defer c.Close()
	_ = c.SetDeadline(time.Now().Add(callTimeout))
	return converse(c, bus, q.euid, q.pid, q.budget)
}

// converse runs the whole exchange on a connected stream. It returns
// errNoPeer when authentication fails, *Unavailable otherwise.
func converse(c net.Conn, bus bool, euid, pid int, budget uint64) error {
	out := authBytes(euid)
	if !bus {
		out = append(out, startTransientUnitMsg(1, 0, pid, budget)...)
	}
	_, err := c.Write(out)
	if err != nil {
		return errNoPeer
	}
	r := bufio.NewReader(c)
	if !readOK(r) {
		return errNoPeer
	}
	serial := uint32(1)
	if bus {
		_, err = c.Write(busCalls(pid, budget))
		if err != nil {
			return unavailable(reasonNoManager)
		}
		serial = 3
	}
	job := ""
	results := map[string]string{}
	for {
		m, err := readMsg(r)
		if err != nil {
			return unavailable(reasonNoManager)
		}
		switch {
		case (m.typ == msgReturn || m.typ == msgError) && m.replySerial != 0 && m.replySerial < serial:
			// Hello or AddMatch.
			if m.typ == msgError {
				return unavailable(reasonNoManager)
			}
		case m.typ == msgError && m.replySerial == serial:
			return refusal(m)
		case m.typ == msgReturn && m.replySerial == serial:
			a, ok := m.args("o")
			if !ok {
				return unavailable(reasonNoManager)
			}
			job = a[0]
		case m.typ == msgSignal && m.member == "JobRemoved" && m.iface == managerIface && m.path == systemdPath:
			a, ok := m.args("uoss")
			if ok {
				results[a[1]] = a[3]
			}
		}
		if job == "" {
			continue
		}
		result, ok := results[job]
		if !ok {
			continue
		}
		if result != "done" {
			return unavailable(`the scope job ended with "` + result + `"`)
		}
		return nil
	}
}

func refusal(m *msg) error {
	if m.errName == "org.freedesktop.DBus.Error.ServiceUnknown" || m.errName == "org.freedesktop.DBus.Error.NameHasNoOwner" {
		return unavailable(reasonNoOnBus)
	}
	text := ""
	a, ok := m.args("s")
	if ok {
		text = a[0]
	}
	return unavailable("systemd refused the scope: " + m.errName + ": " + text)
}

// readOK reads the server's SASL answer, which must be "OK <guid>\r\n".
func readOK(r *bufio.Reader) bool {
	line := make([]byte, 0, 40)
	for len(line) < 512 {
		c, err := r.ReadByte()
		if err != nil {
			return false
		}
		line = append(line, c)
		if c == '\n' {
			s := string(line)
			return strings.HasPrefix(s, "OK ") && strings.HasSuffix(s, "\r\n")
		}
	}
	return false
}
