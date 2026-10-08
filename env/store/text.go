// Package store is the content-addressed environment store of
// spec/env.md section 2: objects, package/layer/tree manifests, env
// objects, lookup keys, refs with generations, materialized hardlink
// farms, the RAM and disk tiers, temp roots and garbage collection.
package store

import (
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"sort"
	"strconv"
	"strings"
)

// Manifest kinds: the first line is "sting-<kind>-v1".
const (
	KindPkg   = "pkg"
	KindLayer = "layer"
	KindTree  = "tree"
	kindEnv   = "env"
)

// Entry types.
const (
	TypeDir      = 'd'
	TypeFile     = 'f'
	TypeSymlink  = 'l'
	TypeWhiteout = 'w'
	TypeOpaque   = 'o'
)

// Esc is esc() of spec/env.md: every byte ≤ 0x20, 0x7f and '%' becomes
// %XX with uppercase hex; every other byte is kept.
func Esc(s string) string {
	n := 0
	for i := range len(s) {
		if needsEsc(s[i]) {
			n++
		}
	}
	if n == 0 {
		return s
	}
	b := make([]byte, 0, len(s)+2*n)
	return string(appendEsc(b, s))
}

func needsEsc(c byte) bool { return c <= 0x20 || c == 0x7f || c == '%' }

const upperHex = "0123456789ABCDEF"

func appendEsc(b []byte, s string) []byte {
	for i := range len(s) {
		c := s[i]
		if needsEsc(c) {
			b = append(b, '%', upperHex[c>>4], upperHex[c&15])
		} else {
			b = append(b, c)
		}
	}
	return b
}

// unesc reverses Esc, accepting only the canonical form: %XX with
// uppercase hex for exactly the bytes Esc escapes, no raw such byte.
func unesc(s string) (string, bool) {
	if strings.IndexByte(s, '%') < 0 {
		for i := range len(s) {
			if needsEsc(s[i]) {
				return "", false
			}
		}
		return s, true
	}
	b := make([]byte, 0, len(s))
	for i := 0; i < len(s); i++ {
		c := s[i]
		if c != '%' {
			if needsEsc(c) {
				return "", false
			}
			b = append(b, c)
			continue
		}
		if i+2 >= len(s) {
			return "", false
		}
		hi, lo := unhex(s[i+1]), unhex(s[i+2])
		if hi < 0 || lo < 0 {
			return "", false
		}
		v := byte(hi<<4 | lo)
		if !needsEsc(v) {
			return "", false
		}
		b = append(b, v)
		i += 2
	}
	return string(b), true
}

func unhex(c byte) int {
	switch {
	case c >= '0' && c <= '9':
		return int(c - '0')
	case c >= 'A' && c <= 'F':
		return int(c-'A') + 10
	}
	return -1
}

// ID is the lowercase hex SHA-256 of a text (or of an object's bytes).
func ID(text []byte) string {
	s := sha256.Sum256(text)
	return hex.EncodeToString(s[:])
}

// FmtSize is fmtsize() of spec/env.md: "n B" below 1024, else one
// truncated decimal of the largest unit (KiB, MiB, GiB, TiB) not exceeding n.
func FmtSize(n int64) string {
	if n < 1024 {
		return strconv.FormatInt(n, 10) + " B"
	}
	units := [...]string{"KiB", "MiB", "GiB", "TiB"}
	unit, i := int64(1024), 0
	for i+1 < len(units) && n >= unit*1024 {
		unit *= 1024
		i++
	}
	d := n / unit * 10
	d += n % unit * 10 / unit
	return strconv.FormatInt(d/10, 10) + "." + strconv.FormatInt(d%10, 10) + " " + units[i]
}

// FmtDuration prints microseconds as milliseconds with one truncated
// decimal ("393.1 ms").
func FmtDuration(us int64) string {
	return strconv.FormatInt(us/1000, 10) + "." + strconv.FormatInt(us%1000/100, 10) + " ms"
}

