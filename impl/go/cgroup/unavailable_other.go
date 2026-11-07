//go:build !linux

package cgroup

import (
	"runtime"

	"github.com/lambda-run/Sting/env/store"
)

// PidsMax is every sandbox leaf's pids.max.
const PidsMax = 4096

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

var errPlatform = unavailable("cgroups do not exist on " + runtime.GOOS + ": they are a Linux kernel feature")

// StartScope reports the platform's lack of a cgroup hierarchy as an
// *Unavailable; nothing is delegated.
func StartScope(pid int, budget uint64) error { return errPlatform }

// Tree is a placeholder for the cgroup directory handle Linux keeps open.
type Tree struct{}

// Open reports the platform's lack of a cgroup hierarchy.
func Open(pid int) (*Tree, error) { return nil, errPlatform }

// OpenDir reports the platform's lack of a cgroup hierarchy.
func OpenDir(path string) (*Tree, error) { return nil, errPlatform }

// Path is the empty path of a tree that cannot exist.
func (t *Tree) Path() string { return "" }

// Close is a no-op: there is nothing to release.
func (t *Tree) Close() error { return nil }

// EnterTemplate reports the platform's lack of a cgroup hierarchy.
func (t *Tree) EnterTemplate() error { return errPlatform }

// MemoryCurrent reports the platform's lack of a cgroup hierarchy.
func (t *Tree) MemoryCurrent() (uint64, error) { return 0, errPlatform }

// NewLeaf reports the platform's lack of a cgroup hierarchy.
func (t *Tree) NewLeaf(n int, size uint64) (*Leaf, error) { return nil, errPlatform }

// Leaf is a placeholder for one sandbox's cgroup directory.
type Leaf struct{}

// FD is -1: there is no directory descriptor.
func (l *Leaf) FD() int { return -1 }

// N is 0: there is no leaf number.
func (l *Leaf) N() int { return 0 }

// Size is 0: there is no memory.max.
func (l *Leaf) Size() uint64 { return 0 }

// Path is the empty path of a leaf that cannot exist.
func (l *Leaf) Path() string { return "" }

// OOMMessage is the event text of a sandbox whose cgroup killed every
// process (spec/env.md section 8.5).
func OOMMessage(size uint64) string {
	return "sandbox out of memory (limit " + store.FmtSize(int64(size)) + "): every process was killed and its changes are lost"
}

// OOMKilled reports the platform's lack of a cgroup hierarchy.
func (l *Leaf) OOMKilled() (bool, error) { return false, errPlatform }

// Destroy is a no-op: there is nothing to remove.
func (l *Leaf) Destroy() error { return nil }

// WatchOOM reports the platform's lack of a cgroup hierarchy.
func (l *Leaf) WatchOOM(fn func()) error { return errPlatform }
