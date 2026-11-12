//go:build !linux && !darwin

// Package sandbox reports the absence of its backend on platforms without
// Linux namespaces, overlayfs and cgroup v2: every constructor fails with
// a descriptive error instead of pretending isolation exists.
package sandbox

import (
	"errors"
	"io"
	"os"
	"runtime"
	"time"

	"github.com/lambda-run/Sting/cgroup"
	"github.com/lambda-run/Sting/proc"
	"github.com/lambda-run/Sting/types"
)

// ErrClosed reports use of a sandbox after Close.
var ErrClosed = errors.New("sandbox: closed")

// errUnavailable is why no sandbox can be created here (spec/env.md 8).
var errUnavailable = errors.New("sandbox: " + runtime.GOOS + " has no Linux user/mount namespaces, overlayfs or cgroup v2; sandboxed tool execution needs the guest backend, which is not implemented yet (run with --no-sandbox to use the host without isolation)")

type Options struct {
	// SizeBytes caps the tmpfs holding the writes; when 0, SizePercent
	// percent of MemAvailable (0 = 50%) is the cap. The template's budget
	// caps both.
	SizeBytes   int64
	SizePercent int
	// NoNet gives the sandbox its own network namespace with no usable
	// interface (loopback stays down): no network and no abstract Unix
	// sockets of the host.
	NoNet bool
	// Env mode: the materialized tree (a directory of a store tier) and
	// the id of its env (which names its identity layer).
	Tree  string
	EnvID string
}

// Sandbox is a placeholder: New never succeeds on this platform.
type Sandbox struct{}

// Supported reports that sandboxed execution is unavailable here; the
// result needs no probe.
func Supported() error { return errUnavailable }

// New cannot start a sandbox on this platform.
func New(lower string, opts Options) (*Sandbox, error) { return nil, errUnavailable }

// NewEnv cannot start a sandbox on this platform.
func NewEnv(lower string, cfg TemplateConfig, opts Options) (*Sandbox, error) {
	return nil, errUnavailable
}

// AtClose registers nothing: a Sandbox cannot exist.
func (s *Sandbox) AtClose(fn func()) {}

// OOM is never closed: no cgroup exists to kill the sandbox.
func (s *Sandbox) OOM() <-chan struct{} { return nil }

// OOMKilled is false: a Sandbox cannot exist.
func (s *Sandbox) OOMKilled() bool { return false }

// SizeBytes is 0.
func (s *Sandbox) SizeBytes() int64 { return 0 }

// EnvID is empty.
func (s *Sandbox) EnvID() string { return "" }

// Tree is empty.
func (s *Sandbox) Tree() string { return "" }

// IsEnv is false.
func (s *Sandbox) IsEnv() bool { return false }

// Template is nil.
func (s *Sandbox) Template() *Template { return nil }

// Environ is nil.
func (s *Sandbox) Environ(term string) []string { return nil }

// Spawn reports the missing backend.
func (s *Sandbox) Spawn(spec proc.Spec) (proc.Process, error) { return nil, errUnavailable }

// Lower is empty.
func (s *Sandbox) Lower() string { return "" }

// Path reports the missing backend.
func (s *Sandbox) Path(rel string) (string, error) { return "", errUnavailable }

// Root reports the missing backend.
func (s *Sandbox) Root() (*os.Root, error) { return nil, errUnavailable }

// Close is a no-op.
func (s *Sandbox) Close() error { return nil }

// Diff reports the missing backend.
func (s *Sandbox) Diff() ([]types.Change, error) { return nil, errUnavailable }

// Apply reports the missing backend and applies nothing.
func (s *Sandbox) Apply(paths []string, dest string) (int, error) { return 0, errUnavailable }

// RootEntry describes one changed path of a root's upper layer.
type RootEntry struct {
	Type   byte
	Mode   uint32 // permission bits (st_mode & 07777)
	Size   int64  // 'f'
	Path   string // relative to the root, slash-separated
	Target string // 'l'
}

// RootChanges reports the missing backend.
func (s *Sandbox) RootChanges(fn func(e RootEntry, open func() (*os.File, error)) error) error {
	return errUnavailable
}

type TemplateConfig struct {
	Env       bool     // sandbox.root = "env"; false = "host" (spec/env.md 8.6)
	Self      bool     // env.user = "self" (the caller mapped to itself); false = "root"
	HostPaths []string // env.host_paths
	HomeFiles []string // env.home_files
	RAMTier   string   // root of the RAM tier ("" = none)
	DiskTier  string   // root of the disk tier
	RootDir   string   // env mode: directory the template root R is mounted on (created here, removed by Close)
	Budget    int64    // sandbox.ram_budget in bytes; 0 = no cgroup scope; sizes are capped at it
}

// Template is a placeholder: StartTemplate never succeeds on this platform.
type Template struct{}

// StartTemplate cannot start a template on this platform.
func StartTemplate(cfg TemplateConfig) (*Template, error) { return nil, errUnavailable }

// Size reports the missing backend.
func (t *Template) Size(opts Options) (int64, error) { return 0, errUnavailable }

// New reports the missing backend.
func (t *Template) New(lower string, opts Options) (*Sandbox, error) {
	return nil, errUnavailable
}

// CgroupReason is the platform reason.
func (t *Template) CgroupReason() string { return errUnavailable.Error() }

// Cgroup is nil.
func (t *Template) Cgroup() *cgroup.Tree { return nil }

// Env is false.
func (t *Template) Env() bool { return false }

// Home is empty.
func (t *Template) Home() string { return "" }

// User is empty.
func (t *Template) User() string { return "" }

// Pid is 0.
func (t *Template) Pid() int { return 0 }

// Live is 0.
func (t *Template) Live() int { return 0 }

// Close is a no-op.
func (t *Template) Close() error { return nil }

// Build is a placeholder: NewBuild never succeeds on this platform.
type Build struct{}

// BuildResult is how a script ended.
type BuildResult struct {
	Exit, Signal int
	TimedOut     bool
}

// NewBuild cannot start a build sandbox on this platform.
func NewBuild(upperDir, workDir string) (*Build, error) { return nil, errUnavailable }

// SetLowers reports the missing backend.
func (b *Build) SetLowers(farms []string) error { return errUnavailable }

// Unmount reports the missing backend.
func (b *Build) Unmount() error { return errUnavailable }

// Run reports the missing backend.
func (b *Build) Run(script []byte, argv, env []string, log io.Writer, timeout time.Duration) (BuildResult, error) {
	return BuildResult{}, errUnavailable
}

// Close is a no-op.
func (b *Build) Close() error { return nil }