// Meta is one metadata line: the key, then fields (unescaped values).
type Meta struct {
	Key    string
	Fields []string
}

// Entry is one entry line. Path and Target are unescaped. Size and Sum
// are used by 'f' entries only, Target by 'l' entries only.
type Entry struct {
	Type   byte
	Mode   uint32
	Size   int64
	Sum    [32]byte
	Path   string
	Target string
}

// Object returns the object name "<sha256>-<MODE>" of an 'f' entry.
func (e *Entry) Object() string { return ObjectName(e.Sum, e.Mode) }

// ObjectName is "<sha256>-<MODE>".
func ObjectName(sum [32]byte, mode uint32) string {
	b := make([]byte, 0, 69)
	b = hex.AppendEncode(b, sum[:])
	b = append(b, '-')
	return string(appendMode(b, mode))
}

func appendMode(b []byte, mode uint32) []byte {
	return append(b, byte('0'+mode>>9&7), byte('0'+mode>>6&7), byte('0'+mode>>3&7), byte('0'+mode&7))
}

// Manifest is a package, layer or tree manifest.
type Manifest struct {
	Kind    string
	Meta    []Meta
	Entries []Entry
}

// Get returns the fields of the first metadata line with key, or nil.
func (m *Manifest) Get(key string) []string {
	for i := range m.Meta {
		if m.Meta[i].Key == key {
			return m.Meta[i].Fields
		}
	}
	return nil
}

// ValidPath reports whether p is a manifest PATH: relative, no leading
// or trailing '/', no empty, "." or ".." component, not empty.
func ValidPath(p string) bool {
	if p == "" {
		return false
	}
	for {
		c, rest, more := strings.Cut(p, "/")
		if c == "" || c == "." || c == ".." {
			return false
		}
		if !more {
			return true
		}
		p = rest
	}
}

// parent returns the parent directory path ("" for the root).
func parent(p string) string {
	i := strings.LastIndexByte(p, '/')
	if i < 0 {
		return ""
	}
	return p[:i]
}

// Sort orders the entries by path bytes.
func (m *Manifest) Sort() {
	if !sort.SliceIsSorted(m.Entries, func(i, j int) bool { return m.Entries[i].Path < m.Entries[j].Path }) {
		sort.SliceStable(m.Entries, func(i, j int) bool { return m.Entries[i].Path < m.Entries[j].Path })
	}
}

// Encode sorts the entries by path and returns the canonical text, or an
// error when the manifest breaks a rule of spec/env.md section 2.4.
func (m *Manifest) Encode() ([]byte, error) {
	switch m.Kind {
	case KindPkg, KindLayer, KindTree:
	default:
		return nil, errors.New("unknown manifest kind " + strconv.Quote(m.Kind))
	}
	m.Sort()
	err := m.check()
	if err != nil {
		return nil, err
	}
	n := 16
	for i := range m.Meta {
		n += len(m.Meta[i].Key) + 1
		for _, f := range m.Meta[i].Fields {
			n += len(f) + 1
		}
	}
	n += len(m.Entries) * 96
	b := make([]byte, 0, n)
	b = append(b, "sting-"...)
	b = append(b, m.Kind...)
	b = append(b, "-v1\n"...)
	b = appendMeta(b, m.Meta)
	b = append(b, '\n')
	for i := range m.Entries {
		b = appendEntry(b, &m.Entries[i])
	}
	return b, nil
}

func appendMeta(b []byte, meta []Meta) []byte {
	for i := range meta {
		b = append(b, meta[i].Key...)
		for _, f := range meta[i].Fields {
			b = append(b, ' ')
			b = appendEsc(b, f)
		}
		b = append(b, '\n')
	}
	return b
}

