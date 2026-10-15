package classify

import (
	"os"
	"path/filepath"
	"strings"
	"sync"
	"syscall"
	"time"
)

// CmdKind is what a command name resolves to, as bash's `type -t` reports it.
type CmdKind uint8

const (
	CmdNone CmdKind = iota
	CmdKeyword
	CmdBuiltin
	CmdAlias
	CmdFunction
	CmdFile
)

func (k CmdKind) String() string {
	switch k {
	case CmdKeyword:
		return "keyword"
	case CmdBuiltin:
		return "builtin"
	case CmdAlias:
		return "alias"
	case CmdFunction:
		return "function"
	case CmdFile:
		return "file"
	}
	return "none"
}

// Env answers questions about the interactive shell's current state
// (spec/classify.md "Environment"). Relative paths are relative to the
// shell's working directory.
type Env interface {
	Command(name string) CmdKind
	Executable(path string) bool
	Exists(path string) bool
	GlobMatches(pattern string) bool
}

// State is the part of the shell state report (spec/shell.md) the
// classifier needs.
type State struct {
	Cwd, Path          string
	Functions, Aliases []string
}

// Keywords and Builtins are the fixed lists of spec/classify.md.
var (
	Keywords = []string{"!", "[[", "]]", "{", "}", "case", "coproc", "do", "done", "elif", "else", "esac", "fi", "for", "function", "if", "in", "select", "then", "time", "until", "while"}
	Builtins = []string{".", ":", "[", "alias", "bg", "bind", "break", "builtin", "caller", "cd", "command", "compgen", "complete", "compopt", "continue", "declare", "dirs", "disown", "echo", "enable", "eval", "exec", "exit", "export", "false", "fc", "fg", "getopts", "hash", "help", "history", "jobs", "kill", "let", "local", "logout", "mapfile", "popd", "printf", "pushd", "pwd", "read", "readarray", "readonly", "return", "set", "shift", "shopt", "source", "suspend", "test", "times", "trap", "true", "type", "typeset", "ulimit", "umask", "unalias", "unset", "wait"}
)

var keywordSet, builtinSet = toSet(Keywords), toSet(Builtins)

func toSet(names []string) map[string]struct{} {
	m := make(map[string]struct{}, len(names))
	for _, n := range names {
		m[n] = struct{}{}
	}
	return m
}

// fixedKind resolves name against the fixed lists and the shell's aliases
// and functions, in bash's lookup order (alias, keyword, function, builtin).
func fixedKind(name string, aliases, functions map[string]struct{}) CmdKind {
	_, ok := aliases[name]
	if ok {
		return CmdAlias
	}
	_, ok = keywordSet[name]
	if ok {
		return CmdKeyword
	}
	_, ok = functions[name]
	if ok {
		return CmdFunction
	}
	_, ok = builtinSet[name]
	if ok {
		return CmdBuiltin
	}
	return CmdNone
}

// maxCachedNames bounds the PATH lookup cache; it is cleared when full.
const maxCachedNames = 4096

// statInterval bounds how often the PATH directories are re-stat'ed
// between Updates. Update always forces a re-check, so a command that
// installs an executable is seen by the next classification.
const statInterval = time.Second

// HostEnv is the Env of a real shell: PATH lookup on the host file system
// with a cache that is dropped whenever PATH, the working directory (for
// relative PATH entries) or the mtime of any PATH directory changes. The
// mtimes are checked on the first lookup after Update and at most once per
// statInterval otherwise. It is safe for concurrent use.
type HostEnv struct {
	mu        sync.Mutex
	st        State
	aliases   map[string]struct{}
	functions map[string]struct{}

	dirs    []string        // PATH entries resolved against Cwd
	stamps  []stamp         // mtime of each dirs entry when lookup was filled
	keyPath string          // PATH that dirs were resolved for
	keyCwd  string          // cwd that dirs were resolved for
	lookup  map[string]bool // name -> found as an executable file in PATH
	checked time.Time       // last stamp check; zero forces one
}

type stamp struct {
	mtime int64 // UnixNano
	ok    bool
}

// NewHostEnv returns an Env for the shell state st.
func NewHostEnv(st State) *HostEnv {
	h := &HostEnv{}
	h.Update(st)
	return h
}

// Update replaces the shell state (after every finished command).
func (h *HostEnv) Update(st State) {
	h.mu.Lock()
	defer h.mu.Unlock()
	h.st = st
	h.aliases = toSet(st.Aliases)
	h.functions = toSet(st.Functions)
	h.checked = time.Time{}
}

