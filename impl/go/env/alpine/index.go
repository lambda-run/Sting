package alpine

// The parts of apk-tools v3.0.8 src/database.c and src/package.c the solver
// needs: names (with apk's name hash order, which fixes the order of the
// reverse dependency lists), packages keyed by identity, repositories and
// tags, the installed database, and the APKINDEX / installed text parser
// (apk_db_fdb_read with apk_pkgtmpl_add_info, database.c:912-1062 and
// package.c:456-538).

import (
	"math/bits"
	"strconv"
	"strings"
)

const (
	nameHashBuckets = 20000
	maxRepoTags     = 16

	// RepoDBInstalled and RepoCacheInstalled are apk's pseudo repository
	// numbers for the installed database and the cache's installed index.
	RepoDBInstalled    = -1
	RepoCacheInstalled = -2
)

// provider is struct apk_provider; version "" is apk_atom_null.
type provider struct {
	pkg     *Package
	version string
}

// Name is struct apk_name.
type Name struct {
	Name string

	db        *Database
	providers []provider

	// rdeps/riifs are name->rdepends and name->rinstall_if, built on
	// first use (rdepends, rinstallIf) from revDep/revIif, the packages
	// whose depends/install_if name this name.
	rdeps     []*Name
	riifs     []*Name
	rdepsDone bool
	riifsDone bool
	revDep    []*Package
	revIif    []*Package

	isDependency           bool
	solverFlagsSet         bool
	hasRepositoryProviders bool

	foreachGenid uint32
	stateInt     int
	ss           nameState

	// hashBucket and seq give apk's name hash iteration order (bucket
	// ascending, newest first within a bucket), hashPos the position in
	// it at open; seq is also the index in Database.names.
	hashBucket uint32
	seq        uint32
	hashPos    int32
}

// InstalledPackage is struct apk_installed_package (the fields the solver
// and the commit output use).
type InstalledPackage struct {
	Pkg              *Package
	RepositoryTag    int
	Replaces         []Dependency
	ReplacesPriority uint64
	BrokenFiles      bool
	BrokenScript     bool
	BrokenXattr      bool
	SHA256_160       bool
}

// Package is struct apk_package. Record is the raw index record of the
// first record seen for this identity (its lines joined by "\n", without
// the final newline); IndexLines splits it. Lines holds the same lines for
// the packages InstallWorld returns and ParseRecord parses (nil
// otherwise, so loading large indexes does not split every record).
type Package struct {
	Name             *Name
	Version          string
	Arch             string
	License          string
	Origin           string
	Maintainer       string
	URL              string
	Description      string
	Commit           string
	Depends          []Dependency
	InstallIf        []Dependency
	Provides         []Dependency
	Tags             []string
	InstalledSize    uint64
	Size             uint64
	BuildTime        uint64
	Repos            uint32
	ProviderPriority uint64
	ID               Digest
	Ipkg             *InstalledPackage
	Lines            []string
	Record           string

	Uninstallable       bool
	CachedNonRepository bool
	Cached              bool
	Layer               int

	filenameNdx  int
	marked       bool
	foreachGenid uint32
	stateInt     int
	ss           pkgState
}

// hashBlob is apk_pkg_hash_blob: the first 20 bytes of the identity.
func (p *Package) hashBlob() []byte {
	if len(p.ID.Data) < 20 {
		return p.ID.Data
	}
	return p.ID.Data[:20]
}

// String is PKG_VER_FMT: name-version.
func (p *Package) String() string { return p.Name.Name + "-" + p.Version }

// IndexLines returns the raw index record lines in order.
func (p *Package) IndexLines() []string {
	if p.Record == "" {
		return nil
	}
	return strings.Split(p.Record, "\n")
}

// Repository is the part of struct apk_repository the solver uses.
type Repository struct {
	URL      string
	TagMask  uint32
	IsRemote bool
}

// RepoTag is struct apk_repository_tag: Tag includes the "@".
type RepoTag struct {
	AllowedRepos uint32
	Tag          string
	PlainName    string
}