func appendEntry(b []byte, e *Entry) []byte {
	b = append(b, e.Type, ' ')
	b = appendMode(b, e.Mode)
	if e.Type == TypeFile {
		b = append(b, ' ')
		b = strconv.AppendInt(b, e.Size, 10)
		b = append(b, ' ')
		b = hex.AppendEncode(b, e.Sum[:])
	} else {
		b = append(b, " - -"...)
	}
	b = append(b, ' ')
	b = appendEsc(b, e.Path)
	if e.Type == TypeSymlink {
		b = append(b, ' ')
		b = appendEsc(b, e.Target)
	}
	return append(b, '\n')
}

func validKey(k string) bool {
	if k == "" {
		return false
	}
	for i := range len(k) {
		if needsEsc(k[i]) {
			return false
		}
	}
	return true
}

// check validates a sorted manifest.
func (m *Manifest) check() error {
	for i := range m.Meta {
		if !validKey(m.Meta[i].Key) {
			return errors.New("invalid metadata key " + strconv.Quote(m.Meta[i].Key))
		}
	}
	if m.Kind == KindLayer {
		k, b := m.Get("kind"), m.Get("base")
		if len(m.Meta) != 2 || m.Meta[0].Key != "kind" || len(k) != 1 || (k[0] != "scripts" && k[0] != "commit") ||
			m.Meta[1].Key != "base" || len(b) != 1 || !ValidID(b[0]) {
			return errors.New("a layer manifest has exactly the lines kind scripts|commit and base <tree id>")
		}
	}
	if m.Kind == KindTree && len(m.Meta) != 0 {
		return errors.New("a tree manifest has no metadata lines")
	}
	var dirs map[string]bool
	if m.Kind == KindTree {
		dirs = make(map[string]bool)
	}
	for i := range m.Entries {
		e := &m.Entries[i]
		if !ValidPath(e.Path) {
			return errors.New("invalid path " + strconv.Quote(e.Path))
		}
		if i > 0 && m.Entries[i-1].Path == e.Path {
			return errors.New("path listed twice: " + strconv.Quote(e.Path))
		}
		if e.Mode > 07777 {
			return errors.New("invalid mode at " + strconv.Quote(e.Path))
		}
		switch e.Type {
		case TypeDir, TypeFile:
			if e.Type == TypeFile && e.Size < 0 {
				return errors.New("negative size at " + strconv.Quote(e.Path))
			}
		case TypeSymlink:
			if e.Mode != 0777 || e.Target == "" {
				return errors.New("a symlink is l 0777 with a non-empty target: " + strconv.Quote(e.Path))
			}
		case TypeWhiteout, TypeOpaque:
			if m.Kind != KindLayer {
				return errors.New("w and o entries are only allowed in layers: " + strconv.Quote(e.Path))
			}
			if e.Type == TypeWhiteout && e.Mode != 0 {
				return errors.New("a whiteout is w 0000: " + strconv.Quote(e.Path))
			}
		default:
			return errors.New("invalid entry type at " + strconv.Quote(e.Path))
		}
		if dirs != nil {
			p := parent(e.Path)
			if p != "" && !dirs[p] {
				return errors.New("tree manifest lacks the parent directory of " + strconv.Quote(e.Path))
			}
			if e.Type == TypeDir {
				dirs[e.Path] = true
			}
		}
	}
	return nil
}

// ValidID reports whether s is 64 lowercase hex digits.
func ValidID(s string) bool {
	if len(s) != 64 {
		return false
	}
	for i := range len(s) {
		c := s[i]
		if (c < '0' || c > '9') && (c < 'a' || c > 'f') {
			return false
		}
	}
	return true
}

