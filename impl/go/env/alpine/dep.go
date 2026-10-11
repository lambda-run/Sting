package alpine

// Dependency syntax of apk-tools v3.0.8: the ctype classes of src/ctype.c,
// the blob pullers of src/blob.c they rely on, apk_dep_parse,
// apk_blob_pull_dep(s), apk_dep_is_provided/materialized, apk_dep_analyze
// and the dependency printers (DEP_FMT, apk_blob_push_dep(s),
// apk_deps_write_layer) of src/package.c.

import (
	"errors"
	"strings"
)

// apk error codes the dependency and index code returns (src/print.c).
var (
	ErrDependencyFormat = errors.New("dependency format is invalid")
	ErrPkgVersionFormat = errors.New("package version is invalid")
	ErrV2DBFormat       = errors.New("v2 database format error")
	ErrV2PkgFormat      = errors.New("v2 package format error")

	// errTooOld is the installed database's unsupported-field error
	// ("This apk-tools is too old to handle installed packages").
	errTooOld = errors.New("v2 database format error")
)

// ParseWorldDep reports whether s is exactly one apk world dependency
// `[!]name[@tag][op version]` (apk_blob_pull_dep with tags allowed, nothing
// following, version valid), as `apk add` accepts it.
func ParseWorldDep(s string) error {
	if s == "" {
		return ErrDependencyFormat
	}
	db := NewDatabase("")
	_, ok := db.ParseDep(s, true)
	if !ok {
		return ErrDependencyFormat
	}
	return nil
}

const (
	ctypeHexDigit = iota
	ctypeVersionSuffix
	ctypeDependencyComparer
	ctypeDependencySeparator
)