// Database is the in-memory part of struct apk_database the solver, the
// commit output and the test harness need.
type Database struct {
	names     []*Name
	nameIndex map[string]*Name
	nameCap   int
	packages  map[[20]byte]*Package
	pkgCap    int
	pkgList   []*Package

	// Allocation blocks for index loading (names, packages, dependency
	// lists, provider arrays, identities) and pullDeps' scratch list.
	nameSlab   []Name
	pkgSlab    []Package
	depSlab    []Dependency
	provSlab   []provider
	byteSlab   []byte
	depScratch []Dependency

	// byPos is the names in hash order at open; posBits is scratch for
	// reverseNames.
	byPos   []*Name
	posBits []uint64

	installed      []*InstalledPackage
	installedBytes uint64
	installedPkgs  int
	dirs           map[string]bool
	files          map[string]*InstalledPackage
	dirOwners      map[string]*InstalledPackage

	repos          []Repository
	repoTags       []RepoTag
	availableRepos uint32
	localRepos     uint32
	arches         []string
	activeLayers   uint32

	World []Dependency

	openComplete         bool
	compatNewfeatures    bool
	compatNotinstallable bool
	compatDepversions    bool
	performingPreupgrade bool
	forceBrokenWorld     bool
	cacheActive          bool
	permanent            bool
	genid                uint32
}

// NewDatabase returns an empty database for arch (apk_db_init plus the
// open steps that do not read files): one untagged tag, the root layer
// active, a permanent root.
func NewDatabase(arch string) *Database {
	return &Database{
		nameIndex:    map[string]*Name{},
		packages:     map[[20]byte]*Package{},
		dirs:         map[string]bool{},
		files:        map[string]*InstalledPackage{},
		dirOwners:    map[string]*InstalledPackage{},
		repoTags:     []RepoTag{{}},
		arches:       []string{arch},
		activeLayers: 1,
		permanent:    true,
	}
}

func rotl32(x uint32, r int) uint32 { return bits.RotateLeft32(x, r) }

// murmur3 is murmur3_32 of src/blob.c.
func murmur3(key string, seed uint32) uint32 {
	const c1, c2 = 0xcc9e2d51, 0x1b873593
	h := seed
	n := len(key) / 4
	for i := range n {
		b := key[4*i:]
		k := uint32(b[0]) | uint32(b[1])<<8 | uint32(b[2])<<16 | uint32(b[3])<<24
		k *= c1
		k = rotl32(k, 15)
		k *= c2
		h ^= k
		h = rotl32(h, 13)*5 + 0xe6546b64
	}
	tail := key[4*n:]
	var k uint32
	switch len(tail) {
	case 3:
		k ^= uint32(tail[2]) << 16
		fallthrough
	case 2:
		k ^= uint32(tail[1]) << 8
		fallthrough
	case 1:
		k ^= uint32(tail[0])
		k *= c1
		k = rotl32(k, 15)
		k *= c2
		h ^= k
	}
	h ^= uint32(len(key))
	h ^= h >> 16
	h *= 0x85ebca6b
	h ^= h >> 13
	h *= 0xc2b2ae35
	h ^= h >> 16
	return h
}

// queryName is apk_db_query_name.
func (db *Database) queryName(name string) *Name { return db.nameIndex[name] }

// getName is apk_db_get_name.
func (db *Database) getName(name string) *Name {
	n := db.nameIndex[name]
	if n != nil {
		return n
	}
	if len(db.nameSlab) == 0 {
		db.nameSlab = make([]Name, 256)
	}
	n = &db.nameSlab[0]
	db.nameSlab = db.nameSlab[1:]
	n.Name = name
	n.db = db
	n.hashBucket = murmur3(name, 5381) % nameHashBuckets
	n.seq = uint32(len(db.names))
	db.nameIndex[name] = n
	db.names = append(db.names, n)
	return n
}

// Names returns every name in apk's hash iteration order (20000 buckets,
// apk_hash_insert adds at the head of its bucket).
func (db *Database) Names() []*Name {
	var start [nameHashBuckets + 1]int32
	for _, n := range db.names {
		start[n.hashBucket+1]++
	}
	for b := 1; b <= nameHashBuckets; b++ {
		start[b] += start[b-1]
	}
	out := make([]*Name, len(db.names))
	for i := len(db.names) - 1; i >= 0; i-- {
		n := db.names[i]
		out[start[n.hashBucket]] = n
		start[n.hashBucket]++
	}
	return out
}