// ParseManifest reads a package, layer or tree manifest; the text must be
// canonical (Encode of the result returns the same bytes).
func ParseManifest(text []byte) (*Manifest, error) {
	rest, ok := bytes.CutSuffix(text, []byte{'\n'})
	if !ok {
		return nil, errors.New("manifest does not end in a newline")
	}
	lines := bytes.Split(rest, []byte{'\n'})
	m := &Manifest{}
	switch string(lines[0]) {
	case "sting-pkg-v1":
		m.Kind = KindPkg
	case "sting-layer-v1":
		m.Kind = KindLayer
	case "sting-tree-v1":
		m.Kind = KindTree
	default:
		return nil, errors.New("not a manifest")
	}
	i := 1
	for ; i < len(lines) && len(lines[i]) > 0; i++ {
		meta, err := parseMeta(lines[i])
		if err != nil {
			return nil, err
		}
		m.Meta = append(m.Meta, meta)
	}
	if i == len(lines) {
		return nil, errors.New("manifest lacks the empty line before its entries")
	}
	m.Entries = make([]Entry, len(lines)-i-1)
	for j, l := range lines[i+1:] {
		err := parseEntry(l, &m.Entries[j])
		if err != nil {
			return nil, errors.New("line " + strconv.Itoa(i+2+j) + ": " + err.Error())
		}
	}
	for j := 1; j < len(m.Entries); j++ {
		if m.Entries[j-1].Path >= m.Entries[j].Path {
			return nil, errors.New("entries are not sorted by path")
		}
	}
	err := m.check()
	if err != nil {
		return nil, err
	}
	return m, nil
}

func parseMeta(l []byte) (Meta, error) {
	parts := strings.Split(string(l), " ")
	meta := Meta{Key: parts[0]}
	if !validKey(meta.Key) {
		return meta, errors.New("invalid metadata line")
	}
	if len(parts) > 1 {
		meta.Fields = make([]string, len(parts)-1)
	}
	for k, p := range parts[1:] {
		v, ok := unesc(p)
		if !ok {
			return meta, errors.New("invalid escape in metadata line " + strconv.Quote(string(l)))
		}
		meta.Fields[k] = v
	}
	return meta, nil
}

func parseMode(s string) (uint32, bool) {
	if len(s) != 4 {
		return 0, false
	}
	var m uint32
	for i := range 4 {
		c := s[i]
		if c < '0' || c > '7' {
			return 0, false
		}
		m = m<<3 | uint32(c-'0')
	}
	return m, true
}

func parseSum(s string, sum *[32]byte) bool {
	if !ValidID(s) {
		return false
	}
	_, err := hex.Decode(sum[:], []byte(s))
	return err == nil
}

func parseEntry(l []byte, e *Entry) error {
	f := strings.Split(string(l), " ")
	if len(f) < 5 || len(f[0]) != 1 {
		return errors.New("invalid entry")
	}
	e.Type = f[0][0]
	mode, ok := parseMode(f[1])
	if !ok {
		return errors.New("invalid mode")
	}
	e.Mode = mode
	want := 5
	if e.Type == TypeSymlink {
		want = 6
	}
	if len(f) != want {
		return errors.New("invalid entry")
	}
	if e.Type == TypeFile {
		n, err := strconv.ParseInt(f[2], 10, 64)
		if err != nil || n < 0 || strconv.FormatInt(n, 10) != f[2] {
			return errors.New("invalid size")
		}
		e.Size = n
		if !parseSum(f[3], &e.Sum) {
			return errors.New("invalid sha256")
		}
	} else if f[2] != "-" || f[3] != "-" {
		return errors.New("invalid entry")
	}
	e.Path, ok = unesc(f[4])
	if !ok {
		return errors.New("invalid escape in path")
	}
	if e.Type == TypeSymlink {
		e.Target, ok = unesc(f[5])
		if !ok {
			return errors.New("invalid escape in target")
		}
	}
	return nil
}

// Repo is one "repository" line of an env object.
type Repo struct {
	Tag  string // "@tag", or "-" when untagged
	Type string // "v2" or "ndx"
	URL  string
}

// PkgRef is one "pkg" line of an env object.
type PkgRef struct {
	ID    string
	Label string
}

// Env is an env object. A built env has no Parent; a committed env has
// only Parent, Layer and Tree.
type Env struct {
	Arch     string
	Alpine   string
	Mirror   string
	Repos    []Repo
	World    []string
	Scripts  bool
	NixCache string // "" = no nix-cache line
	Pkgs     []PkgRef
	Parent   string
	Layer    string
	Tree     string
}

