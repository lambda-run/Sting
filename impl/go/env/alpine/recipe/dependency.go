package recipe

import (
	"errors"
	"strings"
)

var ErrDependencyFormat = errors.New("dependency format is invalid")

const (
	CtypeHexDigit = iota
	CtypeVersionSuffix
	CtypeDependencyComparer
	CtypeDependencySeparator
)

// Byte classes and integer pulling are the literal apk blob/ctype operations,
// shared by version parsing and the installer's index/dependency parser.
var ctypeTable, digitTable = func() (ct [256]uint8, dt [256]uint8) {
	for c := range 256 {
		b := byte(c)
		if (b >= '0' && b <= '9') || (b >= 'a' && b <= 'f') {
			ct[c] |= 1 << CtypeHexDigit
		}
		if b >= 'a' && b <= 'z' {
			ct[c] |= 1 << CtypeVersionSuffix
		}
		if b == '<' || b == '=' || b == '>' || b == '~' {
			ct[c] |= 1 << CtypeDependencyComparer
		}
		if b == ' ' || b == '\n' {
			ct[c] |= 1 << CtypeDependencySeparator
		}
		switch {
		case b >= '0' && b <= '9':
			dt[c] = b - '0'
		case b >= 'a' && b <= 'f':
			dt[c] = b - 'a' + 10
		case b >= 'A' && b <= 'F':
			dt[c] = b - 'A' + 10
		case b == '+':
			dt[c] = 0x3e
		default:
			dt[c] = 0xff
		}
	}
	return
}()

func CtypeIs(c byte, class int) bool { return ctypeTable[c]&(1<<class) != 0 }
func BlobSpn(s string, class int) (string, string) {
	i := 0
	for i < len(s) && CtypeIs(s[i], class) {
		i++
	}
	return s[:i], s[i:]
}
func BlobCspn(s string, class int) (string, string) {
	i := 0
	for i < len(s) && !CtypeIs(s[i], class) {
		i++
	}
	return s[:i], s[i:]
}
func DigitDecode(c byte) int { return int(digitTable[c]) }
func BlobPullUint(b *string, radix int) uint64 {
	var val uint64
	s := *b
	for len(s) > 0 && s[0] != 0 {
		ch := DigitDecode(s[0])
		if ch >= radix {
			break
		}
		val = val*uint64(radix) + uint64(ch)
		s = s[1:]
	}
	*b = s
	return val
}

// ParseDependency is apk_dep_parse. It does not resolve names/tags or allocate
// database entries; those remain owned by the installer's Database.
func ParseDependency(spec string) (name string, op int, version string, ok bool) {
	if strings.HasPrefix(spec, "!") {
		spec = spec[1:]
		op |= VersionConflict
	}
	n, bop := BlobCspn(spec, CtypeDependencyComparer)
	if len(bop) > 0 {
		var ver string
		bop, ver = BlobSpn(bop, CtypeDependencyComparer)
		if len(ver) == 0 {
			return "", DepMaskAny, "", false
		}
		op |= VersionResultMask(bop)
		if op&^VersionConflict == 0 {
			return "", DepMaskAny, "", false
		}
		return n, op, ver, true
	}
	return spec, op | DepMaskAny, "", true
}

// ParseWorldDep validates exactly one world dependency with tags allowed. Like
// apk_blob_pull_dep, trailing spaces/newlines are consumed, not other bytes.
// This validates syntax only, not package availability or execution support.
func ParseWorldDep(s string) error {
	if s == "" {
		return ErrDependencyFormat
	}
	dep, rest := BlobCspn(s, CtypeDependencySeparator)
	_, rest = BlobSpn(rest, CtypeDependencySeparator)
	_, op, version, ok := ParseDependency(dep)
	if !ok || rest != "" || (op&DepMaskChecksum != DepMaskChecksum && !VersionValidate(version)) {
		return ErrDependencyFormat
	}
	return nil
}