// reserve presizes the name and package maps for about n more records
// (an index record names about three names: its own, provides and
// dependencies).
func (db *Database) reserve(n int) {
	if n < 64 {
		return
	}
	want := len(db.packages) + n
	if want > db.pkgCap {
		m := make(map[[20]byte]*Package, want)
		for k, v := range db.packages {
			m[k] = v
		}
		db.packages, db.pkgCap = m, want
	}
	want = len(db.nameIndex) + 3*n
	if want > db.nameCap {
		m := make(map[string]*Name, want)
		for k, v := range db.nameIndex {
			m[k] = v
		}
		db.nameIndex, db.nameCap = m, want
	}
}

// Name returns the name record for s, nil when no record mentions it.
func (db *Database) Name(s string) *Name { return db.queryName(s) }

// getTagID is apk_db_get_tag_id for a non-NULL tag (with or without "@").
func (db *Database) getTagID(tag string) int {
	i := 1
	if strings.HasPrefix(tag, "@") {
		for ; i < len(db.repoTags); i++ {
			if db.repoTags[i].Tag == tag {
				return i
			}
		}
	} else {
		for ; i < len(db.repoTags); i++ {
			if db.repoTags[i].PlainName == tag {
				return i
			}
		}
	}
	if i >= maxRepoTags {
		return -1
	}
	t := tag
	if !strings.HasPrefix(tag, "@") {
		t = "@" + tag
	}
	db.repoTags = append(db.repoTags, RepoTag{Tag: t, PlainName: t[1:]})
	return i
}

// TagName returns the tag text ("@name", "" for tag 0).
func (db *Database) TagName(tag int) string {
	if tag < 0 || tag >= len(db.repoTags) {
		return ""
	}
	return db.repoTags[tag].Tag
}

// AddRepository is add_repository_component for one repository URL with
// an optional tag ("" untagged, else "@tag"); a URL already present only
// gains the tag. remote is apk's is_remote. It returns the repository
// index (-1 when there are already 32).
func (db *Database) AddRepository(url, tag string, remote bool) int {
	tagID := 0
	if tag != "" {
		tagID = db.getTagID(tag)
	}
	for i := range db.repos {
		if db.repos[i].URL == url {
			db.repos[i].TagMask |= 1 << uint(tagID)
			return i
		}
	}
	if len(db.repos) >= 32 {
		return -1
	}
	db.repos = append(db.repos, Repository{URL: url, TagMask: 1 << uint(tagID), IsRemote: remote})
	return len(db.repos) - 1
}

// openRepository is the success path of open_repository after the index
// of repository i was read: availability and the tags' allowed masks.
func (db *Database) openRepository(i int, network bool) {
	repo := &db.repos[i]
	mask := uint32(1) << uint(i)
	available := uint32(0)
	if network {
		available = mask
	}
	if !repo.IsRemote {
		available = mask
		db.localRepos |= mask
	}
	db.availableRepos |= available
	for tagID, m := 0, repo.TagMask; m != 0; m, tagID = m>>1, tagID+1 {
		if m&1 != 0 {
			db.repoTags[tagID].AllowedRepos |= mask
		}
	}
}

// LoadRepositoryIndex reads the APKINDEX text of repository i (added with
// AddRepository) and makes it available (open_repository with network
// allowed). A format error is apk's v2 database format error.
func (db *Database) LoadRepositoryIndex(i int, text string) error {
	db.reserve(strings.Count(text, "\nP:") + 1)
	err := db.fdbRead(text, i, 0)
	if err != nil {
		return err
	}
	db.openRepository(i, true)
	return nil
}

// FinishOpen is the end of apk_db_open: the reverse dependency lists in
// apk's name hash order, then open_complete. It returns apk's warnings
// about broken or newer index entries (without the "WARNING: " prefix).
func (db *Database) FinishOpen() []string {
	db.indexReverseDeps()
	db.openComplete = true
	var warns []string
	what := "might not function properly"
	if db.compatNotinstallable {
		what = "are not installable"
	}
	if db.compatNewfeatures {
		warns = append(warns, "This apk-tools is OLD! Some packages "+what+".")
	}
	if db.compatDepversions {
		warns = append(warns, "The indexes contain broken packages which "+what+".")
	}
	return warns
}