// Committed reports whether the env came from a commit.
func (e *Env) Committed() bool { return e.Parent != "" }

func (e *Env) meta(withLayerTree bool) []Meta {
	var ms []Meta
	add := func(k string, f ...string) { ms = append(ms, Meta{Key: k, Fields: f}) }
	if e.Committed() {
		add("parent", e.Parent)
	} else {
		add("arch", e.Arch)
		add("alpine", e.Alpine)
		add("mirror", e.Mirror)
		for _, r := range e.Repos {
			add("repository", r.Tag, r.Type, r.URL)
		}
		for _, w := range e.World {
			add("world", w)
		}
		add("scripts", strconv.FormatBool(e.Scripts))
		if e.NixCache != "" {
			add("nix-cache", e.NixCache)
		}
		for _, p := range e.Pkgs {
			add("pkg", p.ID, p.Label)
		}
	}
	if withLayerTree {
		add("layer", e.Layer)
		add("tree", e.Tree)
	}
	return ms
}

func (e *Env) text(withLayerTree bool) []byte {
	return appendMeta([]byte("sting-env-v1\n"), e.meta(withLayerTree))
}

// Encode returns the env object text.
func (e *Env) Encode() ([]byte, error) {
	if !ValidID(e.Layer) || !ValidID(e.Tree) || (e.Parent != "" && !ValidID(e.Parent)) {
		return nil, errors.New("env object needs layer and tree ids")
	}
	for _, p := range e.Pkgs {
		if !ValidID(p.ID) {
			return nil, errors.New("invalid package manifest id " + strconv.Quote(p.ID))
		}
	}
	return e.text(true), nil
}

// BuildKey is the lowercase hex SHA-256 of the env text without its
// layer and tree lines (spec/env.md section 2.6).
func (e *Env) BuildKey() string { return ID(e.text(false)) }

// ParseEnv reads an env object; the text must be canonical.
func ParseEnv(text []byte) (*Env, error) {
	rest, ok := bytes.CutSuffix(text, []byte{'\n'})
	if !ok || !bytes.HasPrefix(text, []byte("sting-env-v1\n")) {
		return nil, errors.New("not an env object")
	}
	e := &Env{}
	bad := errors.New("invalid env object")
	for _, l := range bytes.Split(rest, []byte{'\n'})[1:] {
		m, err := parseMeta(l)
		if err != nil {
			return nil, err
		}
		one := len(m.Fields) == 1
		switch {
		case m.Key == "parent" && one:
			e.Parent = m.Fields[0]
		case m.Key == "arch" && one:
			e.Arch = m.Fields[0]
		case m.Key == "alpine" && one:
			e.Alpine = m.Fields[0]
		case m.Key == "mirror" && one:
			e.Mirror = m.Fields[0]
		case m.Key == "repository" && len(m.Fields) == 3:
			e.Repos = append(e.Repos, Repo{Tag: m.Fields[0], Type: m.Fields[1], URL: m.Fields[2]})
		case m.Key == "world" && one:
			e.World = append(e.World, m.Fields[0])
		case m.Key == "scripts" && one && (m.Fields[0] == "true" || m.Fields[0] == "false"):
			e.Scripts = m.Fields[0] == "true"
		case m.Key == "nix-cache" && one:
			e.NixCache = m.Fields[0]
		case m.Key == "pkg" && len(m.Fields) == 2:
			e.Pkgs = append(e.Pkgs, PkgRef{ID: m.Fields[0], Label: m.Fields[1]})
		case m.Key == "layer" && one:
			e.Layer = m.Fields[0]
		case m.Key == "tree" && one:
			e.Tree = m.Fields[0]
		default:
			return nil, bad
		}
	}
	out, err := e.Encode()
	if err != nil || !bytes.Equal(out, text) {
		return nil, bad
	}
	return e, nil
}
