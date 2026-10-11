package nix

import (
	"bytes"
	"crypto/ed25519"
	"encoding/base64"
	"slices"
	"strconv"
	"strings"

	"github.com/lambda-run/Sting/env/nix/storepath"
)

// NarInfo is a parsed narinfo (NX/src/libstore/nar-info.cc).
type NarInfo struct {
	// StorePath is the StorePath value, `/nix/store/<base>`.
	StorePath string
	// URL is the NAR's location relative to the cache.
	URL string
	// Compression is the Compression value; absent or empty means bzip2.
	Compression string
	// FileHash is the SHA-256 of the compressed NAR when HasFileHash.
	FileHash    [32]byte
	HasFileHash bool
	// FileSize is the compressed size when HasFileSize.
	FileSize    uint64
	HasFileSize bool
	// NarHash is the text `sha256:<52 nix32>`; NarSHA256 its bytes.
	NarHash   string
	NarSHA256 [32]byte
	// NarSize is the uncompressed NAR's length, never zero.
	NarSize uint64
	// References are the base names of References, sorted by bytes,
	// without duplicates (the path itself included when listed).
	References []string
	// Sigs are the Sig lines in file order.
	Sigs []Sig
}

// Sig is one `Sig: <name>:<base64>` line.
type Sig struct {
	Name string
	Data []byte
}

// Base is the store path base name of the narinfo's StorePath.
func (n *NarInfo) Base() string { return strings.TrimPrefix(n.StorePath, storepath.StoreDir+"/") }

// narinfoError is a `corrupt narinfo (<detail>)` detail.
type narinfoError string

func (e narinfoError) Error() string { return string(e) }

func lineError(reason string, line int) error {
	return narinfoError(reason + " at line " + strconv.Itoa(line))
}

// ParseNarInfo parses narinfo text whose StorePath must be
// `/nix/store/<base>`. The returned error's text is the detail of
// `<path>: corrupt narinfo (<detail>)`:
//
//   - per line N (1-based): `expecting ': ' at line N` (no ": " in the
//     line), `expecting '\n' at line N` (the last line is unterminated),
//     `bad hash at line N` (FileHash or NarHash not `sha256:` + 52 nix32),
//     `invalid FileSize at line N`, `invalid NarSize at line N` (not a
//     decimal uint64), `extra References at line N` (a References line
//     after one that listed paths), `bad reference at line N` (not a store
//     path base name), `bad signature at line N` (Sig not
//     `<non-empty name>:<standard padded base64>`);
//   - then, in this order: `StorePath missing`, `NarHash missing`,
//     `URL missing`, `NarSize missing or zero`, `StorePath is <value>`
//     (not the requested path).
//
// Unknown keys are ignored; a repeated key other than References and Sig
// keeps its last value.
func ParseNarInfo(text []byte, base string) (*NarInfo, error) {
	n := &NarInfo{}
	var haveSP, haveNH bool
	refs := map[string]bool{}
	line := 0
	for len(text) > 0 {
		line++
		eol := bytes.IndexByte(text, '\n')
		if eol < 0 {
			return nil, lineError(`expecting '\n'`, line)
		}
		l := string(text[:eol])
		text = text[eol+1:]
		key, value, found := strings.Cut(l, ": ")
		if !found {
			return nil, lineError("expecting ': '", line)
		}
		switch key {
		case "StorePath":
			n.StorePath = value
			haveSP = true
		case "URL":
			n.URL = value
		case "Compression":
			n.Compression = value
		case "FileHash":
			h, ok := parseSHA256(value)
			if !ok {
				return nil, lineError("bad hash", line)
			}
			n.FileHash, n.HasFileHash = h, true
		case "FileSize":
			v, err := strconv.ParseUint(value, 10, 64)
			if err != nil || !allDigits(value) {
				return nil, lineError("invalid FileSize", line)
			}
			n.FileSize, n.HasFileSize = v, true
		case "NarHash":
			h, ok := parseSHA256(value)
			if !ok {
				return nil, lineError("bad hash", line)
			}
			n.NarHash, n.NarSHA256, haveNH = value, h, true
		case "NarSize":
			v, err := strconv.ParseUint(value, 10, 64)
			if err != nil || !allDigits(value) {
				return nil, lineError("invalid NarSize", line)
			}
			n.NarSize = v
		case "References":
			if len(refs) > 0 {
				return nil, lineError("extra References", line)
			}
			for r := range strings.SplitSeq(value, " ") {
				if r == "" {
					continue
				}
				if !storepath.ValidBase(r) {
					return nil, lineError("bad reference", line)
				}
				refs[r] = true
			}
		case "Sig":
			name, b64, ok := strings.Cut(value, ":")
			data, valid := decodeBase64(b64)
			if !ok || name == "" || !valid {
				return nil, lineError("bad signature", line)
			}
			n.Sigs = append(n.Sigs, Sig{Name: name, Data: data})
		}
	}
	switch {
	case !haveSP:
		return nil, narinfoError("StorePath missing")
	case !haveNH:
		return nil, narinfoError("NarHash missing")
	case n.URL == "":
		return nil, narinfoError("URL missing")
	case n.NarSize == 0:
		return nil, narinfoError("NarSize missing or zero")
	case n.StorePath != storepath.StoreDir+"/"+base:
		return nil, narinfoError("StorePath is " + n.StorePath)
	}
	if n.Compression == "" {
		n.Compression = "bzip2"
	}
	n.References = make([]string, 0, len(refs))
	for r := range refs {
		n.References = append(n.References, r)
	}
	slices.Sort(n.References)
	return n, nil
}

