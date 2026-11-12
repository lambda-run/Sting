package vmwire

import (
	"bytes"
	"encoding/binary"
	"errors"
	"strings"
)

const RequestPrefixSize = 64
const MaxExecBytes = 128 << 10
const MaxExecItems = 256
const MaxExecString = 32768

type Operation uint8

const (
	CreateSandbox Operation = 1 + iota
	ExecSandbox
	DestroySandbox
	DiffSandbox
	// CommitSandbox snapshots a target's workspace into a named guest env;
	// LoadSandbox copies a named env's content into the target's workspace.
	CommitSandbox
	LoadSandbox
	// ListEnvs lists the broker's named env snapshots (empty body); the
	// result JSON rides a /var/sting sidecar like the diff entries do.
	ListEnvs
	// ManageEnv applies one env maintenance action — stat, diff, gc or
	// rollback — to the broker's named env snapshots.
	ManageEnv
)

const AllOperations uint8 = 255

var ErrRequest = errors.New("vmwire: invalid or unsupported broker request")

type CreateRequest struct {
	Project, Environment [32]byte
	Contract             Contract
	// Flags carries per-sandbox options; ShareNetns runs the sandbox in the
	// broker's network namespace so the guest loopback forwarder is reachable
	// (a private netns otherwise keeps loopback down).
	Flags CreateFlag
}

type CreateFlag uint32

const ShareNetns CreateFlag = 1

// ExecUnconfined runs this sandbox's exec'd children directly in the
// broker's context instead of the confined namespace sandbox: mounts,
// overlay layers and chroots become possible. It exists for the guest
// build helper — the deployment frontend is trusted to decide how much
// isolation its own workloads get, and every other spawn stays confined.
const ExecUnconfined CreateFlag = 2

type EnvEntry struct{ Name, Value string }

// ExecRequest names guest-only channels and a canonical guest-relative cwd.
// Strings are Linux byte strings, not host paths or automatically inherited env.
type ExecRequest struct {
	Stdin, Stdout, Stderr uint32
	PTY                   bool
	Rows, Cols            uint16
	Cwd                   string
	Argv                  []string
	Env                   []EnvEntry // strictly byte-sorted, unique names
}

// EnvRequest carries the ref name a CommitSandbox/LoadSandbox applies to.
type EnvRequest struct{ Name string }

// EnvAction selects the maintenance a ManageEnv applies to envs under the
// broker's <workspaceRoot>/envs.
type EnvAction uint8

const (
	// EnvStat returns a bounded file manifest of envs/<Name>.
	EnvStat EnvAction = 1 + iota
	// EnvDiff diffs the trees envs/<Name> and envs/<Name2>.
	EnvDiff
	// EnvGC drops stale commit/rollback leftovers and entries that can
	// never be a valid env snapshot.
	EnvGC
	// EnvRollback swaps envs/<Name> with its previous commit generation.
	EnvRollback
)

// ManageEnvRequest carries the action a ManageEnv applies and its env ref
// operands (Name2 only for EnvDiff).
type ManageEnvRequest struct {
	Action      EnvAction
	Name, Name2 string
}

type BrokerRequest struct {
	Binding
	Target    [16]byte
	Operation Operation
	Create    *CreateRequest
	Exec      *ExecRequest
	Env       *EnvRequest
	Manage    *ManageEnvRequest
	Baseline  [32]byte
}

// RequestPolicy is supplied from trusted session/target ownership, never a
// received request. This pure check does not prove readiness, attest enforcement,
// track replay, allocate resources, or authorize host Apply. Those owners must
// exist before dispatch; no endpoint is enabled by this codec.
type RequestPolicy struct {
	Binding
	Target                         [16]byte
	Project, Environment, Baseline [32]byte // exact locally owned content grants
	Contract                       Contract
	Allowed                        uint8 // bit (operation-1); zero denies everything
}

func (r BrokerRequest) Check(policy RequestPolicy) error {
	_, err := r.bodySize()
	if err != nil || !policy.Binding.valid() || !nonzero(policy.Target[:8]) || !policy.Contract.valid() ||
		policy.Allowed&^AllOperations != 0 || policy.Allowed&(1<<uint(r.Operation-1)) == 0 ||
		r.Binding != policy.Binding || !bytes.Equal(r.Target[:8], policy.Target[:8]) ||
		(r.Create != nil && (r.Create.Contract != policy.Contract || r.Create.Project != policy.Project || r.Create.Environment != policy.Environment)) ||
		(r.Operation == DiffSandbox && r.Baseline != policy.Baseline) ||
		((r.Operation == CommitSandbox || r.Operation == LoadSandbox) && (r.Env == nil || !envRefName(r.Env.Name))) {
		return ErrRequest
	}
	return nil
}