// indexReverseDeps prepares apk_db_name_rdepends. apk walks every name in
// hash order and appends it to the rdepends (rinstall_if) list of each
// name its providers depend on (install_if on). Here each name only
// records the packages that depend on it; its lists are built from those
// on first use (rdepends/rinstallIf), ordered by the hash position of the
// depending names, which yields exactly apk's lists.
func (db *Database) indexReverseDeps() {
	db.byPos = db.Names()
	for i, n := range db.byPos {
		n.hashPos = int32(i)
	}
	db.posBits = make([]uint64, (len(db.byPos)+63)/64)
	nn := len(db.names)
	depCnt := make([]int32, nn+1)
	iifCnt := make([]int32, nn+1)
	for _, p := range db.pkgList {
		for i := range p.Depends {
			d := &p.Depends[i]
			if !d.Conflict() {
				d.Name.isDependency = true
			}
			depCnt[d.Name.seq+1]++
		}
		for i := range p.InstallIf {
			iifCnt[p.InstallIf[i].Name.seq+1]++
		}
	}
	for i := 1; i <= nn; i++ {
		depCnt[i] += depCnt[i-1]
		iifCnt[i] += iifCnt[i-1]
	}
	depBlock := make([]*Package, depCnt[nn])
	iifBlock := make([]*Package, iifCnt[nn])
	for i, n := range db.names {
		n.revDep = depBlock[depCnt[i]:depCnt[i]:depCnt[i+1]]
		n.revIif = iifBlock[iifCnt[i]:iifCnt[i]:iifCnt[i+1]]
	}
	for _, p := range db.pkgList {
		for i := range p.Depends {
			n := p.Depends[i].Name
			n.revDep = append(n.revDep, p)
		}
		for i := range p.InstallIf {
			n := p.InstallIf[i].Name
			n.revIif = append(n.revIif, p)
		}
	}
}

// reverseNames is the list apk_db_name_rdepends gives a name whose
// depending packages are pkgs: their names and provided names, once
// each, in name hash order.
func (db *Database) reverseNames(pkgs []*Package) []*Name {
	if len(pkgs) == 0 {
		return nil
	}
	// Mark the hash positions in a bitmap (which also deduplicates), then
	// read them back in order, clearing the touched words.
	bitsSet := db.posBits
	lo, hi, n := len(bitsSet), -1, 0
	set := func(nm *Name) {
		w, b := int(nm.hashPos>>6), uint64(1)<<(nm.hashPos&63)
		if bitsSet[w]&b == 0 {
			bitsSet[w] |= b
			n++
			lo, hi = min(lo, w), max(hi, w)
		}
	}
	for _, p := range pkgs {
		set(p.Name)
		for i := range p.Provides {
			set(p.Provides[i].Name)
		}
	}
	out := make([]*Name, 0, n)
	for w := lo; w <= hi; w++ {
		for x := bitsSet[w]; x != 0; x &= x - 1 {
			out = append(out, db.byPos[w<<6+bits.TrailingZeros64(x)])
		}
		bitsSet[w] = 0
	}
	return out
}

// rdepends is name->rdepends.
func (n *Name) rdepends() []*Name {
	if !n.rdepsDone {
		n.rdepsDone = true
		n.rdeps = n.db.reverseNames(n.revDep)
	}
	return n.rdeps
}

// rinstallIf is name->rinstall_if.
func (n *Name) rinstallIf() []*Name {
	if !n.riifsDone {
		n.riifsDone = true
		n.riifs = n.db.reverseNames(n.revIif)
	}
	return n.riifs
}

func addNameToArray(name *Name, a *[]*Name) {
	for _, n := range *a {
		if n == name {
			return
		}
	}
	*a = append(*a, name)
}

// pkgRdepends is apk_db_pkg_rdepends (packages added after open).
func (db *Database) pkgRdepends(pkg *Package) {
	for i := range pkg.Depends {
		rname := pkg.Depends[i].Name
		if !pkg.Depends[i].Conflict() {
			rname.isDependency = true
		}
		rname.rdepends()
		addNameToArray(pkg.Name, &rname.rdeps)
		for j := range pkg.Provides {
			addNameToArray(pkg.Provides[j].Name, &rname.rdeps)
		}
	}
	for i := range pkg.InstallIf {
		rname := pkg.InstallIf[i].Name
		rname.rinstallIf()
		addNameToArray(pkg.Name, &rname.riifs)
		for j := range pkg.Provides {
			addNameToArray(pkg.Provides[j].Name, &rname.riifs)
		}
	}
}

// archCompatible is apk_db_arch_compatible.
func (db *Database) archCompatible(arch string) bool {
	if arch == "" {
		return true
	}
	for _, a := range db.arches {
		if a == arch {
			return true
		}
	}
	return arch == "noarch"
}