// ctypeTable holds one bit per class for every byte (src/ctype.c).
var ctypeTable, digitTable = func() (ct [256]uint8, dt [256]uint8) {
	for c := range 256 {
		b := byte(c)
		if (b >= '0' && b <= '9') || (b >= 'a' && b <= 'f') {
			ct[c] |= 1 << ctypeHexDigit
		}
		if b >= 'a' && b <= 'z' {
			ct[c] |= 1 << ctypeVersionSuffix
		}
		if b == '<' || b == '=' || b == '>' || b == '~' {
			ct[c] |= 1 << ctypeDependencyComparer
		}
		if b == ' ' || b == '\n' {
			ct[c] |= 1 << ctypeDependencySeparator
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

func ctypeIs(c byte, class int) bool { return ctypeTable[c]&(1<<class) != 0 }

// blobSpn is apk_blob_spn: the leading run of class characters and the rest.
func blobSpn(s string, class int) (string, string) {
	i := 0
	for i < len(s) && ctypeIs(s[i], class) {
		i++
	}
	return s[:i], s[i:]
}

// blobCspn is apk_blob_cspn: the leading run of non-class characters and
// the rest.
func blobCspn(s string, class int) (string, string) {
	i := 0
	for i < len(s) && !ctypeIs(s[i], class) {
		i++
	}
	return s[:i], s[i:]
}

// digitDecode is the dx() table of src/blob.c.
func digitDecode(c byte) int { return int(digitTable[c]) }

// blobPullUint is apk_blob_pull_uint.
func blobPullUint(b *string, radix int) uint64 {
	var val uint64
	s := *b
	for len(s) > 0 && s[0] != 0 {
		ch := digitDecode(s[0])
		if ch >= radix {
			break
		}
		val = val*uint64(radix) + uint64(ch)
		s = s[1:]
	}
	*b = s
	return val
}

func b64Decode(c byte) byte {
	switch {
	case c >= 'A' && c <= 'Z':
		return c - 'A'
	case c >= 'a' && c <= 'z':
		return c - 'a' + 26
	case c >= '0' && c <= '9':
		return c - '0' + 52
	case c == '+':
		return 0x3e
	case c == '/':
		return 0x3f
	case c == '=':
		return 0
	}
	return 0xff
}

// pullBase64 is apk_blob_pull_base64 into dst; ok false is a NULL blob.
func pullBase64(b string, dst []byte) (string, bool) {
	n := len(dst)
	needed := ((n + 2) / 3) * 4
	if len(b) < needed {
		return "", false
	}
	var r byte
	src, d := 0, 0
	for ; d < n-2; src, d = src+4, d+3 {
		t0, t1, t2, t3 := b64Decode(b[src]), b64Decode(b[src+1]), b64Decode(b[src+2]), b64Decode(b[src+3])
		r |= t0 | t1 | t2 | t3
		dst[d] = t0<<2 | t1>>4
		dst[d+1] = t1<<4 | t2>>2
		dst[d+2] = (t2<<6)&0xc0 | t3
	}
	if r == 0xff {
		return "", false
	}
	if d != n {
		var tmp [4]byte
		var rr byte
		for i := range 4 {
			tmp[i] = b64Decode(b[src+i])
			rr |= tmp[i]
		}
		if rr == 0xff {
			return "", false
		}
		left := n - d
		dst[d] = tmp[0]<<2 | tmp[1]>>4
		if left > 1 {
			dst[d+1] = tmp[1]<<4 | tmp[2]>>2
		} else if b[src+2] != '=' {
			return "", false
		}
		if left > 2 {
			dst[d+2] = (tmp[2]<<6)&0xc0 | tmp[3]
		} else if b[src+3] != '=' {
			return "", false
		}
	}
	return b[needed:], true
}

// pullHexdump is apk_blob_pull_hexdump into dst.
func pullHexdump(b string, dst []byte) (string, bool) {
	n := len(dst)
	if n*2 > len(b) {
		return "", false
	}
	r := 0
	for i := range n {
		r1 := digitDecode(b[2*i])
		r2 := digitDecode(b[2*i+1])
		r |= r1 | r2
		dst[i] = byte(r1<<4 + r2)
	}
	if r == 0xff {
		return "", false
	}
	return b[2*n:], true
}

// Digest algorithms (apk_crypto.h) as far as the solver needs them.
const (
	digestNone = iota
	digestSHA1
	digestSHA256
	digestSHA256_160
)

// Digest is struct apk_digest.
type Digest struct {
	Alg  int
	Data []byte
}

func digestLen(alg int) int {
	switch alg {
	case digestSHA1, digestSHA256_160:
		return 20
	case digestSHA256:
		return 32
	}
	return 0
}

// pullDigest is apk_blob_pull_digest; ok false means the blob became NULL.
func pullDigest(b string) (Digest, string, bool) {
	return pullDigestInto(b, make([]byte, 32))
}

// pullDigestInto is pullDigest decoding into buf (at least 32 bytes),
// which the returned Digest's Data aliases.
func pullDigestInto(b string, buf []byte) (Digest, string, bool) {
	if len(b) < 2 {
		return Digest{}, "", false
	}
	encoding := b[0]
	var d Digest
	switch b[1] {
	case '1':
		d.Alg = digestSHA1
	case '2':
		d.Alg = digestSHA256
	default:
		return Digest{}, "", false
	}
	b = b[2:]
	pull, valid := pullHexdump, func(c byte) bool { return digitDecode(c) != 0xff }
	tail := 24
	switch encoding {
	case 'X':
	case 'Q':
		pull, valid = pullBase64, func(c byte) bool { return b64Decode(c) != 0xff }
		tail = 16
	default:
		return Digest{}, "", false
	}
	n := digestLen(d.Alg)
	b, ok := pull(b, buf[:n])
	if !ok {
		return Digest{}, "", false
	}
	d.Data = buf[:n:n]
	if d.Alg == digestSHA1 && len(b) == tail && valid(b[0]) {
		d.Alg = digestSHA256
		clear(buf[20:32])
		b, ok = pull(b, buf[20:32])
		d.Data = buf[:32:32]
		return d, b, ok
	}
	return d, b, true
}

const b64Alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"

// pushHash is apk_blob_push_hash: "Q1" + base64 for a 20-byte hash.
func pushHash(h []byte) string {
	if len(h) != 20 {
		return ""
	}
	var sb strings.Builder
	sb.WriteString("Q1")
	for i := 0; i < len(h); i += 3 {
		var v uint32
		n := min(3, len(h)-i)
		for j := range n {
			v |= uint32(h[i+j]) << (16 - 8*j)
		}
		for j := range 4 {
			if j <= n {
				sb.WriteByte(b64Alphabet[(v>>(18-6*j))&0x3f])
			} else {
				sb.WriteByte('=')
			}
		}
	}
	return sb.String()
}

// Dependency is struct apk_dependency. Version "" is apk_atom_null.
type Dependency struct {
	Name          *Name
	Version       string
	Op            int
	Broken        bool
	RepositoryTag int
	Layer         int
}

// Conflict is apk_dep_conflict.
func (d *Dependency) Conflict() bool { return d.Op&VersionConflict != 0 }

// depParse is apk_dep_parse.
func depParse(spec string) (name string, op int, version string, ok bool) {
	if strings.HasPrefix(spec, "!") {
		spec = spec[1:]
		op |= VersionConflict
	}
	n, bop := blobCspn(spec, ctypeDependencyComparer)
	if len(bop) > 0 {
		var ver string
		bop, ver = blobSpn(bop, ctypeDependencyComparer)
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

// pullDep is apk_blob_pull_dep. It returns the rest of the blob; ok false
// means the blob became NULL (dep.Name is then nil).
func (db *Database) pullDep(b string, allowTag bool) (Dependency, string, bool) {
	bdep, rest := blobCspn(b, ctypeDependencySeparator)
	_, rest = blobSpn(rest, ctypeDependencySeparator)

	bname, op, bver, ok := depParse(bdep)
	if !ok {
		return Dependency{}, "", false
	}
	broken := false
	if op&DepMaskChecksum != DepMaskChecksum && !VersionValidate(bver) {
		broken = true
	}
	tag := 0
	before, btag, found := strings.Cut(bname, "@")
	if found {
		if !allowTag {
			return Dependency{}, "", false
		}
		bname = before
		tag = db.getTagID(btag)
	}
	return Dependency{
		Name:          db.getName(bname),
		Version:       bver,
		RepositoryTag: tag,
		Op:            op,
		Broken:        broken,
	}, rest, true
}

// pullDeps is apk_blob_pull_deps, appending to deps.
func (db *Database) pullDeps(b string, deps []Dependency, allowTag bool) ([]Dependency, error) {
	var rc error
	fresh := deps == nil
	if fresh {
		deps = db.depScratch[:0]
	}
	for len(b) > 0 {
		dep, rest, ok := db.pullDep(b, allowTag)
		b = rest
		if !ok || dep.Name == nil {
			rc = ErrDependencyFormat
			continue
		}
		if dep.Broken {
			rc = ErrPkgVersionFormat
		}
		deps = append(deps, dep)
	}
	if !fresh {
		return deps, rc
	}
	db.depScratch = deps[:0]
	if len(deps) == 0 {
		return nil, rc
	}
	out := db.depArena(len(deps))
	return append(out, deps...), rc
}

// depArena returns an empty slice with capacity n carved from a shared
// block, so index loading does not allocate per dependency list.
func (db *Database) depArena(n int) []Dependency {
	if n > 256 {
		return make([]Dependency, 0, n)
	}
	if len(db.depSlab) < n {
		db.depSlab = make([]Dependency, 4096)
	}
	s := db.depSlab[:0:n]
	db.depSlab = db.depSlab[n:]
	return s
}

// ParseDep parses one world dependency exactly as `apk add` does
// (apk_blob_pull_dep with tags allowed, nothing may follow): ok false is
// apk's "is not a valid world dependency".
func (db *Database) ParseDep(spec string, allowTag bool) (Dependency, bool) {
	dep, rest, ok := db.pullDep(spec, allowTag)
	if !ok || len(rest) > 0 || dep.Broken {
		return dep, false
	}
	return dep, true
}

// ParseDeps is apk_blob_pull_deps without tags (e.g. a .PKGINFO
// "replaces" value or an index D: line).
func (db *Database) ParseDeps(s string) ([]Dependency, error) {
	return db.pullDeps(s, nil, false)
}

func depMatchChecksum(dep *Dependency, pkg *Package) bool {
	d, _, _ := pullDigest(dep.Version)
	h := pkg.hashBlob()
	return len(d.Data) == len(h) && string(d.Data) == string(h)
}

// depIsProvided is apk_dep_is_provided; p nil or p.pkg nil is no provider.
func depIsProvided(deppkg *Package, dep *Dependency, p *provider) bool {
	if p == nil || p.pkg == nil {
		return dep.Conflict()
	}
	if dep.Conflict() && deppkg == p.pkg {
		return true
	}
	if dep.Op == DepMaskChecksum {
		return depMatchChecksum(dep, p.pkg)
	}
	return VersionMatch(p.version, dep.Op, dep.Version)
}

// DepIsMaterialized is apk_dep_is_materialized.
func DepIsMaterialized(dep *Dependency, pkg *Package) bool {
	if pkg == nil || dep.Name != pkg.Name {
		return dep.Conflict()
	}
	if dep.Op == DepMaskChecksum {
		return depMatchChecksum(dep, pkg)
	}
	return VersionMatch(pkg.Version, dep.Op, dep.Version)
}

const (
	depIrrelevant      = 0x01
	depSatisfies       = 0x02
	depConflicts       = 0x04
	foreachNoConflicts = 0x08
	foreachInstalled   = 0x10
	foreachMarked      = 0x20
	foreachDep         = 0x80
	foreachGenidMask   = 0xffffff00
)

// depAnalyze is apk_dep_analyze.
func depAnalyze(deppkg *Package, dep *Dependency, pkg *Package) int {
	if pkg == nil {
		return depIrrelevant
	}
	if dep.Name == pkg.Name {
		if DepIsMaterialized(dep, pkg) {
			return depSatisfies
		}
		return depConflicts
	}
	for i := range pkg.Provides {
		p := &pkg.Provides[i]
		if p.Name != dep.Name {
			continue
		}
		pr := provider{pkg: pkg, version: p.Version}
		if depIsProvided(deppkg, dep, &pr) {
			return depSatisfies
		}
		return depConflicts
	}
	return depIrrelevant
}

// String is DEP_FMT/DEP_PRINTF: [!]name[op version], no tag.
func (d *Dependency) String() string {
	s := d.Name.Name + VersionOpString(d.Op) + d.Version
	if d.Conflict() {
		return "!" + s
	}
	return s
}

// PushDep is apk_blob_push_dep: like String plus the repository tag when
// db is not nil.
func PushDep(db *Database, d *Dependency) string {
	var sb strings.Builder
	if d.Conflict() {
		sb.WriteByte('!')
	}
	sb.WriteString(d.Name.Name)
	if d.RepositoryTag != 0 && db != nil {
		sb.WriteString(db.repoTags[d.RepositoryTag].Tag)
	}
	sb.WriteString(VersionOpString(d.Op))
	sb.WriteString(d.Version)
	return sb.String()
}

// PushDeps is apk_blob_push_deps: space-separated PushDep.
func PushDeps(db *Database, deps []Dependency) string {
	parts := make([]string, len(deps))
	for i := range deps {
		parts[i] = PushDep(db, &deps[i])
	}
	return strings.Join(parts, " ")
}

// WriteWorld is the world file as apk_db_write_layers writes it for the
// root layer: the dependencies (sorted by name as apk_solver_solve leaves
// them) with tags, one per line, then a final "\n".
func WriteWorld(db *Database, deps []Dependency) string {
	sorted := append([]Dependency(nil), deps...)
	sortDepsByName(sorted)
	var sb strings.Builder
	n := 0
	for i := range sorted {
		if sorted[i].Layer != 0 {
			continue
		}
		if n > 0 {
			sb.WriteByte('\n')
		}
		sb.WriteString(PushDep(db, &sorted[i]))
		n++
	}
	sb.WriteByte('\n')
	return sb.String()
}