func byteString(s string, max int) bool { return len(s) <= max && strings.IndexByte(s, 0) < 0 }

func requestCwd(s string) bool {
	if !byteString(s, 4096) {
		return false
	}
	if s == "" {
		return true
	}
	start, depth := 0, 0
	for i := 0; i <= len(s); i++ {
		if i == len(s) || s[i] == '/' {
			part := s[start:i]
			depth++
			if len(part) == 0 || len(part) > 255 || part == "." || part == ".." || depth > 64 {
				return false
			}
			start = i + 1
		}
	}
	return true
}

// envRefName validates a commit/load env ref: a plain directory name, no
// slash — the broker maps it under <workspaceRoot>/envs/<name>.
func envRefName(s string) bool {
	return EnvRefName(s)
}

// EnvRefName reports whether s is a valid env ref name; the broker uses
// the same grammar when scanning its env store.
func EnvRefName(s string) bool {
	if len(s) == 0 || len(s) > 255 || s[0] == '.' {
		return false
	}
	for i := range len(s) {
		b := s[i]
		if !(b >= 'A' && b <= 'Z') && !(b >= 'a' && b <= 'z') && !(b >= '0' && b <= '9') &&
			b != '.' && b != '_' && b != '-' {
			return false
		}
	}
	return true
}

func envName(s string) bool {
	if len(s) == 0 || len(s) > 255 {
		return false
	}
	for i := range len(s) {
		b := s[i]
		if b != '_' && !(b >= 'A' && b <= 'Z') && !(b >= 'a' && b <= 'z') && !(i != 0 && b >= '0' && b <= '9') {
			return false
		}
	}
	return true
}

func (r BrokerRequest) bodySize() (int, error) {
	if !r.Binding.valid() || !nonzero(r.Target[:]) {
		return 0, ErrRequest
	}
	switch r.Operation {
	case CreateSandbox:
		if r.Create == nil || r.Exec != nil || r.Env != nil || r.Manage != nil || nonzero(r.Baseline[:]) || !nonzero(r.Create.Project[:]) ||
			!nonzero(r.Create.Environment[:]) || !r.Create.Contract.valid() {
			return 0, ErrRequest
		}
		return 96, nil
	case DestroySandbox, ListEnvs:
		if r.Create == nil && r.Exec == nil && r.Env == nil && r.Manage == nil && !nonzero(r.Baseline[:]) {
			return 0, nil
		}
	case DiffSandbox:
		if r.Create == nil && r.Exec == nil && r.Env == nil && r.Manage == nil && nonzero(r.Baseline[:]) {
			return 32, nil
		}
	case CommitSandbox, LoadSandbox:
		if r.Create == nil && r.Exec == nil && r.Env != nil && r.Manage == nil && !nonzero(r.Baseline[:]) &&
			envRefName(r.Env.Name) {
			return 2 + len(r.Env.Name), nil
		}
	case ManageEnv:
		m := r.Manage
		if r.Create != nil || r.Exec != nil || r.Env != nil || m == nil || nonzero(r.Baseline[:]) {
			return 0, ErrRequest
		}
		switch m.Action {
		case EnvStat, EnvRollback:
			if envRefName(m.Name) && m.Name2 == "" {
				return 3 + len(m.Name), nil
			}
		case EnvDiff:
			if envRefName(m.Name) && envRefName(m.Name2) {
				return 5 + len(m.Name) + len(m.Name2), nil
			}
		case EnvGC:
			if m.Name == "" && m.Name2 == "" {
				return 1, nil
			}
		}
	case ExecSandbox:
		e := r.Exec
		if r.Create != nil || r.Env != nil || r.Manage != nil || e == nil || nonzero(r.Baseline[:]) || len(e.Argv) == 0 || len(e.Argv) > MaxExecItems ||
			len(e.Env) > MaxExecItems || e.Argv[0] == "" || !requestCwd(e.Cwd) || e.Stdin == 0 || e.Stdout == 0 || e.Stdin == e.Stdout {
			return 0, ErrRequest
		}
		if (e.PTY && (e.Stderr != 0 || e.Rows == 0 || e.Cols == 0 || e.Rows > 4096 || e.Cols > 4096)) ||
			(!e.PTY && (e.Stderr == 0 || e.Stderr == e.Stdin || e.Stderr == e.Stdout || e.Rows != 0 || e.Cols != 0)) {
			return 0, ErrRequest
		}
		n := 28 + len(e.Cwd)
		for _, arg := range e.Argv {
			if !byteString(arg, MaxExecString) {
				return 0, ErrRequest
			}
			n += 4 + len(arg)
		}
		previous := ""
		for _, entry := range e.Env {
			if !envName(entry.Name) || entry.Name <= previous || !byteString(entry.Value, MaxExecString) {
				return 0, ErrRequest
			}
			previous = entry.Name
			n += 4 + len(entry.Name) + len(entry.Value)
		}
		if n <= MaxExecBytes {
			return n, nil
		}
	}
	return 0, ErrRequest
}

