package storepath

import "strings"

// StoreDir is the only store directory Sting accepts (section 4.2).
const StoreDir = "/nix/store"

// HashLen is the length of a store path's hash part (20 bytes in nix32).
const HashLen = 32

// maxNameLen is the longest store path name (NX/src/libstore/path.cc).
const maxNameLen = 211

// ValidBase reports whether base is a store path base name
// `<32 nix32 characters>-<name>` per NX/src/libstore/path.cc: the name has
// 1-211 bytes of [0-9A-Za-z+-._?=], is not `.` or `..` and does not start
// with `.-` or `..-`.
func ValidBase(base string) bool {
	if len(base) < HashLen+1 || base[HashLen] != '-' {
		return false
	}
	for i := range HashLen {
		if nix32Digit[base[i]] == 0xff {
			return false
		}
	}
	return validName(base[HashLen+1:])
}

func validName(name string) bool {
	if name == "" || len(name) > maxNameLen {
		return false
	}
	if name == "." || name == ".." || strings.HasPrefix(name, ".-") || strings.HasPrefix(name, "..-") {
		return false
	}
	for i := range len(name) {
		c := name[i]
		switch {
		case c >= '0' && c <= '9', c >= 'a' && c <= 'z', c >= 'A' && c <= 'Z':
		case c == '+', c == '-', c == '.', c == '_', c == '?', c == '=':
		default:
			return false
		}
	}
	return true
}

// HashPart is the 32-character hash part of a valid base name.
func HashPart(base string) string { return base[:HashLen] }

// ValidAttr reports whether attr is a `nix:<attr>` attribute:
// [A-Za-z0-9_][A-Za-z0-9_.+-]* (section 4.1).
func ValidAttr(attr string) bool {
	if attr == "" {
		return false
	}
	for i := range len(attr) {
		c := attr[i]
		switch {
		case c >= '0' && c <= '9', c >= 'a' && c <= 'z', c >= 'A' && c <= 'Z', c == '_':
		case i > 0 && (c == '.' || c == '+' || c == '-'):
		default:
			return false
		}
	}
	return true
}

// Spec is one `nix:` world entry: either an attribute resolved through
// Hydra or a store path given directly.
type Spec struct {
	// Text is the world entry as written, `nix:...`.
	Text string
	// Attr is the attribute of `nix:<attr>`, empty for a store path.
	Attr string
	// Base is the store path base of `nix:/nix/store/<base>`, empty for
	// an attribute until Hydra resolves it.
	Base string
}

// ParseSpec parses a world entry that starts with `nix:`. ok is false when
// the entry is neither form of section 4.1 (the caller reports the
// section 3.5 error for it).
func ParseSpec(entry string) (Spec, bool) {
	rest, found := strings.CutPrefix(entry, "nix:")
	if !found {
		return Spec{}, false
	}
	base, isPath := strings.CutPrefix(rest, StoreDir+"/")
	if isPath {
		if !ValidBase(base) {
			return Spec{}, false
		}
		return Spec{Text: entry, Base: base}, true
	}
	if !ValidAttr(rest) {
		return Spec{}, false
	}
	return Spec{Text: entry, Attr: rest}, true
}