// pkgTmpl is struct apk_package_tmpl.
type pkgTmpl struct {
	pkg        Package
	hasName    bool
	hasVersion bool
}

func (t *pkgTmpl) reset(layer int) {
	t.pkg = Package{Layer: layer}
	t.hasName = false
	t.hasVersion = false
}

// addInfo is apk_pkgtmpl_add_info: 0 handled, 1 installed-db field, 2
// ignored, -1 format error.
func (db *Database) addInfo(t *pkgTmpl, field byte, value string) int {
	pkg := &t.pkg
	null := false
	switch field {
	case 'P':
		pkg.Name = db.getName(value)
		t.hasName = true
	case 'V':
		pkg.Version = value
		t.hasVersion = true
	case 'T':
		pkg.Description = value
	case 'U':
		pkg.URL = value
	case 'L':
		pkg.License = value
	case 'A':
		pkg.Arch = value
	case 'D':
		var err error
		pkg.Depends, err = db.pullDeps(value, pkg.Depends, false)
		if err != nil {
			db.compatDepversions = true
			db.compatNotinstallable = true
			pkg.Uninstallable = true
			return 2
		}
	case 'C':
		if len(db.byteSlab) < 32 {
			db.byteSlab = make([]byte, 32*512)
		}
		d, _, ok := pullDigestInto(value, db.byteSlab[:32:32])
		if ok && len(d.Data) == 20 {
			db.byteSlab = db.byteSlab[20:]
		} else {
			db.byteSlab = db.byteSlab[32:]
		}
		pkg.ID = d
		null = !ok
	case 'S':
		pkg.Size = blobPullUint(&value, 10)
	case 'I':
		pkg.InstalledSize = blobPullUint(&value, 10)
	case 'p':
		var err error
		pkg.Provides, err = db.pullDeps(value, pkg.Provides, false)
		if err != nil {
			db.compatDepversions = true
			return 2
		}
	case 'i':
		var err error
		pkg.InstallIf, err = db.pullDeps(value, pkg.InstallIf, false)
		if err != nil {
			pkg.InstallIf = pkg.InstallIf[:0]
			db.compatDepversions = true
			return 2
		}
	case 'o':
		pkg.Origin = value
	case 'm':
		pkg.Maintainer = value
	case 't':
		pkg.BuildTime = blobPullUint(&value, 10)
	case 'c':
		pkg.Commit = value
	case 'k':
		pkg.ProviderPriority = blobPullUint(&value, 10) & 0xffff
	case 'F', 'M', 'R', 'Z', 'r', 'q', 'a', 's', 'f', 'g':
		return 1
	default:
		if !(field >= 'a' && field <= 'z') {
			db.compatNotinstallable = true
			pkg.Uninstallable = true
		}
		db.compatNewfeatures = true
		return 2
	}
	if null {
		return -1
	}
	return 0
}

// addProvider is apk_provider_array_add on name's providers, growing the
// array inside a shared block instead of one allocation per name.
func (db *Database) addProvider(n *Name, p provider) {
	if len(n.providers) == cap(n.providers) {
		c := max(2*cap(n.providers), 1)
		if c > 64 {
			n.providers = append(n.providers, p)
			return
		}
		if len(db.provSlab) < c {
			db.provSlab = make([]provider, 4096)
		}
		s := append(db.provSlab[:0:c], n.providers...)
		db.provSlab = db.provSlab[c:]
		n.providers = s
	}
	n.providers = append(n.providers, p)
}