func (r BrokerRequest) MarshalBinary() ([]byte, error) {
	n, err := r.bodySize()
	if err != nil {
		return nil, err
	}
	p := make([]byte, RequestPrefixSize+n)
	p[0], p[1] = 1, byte(r.Operation)
	binary.BigEndian.PutUint32(p[4:8], uint32(n))
	copy(p[8:24], r.Session[:])
	copy(p[24:40], r.Incarnation[:])
	copy(p[40:56], r.Target[:])
	b := p[RequestPrefixSize:]
	switch r.Operation {
	case CreateSandbox:
		copy(b[:32], r.Create.Project[:])
		copy(b[32:64], r.Create.Environment[:])
		binary.BigEndian.PutUint64(b[64:72], uint64(r.Create.Contract.Capabilities))
		binary.BigEndian.PutUint64(b[72:80], r.Create.Contract.MemoryBytes)
		binary.BigEndian.PutUint32(b[80:84], r.Create.Contract.Pids)
		binary.BigEndian.PutUint32(b[84:88], uint32(r.Create.Flags))
	case DiffSandbox:
		copy(b, r.Baseline[:])
	case CommitSandbox, LoadSandbox:
		binary.BigEndian.PutUint16(b[:2], uint16(len(r.Env.Name)))
		copy(b[2:], r.Env.Name)
	case ManageEnv:
		m := r.Manage
		b[0] = byte(m.Action)
		off := 1
		for _, name := range []string{m.Name, m.Name2} {
			if name == "" {
				continue
			}
			binary.BigEndian.PutUint16(b[off:off+2], uint16(len(name)))
			off += 2 + copy(b[off+2:], name)
		}
	case ExecSandbox:
		e := r.Exec
		binary.BigEndian.PutUint32(b[:4], e.Stdin)
		binary.BigEndian.PutUint32(b[4:8], e.Stdout)
		binary.BigEndian.PutUint32(b[8:12], e.Stderr)
		if e.PTY {
			b[12] = 1
		}
		binary.BigEndian.PutUint16(b[16:18], e.Rows)
		binary.BigEndian.PutUint16(b[18:20], e.Cols)
		binary.BigEndian.PutUint16(b[20:22], uint16(len(e.Argv)))
		binary.BigEndian.PutUint16(b[22:24], uint16(len(e.Env)))
		binary.BigEndian.PutUint16(b[24:26], uint16(len(e.Cwd)))
		off := 28 + copy(b[28:], e.Cwd)
		for _, arg := range e.Argv {
			binary.BigEndian.PutUint32(b[off:off+4], uint32(len(arg)))
			off += 4 + copy(b[off+4:], arg)
		}
		for _, entry := range e.Env {
			binary.BigEndian.PutUint16(b[off:off+2], uint16(len(entry.Name)))
			binary.BigEndian.PutUint16(b[off+2:off+4], uint16(len(entry.Value)))
			off += 4
			off += copy(b[off:], entry.Name)
			off += copy(b[off:], entry.Value)
		}
	}
	return p, nil
}

// DecodeRequest accepts a complete payload, not arbitrary host pointers/fds.
// Returned strings own their bytes. All errors are private and body-free.
func DecodeRequest(p []byte) (BrokerRequest, error) {
	bad := func() (BrokerRequest, error) { return BrokerRequest{}, ErrRequest }
	if len(p) < RequestPrefixSize || len(p) > RequestPrefixSize+MaxExecBytes || p[0] != 1 ||
		nonzero(p[2:4]) || nonzero(p[56:64]) || uint64(binary.BigEndian.Uint32(p[4:8])) != uint64(len(p)-RequestPrefixSize) {
		return bad()
	}
	r := BrokerRequest{Operation: Operation(p[1])}
	copy(r.Session[:], p[8:24])
	copy(r.Incarnation[:], p[24:40])
	copy(r.Target[:], p[40:56])
	return decodeRequestBody(r, p[RequestPrefixSize:])
}

