package config

import (
	"encoding/base64"
	"strings"

	"github.com/lambda-run/Sting/env/alpine/recipe"
	"github.com/lambda-run/Sting/env/nix/storepath"
	"golang.org/x/sys/unix"
)

// listProblem is one problem with an array of strings: an element's
// reason (index ≥ 0) or the whole key's (index -1).
type listProblem struct {
	index  int
	reason string
}

// eachElem validates every element with check.
func eachElem(check func(string) string) func(*Config, []string) []listProblem {
	return func(_ *Config, vals []string) []listProblem {
		var ps []listProblem
		for i, v := range vals {
			r := check(v)
			if r != "" {
				ps = append(ps, listProblem{i, r})
			}
		}
		return ps
	}
}

// checkOneOf accepts exactly a or b: `"<v>" is not a or b`.
func checkOneOf(a, b string) func(string) string {
	return func(v string) string {
		if v == a || v == b {
			return ""
		}
		return quote(v) + " is not " + a + " or " + b
	}
}

func digits(s string) bool {
	if s == "" {
		return false
	}
	for i := range len(s) {
		if s[i] < '0' || s[i] > '9' {
			return false
		}
	}
	return true
}

// checkAlpine accepts "N.N" (digits) or "edge".
func checkAlpine(v string) string {
	major, minor, ok := strings.Cut(v, ".")
	if v == "edge" || ok && digits(major) && digits(minor) {
		return ""
	}
	return quote(v) + " is not an Alpine release (N.N or edge)"
}

// machine is uname -m (APK_ARCH when repositories are expanded).
func machine() string {
	var u unix.Utsname
	err := unix.Uname(&u)
	if err != nil {
		return ""
	}
	b := make([]byte, 0, len(u.Machine))
	for _, c := range u.Machine {
		if c == 0 {
			break
		}
		b = append(b, byte(c))
	}
	return string(b)
}

// checkRepositories expands env.repositories as spec/env.md section 3.1
// does; element problems first, then whole-key problems.
func checkRepositories(c *Config, vals []string) []listProblem {
	_, elemErrs, keyErr := recipe.ExpandRepositories(vals, c.Env.Mirror, c.Env.Alpine, machine())
	var ps []listProblem
	for _, e := range elemErrs {
		ps = append(ps, listProblem{e.Index, e.Msg})
	}
	if keyErr != nil {
		ps = append(ps, listProblem{-1, keyErr.Error()})
	}
	return ps
}

// checkPackage accepts an Alpine world dependency, nix:<attribute> or
// nix:/nix/store/<hash>-<name>.
func checkPackage(v string) string {
	if strings.HasPrefix(v, "nix:") {
		_, ok := storepath.ParseSpec(v)
		if ok {
			return ""
		}
	} else if recipe.ParseWorldDep(v) == nil {
		return ""
	}
	return quote(v) + " is not a package (name[@tag][op version], nix:<attribute> or nix:/nix/store/<hash>-<name>)"
}

// checkNixKey accepts "<name>:<standard base64 of 32 bytes>", the name
// non-empty without ':'.
func checkNixKey(v string) string {
	name, key, ok := strings.Cut(v, ":")
	if ok && name != "" && !strings.ContainsAny(key, "\r\n") {
		b, err := base64.StdEncoding.Strict().DecodeString(key)
		if err == nil && len(b) == 32 {
			return ""
		}
	}
	return quote(v) + " is not a Nix public key (name:base64 of 32 bytes)"
}

// cleanComponents reports whether p (without its leading '/') has no
// empty, "." or ".." component and no trailing '/'.
func cleanComponents(p string) bool {
	for _, c := range strings.Split(p, "/") {
		if c == "" || c == "." || c == ".." {
			return false
		}
	}
	return true
}

// checkHostPath accepts an absolute path other than "/" without ".",
// "..", empty components or a trailing "/".
func checkHostPath(v string) string {
	rest, ok := strings.CutPrefix(v, "/")
	if ok && cleanComponents(rest) {
		return ""
	}
	return quote(v) + " is not an absolute path"
}

// checkHomeFile accepts a non-empty relative path without ".", "..",
// empty components or a trailing "/".
func checkHomeFile(v string) string {
	if !strings.HasPrefix(v, "/") && cleanComponents(v) {
		return ""
	}
	return quote(v) + " is not a path relative to $HOME"
}