func (h *HostEnv) Command(name string) CmdKind {
	if name == "" {
		return CmdNone
	}
	h.mu.Lock()
	defer h.mu.Unlock()
	k := fixedKind(name, h.aliases, h.functions)
	if k != CmdNone {
		return k
	}
	if strings.IndexByte(name, '/') >= 0 {
		return CmdNone
	}
	h.validate()
	found, ok := h.lookup[name]
	if !ok {
		found = h.search(name)
		if len(h.lookup) >= maxCachedNames {
			clear(h.lookup)
		}
		h.lookup[name] = found
	}
	if found {
		return CmdFile
	}
	return CmdNone
}

// validate drops the lookup cache when PATH, cwd or a PATH directory's
// mtime changed since it was filled. Called with h.mu held.
func (h *HostEnv) validate() {
	now := time.Now()
	if h.st.Path != h.keyPath || h.st.Cwd != h.keyCwd || h.lookup == nil {
		h.keyPath = h.st.Path
		h.keyCwd = h.st.Cwd
		h.dirs = h.dirs[:0]
		h.stamps = h.stamps[:0]
		for _, d := range filepath.SplitList(h.st.Path) {
			// An empty PATH entry means the current directory
			// (reference/todo/repos/savannah.gnu.org__bash/findcmd.c:331-335).
			dir := h.abs(d)
			h.dirs = append(h.dirs, dir)
			h.stamps = append(h.stamps, statStamp(dir))
		}
		h.lookup = make(map[string]bool)
		h.checked = now
		return
	}
	if !h.checked.IsZero() && now.Sub(h.checked) < statInterval {
		return
	}
	h.checked = now
	changed := false
	for i, dir := range h.dirs {
		s := statStamp(dir)
		if s != h.stamps[i] {
			h.stamps[i] = s
			changed = true
		}
	}
	if changed {
		clear(h.lookup)
	}
}

func statStamp(dir string) stamp {
	fi, err := os.Stat(dir)
	if err != nil {
		return stamp{}
	}
	return stamp{mtime: fi.ModTime().UnixNano(), ok: true}
}

func (h *HostEnv) search(name string) bool {
	for i, dir := range h.dirs {
		if h.stamps[i].ok && isExecutable(filepath.Join(dir, name)) {
			return true
		}
	}
	return false
}

// abs resolves p against the shell's cwd. Called with h.mu held.
func (h *HostEnv) abs(p string) string {
	if filepath.IsAbs(p) {
		return p
	}
	if p == "" {
		p = "."
	}
	return filepath.Join(h.st.Cwd, p)
}

func (h *HostEnv) Executable(path string) bool {
	h.mu.Lock()
	p := h.abs(path)
	h.mu.Unlock()
	return isExecutable(p)
}

func (h *HostEnv) Exists(path string) bool {
	h.mu.Lock()
	p := h.abs(path)
	h.mu.Unlock()
	_, err := os.Lstat(p)
	return err == nil
}

func (h *HostEnv) GlobMatches(pattern string) bool {
	h.mu.Lock()
	cwd := h.st.Cwd
	h.mu.Unlock()
	return globMatches(hostFS{cwd: cwd}, pattern)
}

// isExecutable reports whether p is a regular file the process may execute
// (bash executable_file/file_status, findcmd.c:113-214: stat follows
// symlinks, directories are not executable, then an X_OK check).
func isExecutable(p string) bool {
	fi, err := os.Stat(p)
	if err != nil || !fi.Mode().IsRegular() {
		return false
	}
	return syscall.Access(p, 1) == nil // 1 = X_OK
}

// hostFS is the real file system seen from cwd.
type hostFS struct{ cwd string }

func (f hostFS) path(p string) string {
	if filepath.IsAbs(p) {
		return p
	}
	return filepath.Join(f.cwd, p)
}

func (f hostFS) names(dir string) []string {
	d, err := os.Open(f.path(dir))
	if err != nil {
		return nil
	}
	defer d.Close()
	names, _ := d.Readdirnames(-1)
	return names
}

func (f hostFS) stat(p string) (exists, isDir bool) {
	fi, err := os.Stat(f.path(p))
	if err != nil {
		_, lerr := os.Lstat(f.path(p))
		return lerr == nil, false
	}
	return true, fi.IsDir()
}