// pkgAdd is apk_db_pkg_add; nil when the template has no name, version or
// SHA-1-sized identity.
func (db *Database) pkgAdd(t *pkgTmpl) *Package {
	pkg := &t.pkg
	if !t.hasName || !t.hasVersion || len(pkg.ID.Data) < 20 {
		return nil
	}
	if !db.archCompatible(pkg.Arch) {
		pkg.Uninstallable = true
	}
	key := [20]byte(pkg.ID.Data[:20])
	idb := db.packages[key]
	oldRepos := uint32(0)
	if idb == nil {
		if len(db.pkgSlab) == 0 {
			db.pkgSlab = make([]Package, 128)
		}
		idb = &db.pkgSlab[0]
		db.pkgSlab = db.pkgSlab[1:]
		*idb = *pkg
		if idb.ID.Alg == digestSHA1 && pkg.Ipkg != nil && pkg.Ipkg.SHA256_160 {
			idb.ID.Alg = digestSHA256_160
		}
		idb.Ipkg = nil
		db.packages[key] = idb
		db.pkgList = append(db.pkgList, idb)
		db.addProvider(idb.Name, provider{pkg: idb, version: idb.Version})
		for i := range idb.Provides {
			d := &idb.Provides[i]
			db.addProvider(d.Name, provider{pkg: idb, version: d.Version})
		}
		if db.openComplete {
			db.pkgRdepends(idb)
		}
	} else {
		oldRepos = idb.Repos
		idb.Repos |= pkg.Repos
		if idb.filenameNdx == 0 {
			idb.filenameNdx = pkg.filenameNdx
		}
		if oldRepos == 0 && idb.Size != pkg.Size {
			idb.Size = pkg.Size
		}
	}
	if idb.Repos != 0 && oldRepos == 0 {
		pkg.Name.hasRepositoryProviders = true
		for i := range idb.Provides {
			idb.Provides[i].Name.hasRepositoryProviders = true
		}
	}
	if idb.Ipkg == nil && pkg.Ipkg != nil {
		idb.Ipkg = pkg.Ipkg
		idb.Ipkg.Pkg = idb
		pkg.Ipkg = nil
	}
	return idb
}

// ipkgCreate is apk_db_ipkg_create/apk_pkg_install for the template.
func (db *Database) ipkgCreate(pkg *Package) *InstalledPackage {
	if pkg.Ipkg != nil {
		return pkg.Ipkg
	}
	ipkg := &InstalledPackage{Pkg: pkg}
	pkg.Ipkg = ipkg
	db.installed = append(db.installed, ipkg)
	db.installedPkgs++
	db.installedBytes += pkg.InstalledSize
	return ipkg
}

// dirGet is the reference counting of apk_db_dir_get, kept for the
// installed database statistics.
func (db *Database) dirGet(name string) {
	name = strings.TrimRight(name, "/")
	if db.dirs[name] {
		return
	}
	db.dirs[name] = true
	if name == "" {
		return
	}
	i := strings.LastIndexByte(name, '/')
	if i >= 0 {
		db.dirGet(name[:i])
	} else {
		db.dirGet("")
	}
}

// fdbRead is apk_db_fdb_read for one text (repo >= 0 a repository index,
// RepoDBInstalled the installed database, RepoCacheInstalled the cache's
// installed index).
func (db *Database) fdbRead(text string, repo int, layer int) error {
	var t pkgTmpl
	t.reset(layer)
	var ipkg *InstalledPackage
	recStart, recEnd := 0, 0
	var owned []string
	useOwned := false
	dir := ""
	haveDir := false
	haveFile := false
	for pos := 0; pos <= len(text); {
		lineStart := pos
		var l string
		e := strings.IndexByte(text[pos:], '\n')
		if e < 0 {
			l = text[pos:]
			pos = len(text) + 1
		} else {
			l = text[pos : pos+e]
			pos += e + 1
		}
		if len(l) < 2 {
			if !t.hasName {
				if !useOwned && recEnd > recStart {
					owned = strings.Split(text[recStart:recEnd], "\n")
					useOwned = true
				}
				if !useOwned {
					recStart, recEnd = pos, pos
				}
				continue
			}
			switch {
			case repo >= 0:
				t.pkg.Repos |= 1 << uint(repo)
			case repo == RepoCacheInstalled:
				t.pkg.CachedNonRepository = true
			case repo == RepoDBInstalled && ipkg == nil:
				ipkg = db.ipkgCreate(&t.pkg)
			}
			if useOwned {
				t.pkg.Record = strings.Join(owned, "\n")
			} else {
				t.pkg.Record = text[recStart:recEnd]
			}
			if db.pkgAdd(&t) == nil {
				return ErrV2DBFormat
			}
			t.reset(layer)
			recStart, recEnd = pos, pos
			owned, useOwned = nil, false
			ipkg = nil
			haveDir, haveFile = false, false
			continue
		}
		if useOwned {
			owned = append(owned, l)
		} else {
			if recEnd == recStart {
				recStart = lineStart
			}
			recEnd = lineStart + len(l)
		}
		field := l[0]
		if l[1] != ':' {
			return ErrV2DBFormat
		}
		v := l[2:]
		r := db.addInfo(&t, field, v)
		if r == 0 {
			continue
		}
		if r == 1 && repo == RepoDBInstalled && ipkg == nil {
			ipkg = db.ipkgCreate(&t.pkg)
		}
		if repo != RepoDBInstalled || ipkg == nil {
			continue
		}
		switch field {
		case 'g':
			t.pkg.Tags = append(t.pkg.Tags, strings.Fields(v)...)
		case 'F':
			if !t.hasName {
				return ErrV2DBFormat
			}
			dir = strings.TrimRight(v, "/")
			haveDir = true
			haveFile = false
			db.dirGet(dir)
			if db.dirOwners[dir] == nil {
				db.dirOwners[dir] = ipkg
			}
		case 'a', 'M':
			if (field == 'a' && !haveFile) || !haveDir {
				return ErrV2DBFormat
			}
		case 'R':
			if !haveDir {
				return ErrV2DBFormat
			}
			path := v
			if dir != "" {
				path = dir + "/" + v
			}
			if db.files[path] == nil {
				db.files[path] = ipkg
			}
			haveFile = true
		case 'Z':
			if !haveFile {
				return ErrV2DBFormat
			}
		case 'r':
			ipkg.Replaces, _ = db.pullDeps(v, ipkg.Replaces, false)
		case 'q':
			ipkg.ReplacesPriority = blobPullUint(&v, 10)
		case 's':
			ipkg.RepositoryTag = db.getTagID(v)
		case 'f':
			for i := range len(v) {
				switch v[i] {
				case 'f':
					ipkg.BrokenFiles = true
				case 's':
					ipkg.BrokenScript = true
				case 'x':
					ipkg.BrokenXattr = true
				case 'S':
					ipkg.SHA256_160 = true
				default:
					return errTooOld
				}
			}
		default:
			return errTooOld
		}
	}
	return nil
}