func allDigits(s string) bool {
	for i := range len(s) {
		if s[i] < '0' || s[i] > '9' {
			return false
		}
	}
	return s != ""
}

// parseSHA256 parses `sha256:<52 nix32>`.
func parseSHA256(s string) ([32]byte, bool) {
	var h [32]byte
	rest, ok := strings.CutPrefix(s, "sha256:")
	if !ok || len(rest) != 52 {
		return h, false
	}
	b, err := storepath.DecodeNix32(rest)
	if err != nil {
		return h, false
	}
	copy(h[:], b)
	return h, true
}

// decodeBase64 decodes standard padded base64 and nothing else (Go's
// decoder would skip CR and LF).
func decodeBase64(s string) ([]byte, bool) {
	for i := range len(s) {
		c := s[i]
		ok := c >= 'A' && c <= 'Z' || c >= 'a' && c <= 'z' || c >= '0' && c <= '9' || c == '+' || c == '/' || c == '='
		if !ok {
			return nil, false
		}
	}
	b, err := base64.StdEncoding.Strict().DecodeString(s)
	if err != nil {
		return nil, false
	}
	return b, true
}

// Fingerprint is the signed text of NX/src/libstore/path-info.cc:49-56:
// `1;<StorePath>;<NarHash>;<NarSize>;<references as /nix/store/<base>,
// sorted, joined by ",">`.
func (n *NarInfo) Fingerprint() string {
	var b strings.Builder
	b.WriteString("1;")
	b.WriteString(n.StorePath)
	b.WriteByte(';')
	b.WriteString(n.NarHash)
	b.WriteByte(';')
	b.WriteString(strconv.FormatUint(n.NarSize, 10))
	b.WriteByte(';')
	for i, r := range n.References {
		if i > 0 {
			b.WriteByte(',')
		}
		b.WriteString(storepath.StoreDir)
		b.WriteByte('/')
		b.WriteString(r)
	}
	return b.String()
}

// Keys are the trusted public keys of env.nix_keys by name.
type Keys map[string][]ed25519.PublicKey

// ParseKeys parses env.nix_keys entries `<name>:<base64 of 32 bytes>`;
// ok is false for an entry that is not of that form (the configuration
// rejects those before a build starts).
func ParseKeys(entries []string) (Keys, bool) {
	keys := Keys{}
	for _, e := range entries {
		name, b64, found := strings.Cut(e, ":")
		data, valid := decodeBase64(b64)
		if !found || name == "" || !valid || len(data) != ed25519.PublicKeySize {
			return nil, false
		}
		keys[name] = append(keys[name], ed25519.PublicKey(data))
	}
	return keys, true
}

// Verify reports whether some Sig whose name is a trusted key's name
// verifies as Ed25519 over the fingerprint with that key (section 4.2).
func (n *NarInfo) Verify(keys Keys) bool {
	fp := []byte(n.Fingerprint())
	for _, s := range n.Sigs {
		if len(s.Data) != ed25519.SignatureSize {
			continue
		}
		for _, k := range keys[s.Name] {
			if ed25519.Verify(k, fp, s.Data) {
				return true
			}
		}
	}
	return false
}