// Shared typed body grammar only. Each version validates its own envelope first.
func decodeRequestBody(r BrokerRequest, b []byte) (BrokerRequest, error) {
	bad := func() (BrokerRequest, error) { return BrokerRequest{}, ErrRequest }
	switch r.Operation {
	case CreateSandbox:
		if len(b) != 96 || nonzero(b[88:96]) {
			return bad()
		}
		flags := CreateFlag(binary.BigEndian.Uint32(b[84:88]))
		if flags&^(ShareNetns|ExecUnconfined) != 0 {
			return bad()
		}
		r.Create = &CreateRequest{Contract: Contract{Capabilities(binary.BigEndian.Uint64(b[64:72])), binary.BigEndian.Uint64(b[72:80]), binary.BigEndian.Uint32(b[80:84])},
			Flags: flags}
		copy(r.Create.Project[:], b[:32])
		copy(r.Create.Environment[:], b[32:64])
	case DestroySandbox, ListEnvs:
		if len(b) != 0 {
			return bad()
		}
	case ManageEnv:
		if len(b) < 1 {
			return bad()
		}
		m := &ManageEnvRequest{Action: EnvAction(b[0])}
		switch m.Action {
		case EnvStat, EnvRollback:
			if len(b) < 3 || int(binary.BigEndian.Uint16(b[1:3])) != len(b)-3 {
				return bad()
			}
			m.Name = string(b[3:])
		case EnvDiff:
			if len(b) < 3 {
				return bad()
			}
			k1 := int(binary.BigEndian.Uint16(b[1:3]))
			if len(b)-3 < k1+2 {
				return bad()
			}
			k2 := int(binary.BigEndian.Uint16(b[3+k1 : 5+k1]))
			if k1+5+k2 != len(b) {
				return bad()
			}
			m.Name, m.Name2 = string(b[3:3+k1]), string(b[5+k1:])
		case EnvGC:
			if len(b) != 1 {
				return bad()
			}
		default:
			return bad()
		}
		r.Manage = m
	case DiffSandbox:
		if len(b) != 32 {
			return bad()
		}
		copy(r.Baseline[:], b)
	case CommitSandbox, LoadSandbox:
		if len(b) < 2 || int(binary.BigEndian.Uint16(b[:2])) != len(b)-2 || !envRefName(string(b[2:])) {
			return bad()
		}
		r.Env = &EnvRequest{Name: string(b[2:])}
	case ExecSandbox:
		if len(b) < 28 || b[12] > 1 || nonzero(b[13:16]) || nonzero(b[26:28]) {
			return bad()
		}
		argc, envc, cwd := int(binary.BigEndian.Uint16(b[20:22])), int(binary.BigEndian.Uint16(b[22:24])), int(binary.BigEndian.Uint16(b[24:26]))
		if argc == 0 || argc > MaxExecItems || envc > MaxExecItems || cwd > 4096 || len(b)-28 < cwd+4*argc+4*envc {
			return bad()
		}
		e := &ExecRequest{Stdin: binary.BigEndian.Uint32(b[:4]), Stdout: binary.BigEndian.Uint32(b[4:8]), Stderr: binary.BigEndian.Uint32(b[8:12]),
			PTY: b[12] == 1, Rows: binary.BigEndian.Uint16(b[16:18]), Cols: binary.BigEndian.Uint16(b[18:20]),
			Cwd: string(b[28 : 28+cwd]), Argv: make([]string, argc), Env: make([]EnvEntry, envc)}
		off := 28 + cwd
		for i := range argc {
			if len(b)-off < 4 {
				return bad()
			}
			n := uint64(binary.BigEndian.Uint32(b[off : off+4]))
			off += 4
			if n > MaxExecString || n > uint64(len(b)-off) {
				return bad()
			}
			e.Argv[i] = string(b[off : off+int(n)])
			off += int(n)
		}
		for i := range envc {
			if len(b)-off < 4 {
				return bad()
			}
			kn, vn := int(binary.BigEndian.Uint16(b[off:off+2])), int(binary.BigEndian.Uint16(b[off+2:off+4]))
			off += 4
			if kn > 255 || vn > MaxExecString || kn+vn > len(b)-off {
				return bad()
			}
			e.Env[i] = EnvEntry{string(b[off : off+kn]), string(b[off+kn : off+kn+vn])}
			off += kn + vn
		}
		if off != len(b) {
			return bad()
		}
		r.Exec = e
	default:
		return bad()
	}
	_, err := r.bodySize()
	if err != nil {
		return bad()
	}
	return r, nil
}

// DecodeRequestFrame associates the payload with a request header. Sequence and
// request replay tracking must remain with the continuous ready-stream owner.
func DecodeRequestFrame(h Header, p []byte) (BrokerRequest, error) {
	if CheckRequestHeader(h) != nil || uint64(h.Length) != uint64(len(p)) {
		return BrokerRequest{}, ErrRequest
	}
	return DecodeRequest(p)
}

// CheckRequestHeader is usable as a decoder policy before payload allocation.
// It is only for a request-reading phase, not a substitute for session readiness.
func CheckRequestHeader(h Header) error {
	if !h.valid() || h.Kind != Request || h.Length < RequestPrefixSize || h.Length > RequestPrefixSize+MaxExecBytes {
		return ErrRequest
	}
	return nil
}