// ParseRecord parses one APKINDEX record (its lines without the trailing
// empty line) into a package of a private database, as apk_db_fdb_read
// does for a repository index. nil when the record is not a package
// (no name, version or identity).
func ParseRecord(lines []string) *Package {
	db := NewDatabase("")
	text := strings.Join(lines, "\n") + "\n\n"
	err := db.fdbRead(text, 0, 0)
	if err != nil || len(db.pkgList) != 1 {
		return nil
	}
	p := db.pkgList[0]
	p.Lines = p.IndexLines()
	return p
}

// IndexHeader is apk_pkg_write_index_header followed by the `g:` line of
// apk_db_fdb_write.
func IndexHeader(p *Package) string {
	var sb strings.Builder
	sb.WriteString("C:" + pushHash(p.hashBlob()))
	sb.WriteString("\nP:" + p.Name.Name)
	sb.WriteString("\nV:" + p.Version)
	if p.Arch != "" {
		sb.WriteString("\nA:" + p.Arch)
	}
	sb.WriteString("\nS:" + strconv.FormatUint(p.Size, 10))
	sb.WriteString("\nI:" + strconv.FormatUint(p.InstalledSize, 10))
	sb.WriteString("\nT:" + p.Description)
	sb.WriteString("\nU:" + p.URL)
	sb.WriteString("\nL:" + p.License)
	if p.Origin != "" {
		sb.WriteString("\no:" + p.Origin)
	}
	if p.Maintainer != "" {
		sb.WriteString("\nm:" + p.Maintainer)
	}
	if p.BuildTime != 0 {
		sb.WriteString("\nt:" + strconv.FormatUint(p.BuildTime, 10))
	}
	if p.Commit != "" {
		sb.WriteString("\nc:" + p.Commit)
	}
	if p.ProviderPriority != 0 {
		sb.WriteString("\nk:" + strconv.FormatUint(p.ProviderPriority, 10))
	}
	sb.WriteString("\n")
	writeDeps := func(field string, deps []Dependency) {
		if len(deps) == 0 {
			return
		}
		sb.WriteString(field + PushDeps(nil, deps) + "\n")
	}
	writeDeps("D:", p.Depends)
	writeDeps("p:", p.Provides)
	writeDeps("i:", p.InstallIf)
	if len(p.Tags) > 0 {
		sb.WriteString("g:" + strings.Join(p.Tags, " ") + "\n")
	}
	return sb.String()
}
