package classify

import (
	"strings"
	"unicode"
	"unicode/utf8"
)

// globFS is the directory view globMatches walks. Paths are relative to
// the shell's cwd ("" is the cwd itself) or absolute.
type globFS interface {
	names(dir string) []string
	stat(p string) (exists, isDir bool)
}

// globMatches reports whether the bash pattern matches at least one path
// with bash's defaults: nullglob, dotglob and extglob off, globskipdots on
// (a leading "." must be matched by a literal "."; "." and ".." never
// match). A trailing "/" matches directories only. Pattern syntax: * ? and
// [...] with ! or ^ negation, ranges, [:class:] and backslash escapes
// (reference/todo/repos/savannah.gnu.org__bash/doc/bash.1:4327-4390,
// "Pathname Expansion" and "Pattern Matching").
func globMatches(fs globFS, pattern string) bool {
	if pattern == "" {
		return false
	}
	base := ""
	if pattern[0] == '/' {
		base = "/"
	}
	dirOnly := pattern[len(pattern)-1] == '/'
	var comps []string
	for c := range strings.SplitSeq(pattern, "/") {
		if c != "" {
			comps = append(comps, c)
		}
	}
	if len(comps) == 0 {
		exists, _ := fs.stat(base)
		return exists
	}
	return globWalk(fs, base, comps, dirOnly)
}

func globWalk(fs globFS, base string, comps []string, dirOnly bool) bool {
	c, last := comps[0], len(comps) == 1
	if !hasGlobMeta(c) {
		p := joinPath(base, unescapeGlob(c))
		exists, isDir := fs.stat(p)
		switch {
		case !exists:
			return false
		case last:
			return !dirOnly || isDir
		case !isDir:
			return false
		}
		return globWalk(fs, p, comps[1:], dirOnly)
	}
	dotOK := c[0] == '.' || strings.HasPrefix(c, `\.`)
	for _, name := range fs.names(base) {
		if name == "." || name == ".." || (name[0] == '.' && !dotOK) || !matchPattern(c, name) {
			continue
		}
		p := joinPath(base, name)
		_, isDir := fs.stat(p)
		if last {
			if !dirOnly || isDir {
				return true
			}
			continue
		}
		if isDir && globWalk(fs, p, comps[1:], dirOnly) {
			return true
		}
	}
	return false
}

func joinPath(base, name string) string {
	switch base {
	case "":
		return name
	case "/":
		return "/" + name
	}
	return base + "/" + name
}

// hasGlobMeta reports whether c contains an unescaped *, ? or [.
func hasGlobMeta(c string) bool {
	for i := 0; i < len(c); i++ {
		switch c[i] {
		case '\\':
			i++
		case '*', '?', '[':
			return true
		}
	}
	return false
}

func unescapeGlob(c string) string {
	if strings.IndexByte(c, '\\') < 0 {
		return c
	}
	var b strings.Builder
	for i := 0; i < len(c); i++ {
		if c[i] == '\\' && i+1 < len(c) {
			i++
		}
		b.WriteByte(c[i])
	}
	return b.String()
}

// matchPattern matches one path component against one pattern component.
// Backtracking is limited to the last '*', which keeps it linear-ish.
func matchPattern(p, s string) bool {
	starP, starS := -1, -1
	i, j := 0, 0
	for j < len(s) {
		if i < len(p) {
			switch p[i] {
			case '*':
				for i < len(p) && p[i] == '*' {
					i++
				}
				starP, starS = i, j
				continue
			case '?':
				_, n := utf8.DecodeRuneInString(s[j:])
				i++
				j += n
				continue
			case '[':
				r, n := utf8.DecodeRuneInString(s[j:])
				ok, width, valid := matchBracket(p[i:], r)
				if valid {
					if ok {
						i += width
						j += n
						continue
					}
					break
				}
				if s[j] == '[' {
					i++
					j++
					continue
				}
			case '\\':
				if i+1 < len(p) && p[i+1] == s[j] {
					i += 2
					j++
					continue
				}
				if i+1 == len(p) && s[j] == '\\' {
					i++
					j++
					continue
				}
			default:
				if p[i] == s[j] {
					i++
					j++
					continue
				}
			}
		}
		if starP < 0 {
			return false
		}
		_, n := utf8.DecodeRuneInString(s[starS:])
		starS += n
		i, j = starP, starS
	}
	for i < len(p) && p[i] == '*' {
		i++
	}
	return i == len(p)
}

// matchBracket matches r against the bracket expression at the start of p
// (p[0] == '['). valid is false when the expression is unterminated, in
// which case '[' is an ordinary character.
func matchBracket(p string, r rune) (matched bool, width int, valid bool) {
	i := 1
	negate := i < len(p) && (p[i] == '!' || p[i] == '^')
	if negate {
		i++
	}
	first := true
	for i < len(p) {
		if p[i] == ']' && !first {
			return matched != negate, i + 1, true
		}
		first = false
		if p[i] == '[' && i+1 < len(p) && p[i+1] == ':' {
			end := strings.Index(p[i+2:], ":]")
			if end >= 0 {
				matched = matched || inClass(p[i+2:i+2+end], r)
				i += 2 + end + 2
				continue
			}
		}
		if p[i] == '\\' && i+1 < len(p) {
			i++
		}
		lo, n := utf8.DecodeRuneInString(p[i:])
		i += n
		if i+1 < len(p) && p[i] == '-' && p[i+1] != ']' {
			i++
			if p[i] == '\\' && i+1 < len(p) {
				i++
			}
			hi, n := utf8.DecodeRuneInString(p[i:])
			i += n
			matched = matched || (lo <= r && r <= hi)
			continue
		}
		matched = matched || r == lo
	}
	return false, 0, false
}

func inClass(class string, r rune) bool {
	switch class {
	case "alnum":
		return unicode.IsLetter(r) || unicode.IsDigit(r)
	case "alpha":
		return unicode.IsLetter(r)
	case "blank":
		return r == ' ' || r == '\t'
	case "cntrl":
		return unicode.IsControl(r)
	case "digit":
		return '0' <= r && r <= '9'
	case "graph":
		return unicode.IsGraphic(r) && !unicode.IsSpace(r)
	case "lower":
		return unicode.IsLower(r)
	case "print":
		return unicode.IsPrint(r)
	case "punct":
		return unicode.IsPunct(r) || unicode.IsSymbol(r)
	case "space":
		return unicode.IsSpace(r)
	case "upper":
		return unicode.IsUpper(r)
	case "word":
		return r == '_' || unicode.IsLetter(r) || unicode.IsDigit(r)
	case "xdigit":
		return strings.ContainsRune("0123456789abcdefABCDEF", r)
	}
	return false
}
