package sandbox

import (
	"bytes"
	"context"
	"errors"
	"os/exec"
	"path"
	"strings"
	"time"

	"github.com/lambda-run/Sting/types"
)

// cacheDirs are path components that only ever hold tool caches.
var cacheDirs = map[string]bool{
	"__pycache__": true, ".pytest_cache": true, ".mypy_cache": true,
	".ruff_cache": true, ".hypothesis": true, ".nyc_output": true,
}

// gitIgnoreTimeout bounds the one git call of a MarkIgnored.
const gitIgnoreTimeout = 5 * time.Second

// MarkIgnored sets Ignored on the changes Apply skips by default
// (spec/protocol.md section 9): paths git does not track that the
// project's ignore rules match (`git check-ignore` run in dir), tool
// caches, and everything under an ignored directory. dirs names the
// changes that are directories (git matches "name/" patterns only
// against those). Without git, outside a work tree or when git fails,
// only the built-in cache list applies.
func MarkIgnored(dir string, changes []types.Change, dirs map[string]bool) {
	var ask []string
	for i := range changes {
		changes[i].Ignored = toolCache(changes[i].Path)
		if !changes[i].Ignored {
			p := changes[i].Path
			if dirs[p] {
				p += "/"
			}
			ask = append(ask, p)
		}
	}
	ignored := gitIgnored(dir, ask)
	var ignoredDirs []string
	for i := range changes {
		c := &changes[i]
		if !c.Ignored {
			c.Ignored = ignored[c.Path]
		}
		for _, d := range ignoredDirs {
			if strings.HasPrefix(c.Path, d+"/") {
				c.Ignored = true
				break
			}
		}
		if c.Ignored && dirs[c.Path] {
			ignoredDirs = append(ignoredDirs, c.Path)
		}
	}
}

// toolCache reports whether p lies in a tool cache: a cache directory
// component, compiled Python, a coverage data file, node_modules/.cache.
func toolCache(p string) bool {
	for _, part := range strings.Split(p, "/") {
		if cacheDirs[part] {
			return true
		}
	}
	base := path.Base(p)
	return strings.HasSuffix(base, ".pyc") || strings.HasSuffix(base, ".pyo") || base == ".coverage" ||
		strings.Contains("/"+p+"/", "/node_modules/.cache/")
}

// gitIgnored asks git which of paths (relative to dir; directories with a
// trailing "/") the ignore rules exclude. Tracked paths are never
// reported: check-ignore consults the index.
func gitIgnored(dir string, paths []string) map[string]bool {
	if len(paths) == 0 {
		return nil
	}
	git, err := exec.LookPath("git")
	if err != nil {
		return nil
	}
	ctx, cancel := context.WithTimeout(context.Background(), gitIgnoreTimeout)
	defer cancel()
	cmd := exec.CommandContext(ctx, git, "-C", dir, "check-ignore", "-z", "--stdin")
	var in bytes.Buffer
	for _, p := range paths {
		in.WriteString(p)
		in.WriteByte(0)
	}
	cmd.Stdin = &in
	out, err := cmd.Output()
	var exit *exec.ExitError
	if err != nil && !(errors.As(err, &exit) && exit.ExitCode() == 1) {
		return nil // 128: not a work tree, or git failed
	}
	set := map[string]bool{}
	for _, p := range bytes.Split(out, []byte{0}) {
		if len(p) > 0 {
			set[strings.TrimSuffix(string(p), "/")] = true
		}
	}
	return set
}
