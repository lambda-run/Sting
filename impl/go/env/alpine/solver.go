package alpine

// Literal port of apk-tools v3.0.8 src/solver.c: the up- and
// down-propagating dependency solver and generate_changeset.

import (
	"math/bits"
	"sort"
	"strings"
)

// Solver flags (apk_solver.h).
const (
	SolverUpgrade        = 0x0001
	SolverAvailable      = 0x0002
	SolverReinstall      = 0x0004
	SolverLatest         = 0x0008
	SolverIgnoreConflict = 0x0010
	SolverInstalled      = 0x0020
	SolverRemove         = 0x0040
)

const defaultPinningMask = 1 // BIT(APK_DEFAULT_REPOSITORY_TAG)

// Change is struct apk_change.
type Change struct {
	OldPkg           *Package
	NewPkg           *Package
	OldRepositoryTag int
	NewRepositoryTag int
	Reinstall        bool
}

// Changeset is struct apk_changeset.
type Changeset struct {
	NumInstall      int
	NumRemove       int
	NumAdjust       int
	NumTotalChanges int
	Changes         []Change
}

// listNode is the intrusive struct list_head of a name's dirty or
// unresolved membership.
type listNode struct {
	prev, next *listNode
	name       *Name
}

func (n *listNode) hashed() bool { return n.next != nil && n.next != n }

type nameList struct{ head listNode }

func (l *nameList) init()       { l.head.prev, l.head.next = &l.head, &l.head }
func (l *nameList) empty() bool { return l.head.next == &l.head }
func listAdd(n, prev, next *listNode) {
	next.prev = n
	n.next = next
	n.prev = prev
	prev.next = n
}
func (l *nameList) addTail(n *listNode) { listAdd(n, l.head.prev, &l.head) }
func listAddBefore(n, other *listNode)  { listAdd(n, other.prev, other) }
func listDel(n *listNode) {
	n.next.prev = n.prev
	n.prev.next = n.next
	n.next, n.prev = nil, nil
}
func (l *nameList) pop() *Name {
	n := l.head.next
	listDel(n)
	return n.name
}

// nameState is struct apk_solver_name_state; installedName/installedPkg
// share the C union with the list nodes.
type nameState struct {
	chosen             provider
	dirtyList          listNode
	unresolvedList     listNode
	installedName      *Name
	installedPkg       *Package
	orderID            int32
	requirers          uint16
	mergeDepends       int
	mergeProvides      int
	seen               bool
	locked             bool
	changesetProcessed bool
	changesetRemoved   bool
	reevaluateDeps     bool
	reevaluateIif      bool
	hasIif             bool
	noIif              bool
	hasOptions         bool
	reverseDepsDone    bool
	hasVirtualProvides bool
	hasAutoSelectable  bool
	iifNeeded          bool
	resolvenow         bool
}

// pkgState is struct apk_solver_package_state.
type pkgState struct {
	conflicts              int
	pinningAllowed         uint16
	pinningPreferred       uint16
	solverFlags            uint16
	solverFlagsInheritable uint16
	seen                   bool
	pkgAvailable           bool
	pkgSelectable          bool
	tagOK                  bool
	tagPreferred           bool
	dependenciesUsed       bool
	dependenciesMerged     bool
	inChangeset            bool
	iifTriggered           bool
	iifFailed              bool
	error                  bool
}

type solverState struct {
	db                 *Database
	changeset          *Changeset
	dirtyHead          nameList
	unresolvedHead     nameList
	selectableHead     nameList
	resolvenowHead     nameList
	errors             int
	solverFlagsInherit uint16
	pinningInherit     uint16
	defaultRepos       uint32
	orderID            uint32
	ignoreConflict     bool
}

var providerNone = provider{}

// SetNameFlags is apk_solver_set_name_flags.
func SetNameFlags(name *Name, solverFlags, inheritable uint16) {
	name.solverFlagsSet = true
	for _, p := range name.providers {
		p.pkg.ss.solverFlags |= solverFlags
		p.pkg.ss.solverFlagsInheritable |= inheritable
	}
}

// getTag is get_tag.
func (db *Database) getTag(pinningMask uint16, repos uint32) int {
	for i := range db.repoTags {
		if pinningMask&(1<<uint(i)) == 0 {
			continue
		}
		if db.repoTags[i].AllowedRepos&repos != 0 {
			return i
		}
	}
	return 0
}

func (db *Database) getPkgRepos(pkg *Package) uint32 {
	r := pkg.Repos
	if pkg.Ipkg != nil {
		r |= db.repoTags[pkg.Ipkg.RepositoryTag].AllowedRepos
	}
	return r
}

// pinningMaskRepos is apk_db_get_pinning_mask_repos.
func (db *Database) pinningMaskRepos(mask uint16) uint32 {
	var repos uint32
	for i := 0; i < len(db.repoTags) && mask != 0; i++ {
		if mask&(1<<uint(i)) == 0 {
			continue
		}
		mask &^= 1 << uint(i)
		repos |= db.repoTags[i].AllowedRepos
	}
	return repos
}

func (db *Database) pkgAvailable(pkg *Package) bool {
	return pkg.Repos&db.availableRepos != 0
}

func (ss *solverState) markError(pkg *Package) {
	if pkg == nil || pkg.ss.error {
		return
	}
	pkg.ss.error = true
	ss.errors++
}

func (ss *solverState) queueDirty(name *Name) {
	if name.ss.dirtyList.hashed() || name.ss.locked ||
		(name.ss.requirers == 0 && !name.ss.reevaluateIif) {
		return
	}
	name.ss.dirtyList.name = name
	ss.dirtyHead.addTail(&name.ss.dirtyList)
}

func queueResolvenow(name *Name) bool {
	return name.ss.reverseDepsDone && name.ss.requirers != 0 &&
		name.ss.hasAutoSelectable && !name.ss.hasOptions
}

func queueInsert(head *nameList, name *Name) {
	for n := head.head.next; n != &head.head; n = n.next {
		if name.ss.orderID < n.name.ss.orderID {
			continue
		}
		listAddBefore(&name.ss.unresolvedList, n)
		return
	}
	head.addTail(&name.ss.unresolvedList)
}

func (ss *solverState) queueUnresolved(name *Name, reevaluate bool) {
	if name.ss.locked {
		return
	}
	name.ss.unresolvedList.name = name
	if name.ss.unresolvedList.hashed() {
		if name.ss.resolvenow {
			return
		}
		if queueResolvenow(name) {
			name.ss.resolvenow = true
		} else if !reevaluate {
			return
		}
		listDel(&name.ss.unresolvedList)
	} else {
		if name.ss.requirers == 0 && !name.ss.hasIif && !name.ss.iifNeeded {
			return
		}
		name.ss.resolvenow = queueResolvenow(name)
	}
	if name.ss.resolvenow {
		ss.resolvenowHead.addTail(&name.ss.unresolvedList)
		return
	}
	if name.ss.hasAutoSelectable {
		queueInsert(&ss.selectableHead, name)
	} else {
		queueInsert(&ss.unresolvedHead, name)
	}
}

func (ss *solverState) reevaluateReverseDeps(name *Name) {
	for _, name0 := range name.rdepends() {
		if !name0.ss.seen {
			continue
		}
		name0.ss.reevaluateDeps = true
		ss.queueDirty(name0)
	}
}

func (ss *solverState) reevaluateReverseInstallif(name *Name) {
	for _, name0 := range name.rinstallIf() {
		if !name0.ss.seen || name0.ss.noIif {
			continue
		}
		name0.ss.reevaluateIif = true
		ss.queueDirty(name0)
	}
}

func (ss *solverState) reevaluateReverseInstallifPkg(pkg *Package) {
	ss.reevaluateReverseInstallif(pkg.Name)
	for i := range pkg.Provides {
		ss.reevaluateReverseInstallif(pkg.Provides[i].Name)
	}
}

func (ss *solverState) disqualifyPackage(pkg *Package) {
	pkg.ss.pkgSelectable = false
	ss.reevaluateReverseDeps(pkg.Name)
	for i := range pkg.Provides {
		ss.reevaluateReverseDeps(pkg.Provides[i].Name)
	}
	ss.reevaluateReverseInstallifPkg(pkg)
}

func (ss *solverState) dependencySatisfiable(dpkg *Package, dep *Dependency) bool {
	name := dep.Name
	if dep.Conflict() && ss.ignoreConflict {
		return true
	}
	if name.ss.locked {
		return depIsProvided(dpkg, dep, &name.ss.chosen)
	}
	pn := providerNone
	if name.ss.requirers == 0 && depIsProvided(dpkg, dep, &pn) {
		return true
	}
	for i := range name.providers {
		p := &name.providers[i]
		if p.pkg.ss.pkgSelectable && depIsProvided(dpkg, dep, p) {
			return true
		}
	}
	return false
}

func (ss *solverState) discoverName(name *Name) {
	db := ss.db
	if name.ss.seen {
		return
	}
	name.ss.seen = true
	name.ss.noIif = true
	numVirtual := 0
	for _, p := range name.providers {
		pkg := p.pkg
		if !pkg.ss.seen {
			pkg.ss.seen = true
			pkg.ss.pinningAllowed = defaultPinningMask
			pkg.ss.pinningPreferred = defaultPinningMask
			pkg.ss.pkgAvailable = pkg.filenameNdx != 0 || db.pkgAvailable(pkg)
			pkg.ss.pkgSelectable = !pkg.Uninstallable &&
				(1<<uint(pkg.Layer))&db.activeLayers != 0 &&
				(pkg.ss.pkgAvailable || pkg.Cached || pkg.filenameNdx != 0 ||
					pkg.CachedNonRepository || pkg.InstalledSize == 0 || pkg.Ipkg != nil)
			pkg.ss.iifFailed = len(pkg.InstallIf) == 0 ||
				(ss.solverFlagsInherit&SolverAvailable != 0 && !pkg.ss.pkgAvailable)
			repos := db.getPkgRepos(pkg)
			pkg.ss.tagPreferred = pkg.filenameNdx != 0 || pkg.InstalledSize == 0 ||
				repos&ss.defaultRepos != 0
			pkg.ss.tagOK = pkg.ss.tagPreferred || pkg.CachedNonRepository || pkg.Ipkg != nil
			for i := range pkg.Depends {
				ss.discoverName(pkg.Depends[i].Name)
			}
		}
		name.ss.noIif = name.ss.noIif && pkg.ss.iifFailed
		if p.pkg.Name != name {
			numVirtual++
		}
	}
	for _, name0 := range name.rinstallIf() {
		ss.discoverName(name0)
	}
	for _, p := range name.providers {
		for _, name0 := range p.pkg.Name.rinstallIf() {
			ss.discoverName(name0)
		}
		for i := range p.pkg.Provides {
			ss.discoverName(p.pkg.Provides[i].Name)
		}
	}
	var orderFlags uint32
	if !name.solverFlagsSet {
		orderFlags |= 1 << 31
	}
	if len(name.providers) != numVirtual {
		orderFlags |= 1 << 30
	}
	ss.orderID++
	name.ss.orderID = int32(orderFlags | ss.orderID)
	for _, p := range name.providers {
		for i := range p.pkg.InstallIf {
			ss.discoverName(p.pkg.InstallIf[i].Name)
		}
	}
}

func (ss *solverState) nameRequirersChanged(name *Name) {
	ss.queueUnresolved(name, false)
	ss.reevaluateReverseInstallif(name)
	ss.queueDirty(name)
}

func (ss *solverState) inheritPinningAndFlags(pkg, ppkg *Package) {
	repos := ss.db.getPkgRepos(pkg)
	if ppkg != nil {
		pkg.ss.solverFlags |= ppkg.ss.solverFlagsInheritable
		pkg.ss.solverFlagsInheritable |= ppkg.ss.solverFlagsInheritable
		pkg.ss.pinningAllowed |= ppkg.ss.pinningAllowed
	} else {
		pkg.ss.solverFlags |= ss.solverFlagsInherit
		pkg.ss.solverFlagsInheritable |= ss.solverFlagsInherit
		pkg.ss.pinningAllowed |= ss.pinningInherit
		pkg.ss.pinningPreferred = ss.pinningInherit
		pkg.ss.tagPreferred = repos&ss.db.pinningMaskRepos(pkg.ss.pinningPreferred) != 0
	}
	if repos&ss.db.pinningMaskRepos(pkg.ss.pinningAllowed) != 0 {
		pkg.ss.tagOK = true
	}
}

func (ss *solverState) applyConstraint(ppkg *Package, dep *Dependency) {
	name := dep.Name
	if dep.Conflict() && ss.ignoreConflict {
		return
	}
	if !dep.Conflict() {
		name.ss.requirers++
		if name.ss.requirers == 1 {
			ss.nameRequirersChanged(name)
		}
	}
	for i := range name.providers {
		p0 := &name.providers[i]
		pkg0 := p0.pkg
		isProvided := depIsProvided(ppkg, dep, p0)
		if !isProvided {
			pkg0.ss.conflicts++
		}
		if pkg0.ss.pkgSelectable && pkg0.ss.conflicts != 0 {
			ss.disqualifyPackage(pkg0)
		}
		if isProvided {
			ss.inheritPinningAndFlags(pkg0, ppkg)
		}
	}
}

func (ss *solverState) excludeNonProviders(name, mustProvide *Name, skipVirtuals bool) {
	if name == mustProvide || ss.ignoreConflict {
		return
	}
next:
	for _, p := range name.providers {
		if p.pkg.Name == mustProvide || !p.pkg.ss.pkgSelectable ||
			(skipVirtuals && p.version == "") {
			continue
		}
		for i := range p.pkg.Provides {
			d := &p.pkg.Provides[i]
			if d.Name == mustProvide || (skipVirtuals && d.Version == "") {
				continue next
			}
		}
		ss.disqualifyPackage(p.pkg)
	}
}

func mergeIndex(index *int, numOptions int) bool {
	if *index != numOptions {
		return false
	}
	*index = numOptions + 1
	return true
}

func mergeIndexComplete(index *int, numOptions int) bool {
	ret := *index == numOptions
	*index = 0
	return ret
}

func isProviderAutoSelectable(p *provider) bool {
	if p.version != "" {
		return true
	}
	if p.pkg.ProviderPriority != 0 {
		return true
	}
	return p.pkg.Name.ss.requirers != 0
}

func (ss *solverState) reconsiderName(name *Name) {
	var firstCandidate *Package
	numOptions, numTagNotOK := 0, 0
	hasIif, noIif := false, true
	reevaluate := false

	reevaluateDeps := name.ss.reevaluateDeps
	reevaluateIif := name.ss.reevaluateIif
	name.ss.reevaluateDeps = false
	name.ss.reevaluateIif = false

	hasAutoSelectable := false
	for pi := range name.providers {
		p := &name.providers[pi]
		pkg := p.pkg
		pkg.ss.dependenciesMerged = false
		if reevaluateDeps {
			if !pkg.ss.pkgSelectable {
				continue
			}
			for i := range pkg.Depends {
				if !ss.dependencySatisfiable(pkg, &pkg.Depends[i]) {
					ss.disqualifyPackage(pkg)
					break
				}
			}
		}
		if !pkg.ss.pkgSelectable {
			continue
		}
		if reevaluateIif && !pkg.ss.iifTriggered && !pkg.ss.iifFailed {
			pkg.ss.iifTriggered = true
			pkg.ss.iifFailed = false
			for i := range pkg.InstallIf {
				dep := &pkg.InstallIf[i]
				if !dep.Name.ss.locked {
					if dep.Conflict() {
						dep.Name.ss.iifNeeded = true
						ss.queueUnresolved(dep.Name, false)
					}
					pkg.ss.iifTriggered = false
					pkg.ss.iifFailed = false
					break
				}
				if !depIsProvided(pkg, dep, &dep.Name.ss.chosen) {
					pkg.ss.iifTriggered = false
					pkg.ss.iifFailed = true
					break
				}
			}
		}
		if reevaluateIif && pkg.ss.iifTriggered {
			for i := range pkg.InstallIf {
				ss.inheritPinningAndFlags(pkg, pkg.InstallIf[i].Name.ss.chosen.pkg)
			}
		}
		hasIif = hasIif || pkg.ss.iifTriggered
		noIif = noIif && pkg.ss.iifFailed
		hasAutoSelectable = hasAutoSelectable || pkg.ss.iifTriggered

		if name.ss.requirers == 0 {
			continue
		}

		pkg.ss.dependenciesMerged = true
		if firstCandidate == nil {
			firstCandidate = pkg
		}
		for i := range pkg.Depends {
			dep := &pkg.Depends[i]
			if !dep.Conflict() {
				mergeIndex(&dep.Name.ss.mergeDepends, numOptions)
			}
		}
		if mergeIndex(&pkg.Name.ss.mergeProvides, numOptions) && p.version == "" {
			pkg.Name.ss.hasVirtualProvides = true
		}
		for i := range pkg.Provides {
			dep := &pkg.Provides[i]
			if mergeIndex(&dep.Name.ss.mergeProvides, numOptions) && dep.Version == "" {
				dep.Name.ss.hasVirtualProvides = true
			}
		}
		if !pkg.ss.tagOK {
			numTagNotOK++
		}
		numOptions++
		if !hasAutoSelectable && isProviderAutoSelectable(p) {
			hasAutoSelectable = true
		}
	}
	name.ss.hasOptions = numOptions > 1 || numTagNotOK > 0
	name.ss.hasIif = hasIif
	name.ss.noIif = noIif
	if hasAutoSelectable != name.ss.hasAutoSelectable {
		name.ss.hasAutoSelectable = hasAutoSelectable
		reevaluate = true
	}

	if firstCandidate != nil {
		pkg := firstCandidate
		for _, p := range name.providers {
			p.pkg.ss.dependenciesUsed = p.pkg.ss.dependenciesMerged
		}
		if numOptions == 1 {
			for i := range pkg.Depends {
				dep := &pkg.Depends[i]
				if mergeIndexComplete(&dep.Name.ss.mergeDepends, numOptions) {
					ss.applyConstraint(pkg, dep)
				}
			}
		} else {
			for i := range pkg.Depends {
				name0 := pkg.Depends[i].Name
				if mergeIndexComplete(&name0.ss.mergeDepends, numOptions) &&
					name0.ss.requirers == 0 {
					name0.ss.requirers++
					ss.nameRequirersChanged(name0)
					for _, p := range name0.providers {
						ss.inheritPinningAndFlags(p.pkg, pkg)
					}
				}
			}
		}
		if mergeIndexComplete(&pkg.Name.ss.mergeProvides, numOptions) {
			ss.excludeNonProviders(pkg.Name, name, pkg.Name.ss.hasVirtualProvides)
		}
		for i := range pkg.Provides {
			dep := &pkg.Provides[i]
			if mergeIndexComplete(&dep.Name.ss.mergeProvides, numOptions) {
				ss.excludeNonProviders(dep.Name, name, dep.Name.ss.hasVirtualProvides)
			}
		}
		pkg.Name.ss.hasVirtualProvides = false
		for i := range pkg.Provides {
			pkg.Provides[i].Name.ss.hasVirtualProvides = false
		}
	}

	name.ss.reverseDepsDone = true
	for _, name0 := range name.rdepends() {
		if name0.ss.seen && !name0.ss.locked {
			name.ss.reverseDepsDone = false
			break
		}
	}
	ss.queueUnresolved(name, reevaluate)
}

func b2i(b bool) int {
	if b {
		return 1
	}
	return 0
}

func ffs(x uint32) int {
	if x == 0 {
		return 0
	}
	return bits.TrailingZeros32(x) + 1
}

func (ss *solverState) compareProviders(pA, pB *provider) int {
	db := ss.db
	pkgA, pkgB := pA.pkg, pB.pkg
	if pkgA == nil || pkgB == nil {
		return b2i(pkgA != nil) - b2i(pkgB != nil)
	}
	solverFlags := pkgA.ss.solverFlags | pkgB.ss.solverFlags
	var r int

	if solverFlags&SolverLatest != 0 &&
		pkgA.ss.pinningAllowed == defaultPinningMask &&
		pkgB.ss.pinningAllowed == defaultPinningMask {
		r = b2i(pkgA.ss.tagOK) - b2i(pkgB.ss.tagOK)
		if r != 0 {
			return r
		}
		if solverFlags&SolverAvailable != 0 {
			r = b2i(pkgA.ss.pkgAvailable) - b2i(pkgB.ss.pkgAvailable)
			if r != 0 {
				return r
			}
		} else if solverFlags&SolverReinstall != 0 {
			r = b2i(pkgA.ss.pkgSelectable) - b2i(pkgB.ss.pkgSelectable)
			if r != 0 {
				return r
			}
		}
	} else {
		r = b2i(pkgA.ss.pkgSelectable) - b2i(pkgB.ss.pkgSelectable)
		if r != 0 {
			return r
		}
		r = b2i(pkgA.ss.dependenciesUsed) - b2i(pkgB.ss.dependenciesUsed)
		if r != 0 {
			return r
		}
		r = int(int32(uint32(pkgB.ss.conflicts) - uint32(pkgA.ss.conflicts)))
		if r != 0 {
			return r
		}
		if (db.performingPreupgrade && solverFlags&SolverUpgrade == 0) ||
			solverFlags&SolverInstalled != 0 {
			r = b2i(pkgA.Ipkg != nil) - b2i(pkgB.Ipkg != nil)
			if r != 0 {
				return r
			}
		}
		r = b2i(pkgA.ss.tagOK) - b2i(pkgB.ss.tagOK)
		if r != 0 {
			return r
		}
		if solverFlags&SolverAvailable != 0 {
			r = b2i(pkgA.ss.pkgAvailable) - b2i(pkgB.ss.pkgAvailable)
			if r != 0 {
				return r
			}
		}
		r = b2i(pkgA.ss.tagPreferred) - b2i(pkgB.ss.tagPreferred)
		if r != 0 {
			return r
		}
		if solverFlags&(SolverRemove|SolverUpgrade) == 0 &&
			(pkgA.Name == pkgB.Name || pA.version != "" || pB.version != "") {
			r = b2i(pkgA.Ipkg != nil) - b2i(pkgB.Ipkg != nil)
			if r != 0 {
				return r
			}
		}
	}

	switch VersionCompare(pA.version, pB.version) {
	case VersionLess:
		return -1
	case VersionGreater:
		return 1
	}
	if pkgA.Name == pkgB.Name {
		switch VersionCompare(pkgA.Version, pkgB.Version) {
		case VersionLess:
			return -1
		case VersionGreater:
			return 1
		}
	}
	r = int(pkgA.ProviderPriority) - int(pkgB.ProviderPriority)
	if r != 0 {
		return r
	}
	if solverFlags&SolverRemove == 0 {
		r = b2i(pkgA.Ipkg != nil) - b2i(pkgB.Ipkg != nil)
		if r != 0 {
			return r
		}
	}
	r = b2i(pkgA.ss.pkgSelectable) - b2i(pkgB.ss.pkgSelectable)
	if r != 0 {
		return r
	}
	return ffs(pkgB.Repos) - ffs(pkgA.Repos)
}

func (ss *solverState) assignName(name *Name, p provider) {
	if name.ss.locked {
		if p.version == "" && name.ss.chosen.version == "" {
			return
		}
		if ss.ignoreConflict {
			return
		}
		ss.markError(p.pkg)
		ss.markError(name.ss.chosen.pkg)
		return
	}
	name.ss.locked = true
	name.ss.chosen = p
	if name.ss.unresolvedList.hashed() {
		listDel(&name.ss.unresolvedList)
	}
	if name.ss.dirtyList.hashed() {
		listDel(&name.ss.dirtyList)
	}
	if p.pkg != nil && name.ss.requirers == 0 && p.pkg.ss.iifTriggered {
		for i := range p.pkg.InstallIf {
			dep := &p.pkg.InstallIf[i]
			if !dep.Name.ss.locked {
				ss.applyConstraint(p.pkg, dep)
			}
		}
	}
	if !ss.ignoreConflict {
		for _, p0 := range name.providers {
			if p0.pkg == p.pkg {
				continue
			}
			if p.version == "" && p0.version == "" {
				continue
			}
			ss.disqualifyPackage(p0.pkg)
		}
	}
	ss.reevaluateReverseDeps(name)
	if p.pkg != nil {
		ss.reevaluateReverseInstallifPkg(p.pkg)
	} else {
		ss.reevaluateReverseInstallif(name)
	}
}

func (ss *solverState) selectPackage(name *Name) {
	chosen := provider{}
	if name.ss.requirers != 0 || name.ss.hasIif {
		for i := range name.providers {
			p := &name.providers[i]
			if name.ss.requirers == 0 &&
				(!p.pkg.ss.iifTriggered || !p.pkg.ss.tagOK || !p.pkg.ss.pkgSelectable) {
				continue
			}
			if !isProviderAutoSelectable(p) {
				continue
			}
			if ss.compareProviders(p, &chosen) > 0 {
				chosen = *p
			}
		}
	}
	pkg := chosen.pkg
	if pkg != nil {
		if !pkg.ss.pkgSelectable || !pkg.ss.tagOK {
			ss.markError(pkg)
		}
		ss.assignName(pkg.Name, provider{pkg: pkg, version: pkg.Version})
		for i := range pkg.Provides {
			d := &pkg.Provides[i]
			ss.assignName(d.Name, provider{pkg: pkg, version: d.Version})
		}
		for i := range pkg.Depends {
			ss.applyConstraint(pkg, &pkg.Depends[i])
		}
	} else {
		ss.assignName(name, providerNone)
		if name.ss.requirers > 0 {
			ss.errors++
		}
	}
}

func (ss *solverState) recordChange(opkg, npkg *Package) {
	cs := ss.changeset
	c := Change{OldPkg: opkg, NewPkg: npkg}
	if opkg != nil {
		c.OldRepositoryTag = opkg.Ipkg.RepositoryTag
	}
	if npkg != nil {
		c.NewRepositoryTag = ss.db.getTag(npkg.ss.pinningAllowed, ss.db.getPkgRepos(npkg))
		c.Reinstall = npkg.ss.solverFlags&SolverReinstall != 0
	}
	cs.Changes = append(cs.Changes, c)
	switch {
	case npkg == nil:
		cs.NumRemove++
	case opkg == nil:
		cs.NumInstall++
	case npkg != opkg || c.Reinstall || c.NewRepositoryTag != c.OldRepositoryTag:
		cs.NumAdjust++
	}
}

func csetTrackDepsAdded(pkg *Package) {
	for i := range pkg.Depends {
		d := &pkg.Depends[i]
		if d.Conflict() || d.Name.ss.installedName == nil {
			continue
		}
		d.Name.ss.installedName.ss.requirers++
	}
}

func (ss *solverState) csetTrackDepsRemoved(pkg *Package) {
	for i := range pkg.Depends {
		d := &pkg.Depends[i]
		if d.Conflict() || d.Name.ss.installedName == nil {
			continue
		}
		d.Name.ss.installedName.ss.requirers--
		if d.Name.ss.installedName.ss.requirers > 0 {
			continue
		}
		pkg0 := d.Name.ss.installedPkg
		if pkg0 != nil {
			ss.csetGenNameRemove(pkg0)
		}
	}
}

func (ss *solverState) csetCheckRemovalByDeps(pkg *Package) {
	if pkg.Name.ss.requirers == 0 && pkg.Name.ss.chosen.pkg == nil {
		ss.csetGenNameRemove(pkg)
	}
}

func (ss *solverState) csetCheckInstallByIif(name *Name) {
	pkg := name.ss.chosen.pkg
	if pkg == nil || !name.ss.seen || name.ss.changesetProcessed {
		return
	}
	for i := range pkg.InstallIf {
		dep0 := &pkg.InstallIf[i]
		name0 := dep0.Name
		if !dep0.Conflict() && !name0.ss.changesetProcessed {
			return
		}
		if !depIsProvided(pkg, dep0, &name0.ss.chosen) {
			return
		}
	}
	ss.csetGenNameChange(name)
}

func (ss *solverState) csetCheckRemovalByIif(name *Name) {
	pkg := name.ss.installedPkg
	if pkg == nil || name.ss.chosen.pkg != nil {
		return
	}
	if name.ss.changesetProcessed || name.ss.changesetRemoved {
		return
	}
	for i := range pkg.InstallIf {
		name0 := pkg.InstallIf[i].Name
		if name0.ss.changesetRemoved && name0.ss.chosen.pkg == nil {
			ss.csetCheckRemovalByDeps(pkg)
			return
		}
	}
}

func (ss *solverState) csetCheckByReverseIif(pkg *Package, cb func(*Name)) {
	if pkg == nil {
		return
	}
	for _, name := range pkg.Name.rinstallIf() {
		cb(name)
	}
	for i := range pkg.Provides {
		for _, name := range pkg.Provides[i].Name.rinstallIf() {
			cb(name)
		}
	}
}

func (ss *solverState) csetGenNamePreprocess(name *Name) {
	if name.ss.changesetProcessed {
		return
	}
	name.ss.changesetProcessed = true
	if name.ss.installedPkg != nil && (name.ss.chosen.pkg == nil || name.ss.chosen.pkg.Name != name) {
		ss.csetGenNameRemove(name.ss.installedPkg)
	}
	for _, p := range name.providers {
		pkg0 := p.pkg
		name0 := pkg0.Name
		if name0.ss.installedPkg == pkg0 && name0.ss.chosen.pkg == nil {
			ss.csetGenNameRemove(pkg0)
		}
	}
}

func (ss *solverState) csetGenNameChange(name *Name) {
	if name.ss.changesetProcessed {
		return
	}
	ss.csetGenNamePreprocess(name)
	pkg := name.ss.chosen.pkg
	if pkg == nil || pkg.ss.inChangeset {
		return
	}
	pkg.ss.inChangeset = true
	ss.csetGenNamePreprocess(pkg.Name)
	for i := range pkg.Provides {
		ss.csetGenNamePreprocess(pkg.Provides[i].Name)
	}
	opkg := pkg.Name.ss.installedPkg
	ss.csetCheckByReverseIif(opkg, ss.csetCheckRemovalByIif)
	for i := range pkg.Depends {
		ss.csetGenDep(pkg, &pkg.Depends[i])
	}
	ss.recordChange(opkg, pkg)
	ss.csetCheckByReverseIif(pkg, ss.csetCheckInstallByIif)
	csetTrackDepsAdded(pkg)
	if opkg != nil {
		ss.csetTrackDepsRemoved(opkg)
	}
}

func (ss *solverState) csetGenNameRemove(pkg *Package) {
	name := pkg.Name
	if pkg.ss.inChangeset || (name.ss.chosen.pkg != nil && name.ss.chosen.pkg.Name == name) {
		return
	}
	name.ss.changesetRemoved = true
	pkg.ss.inChangeset = true
	ss.db.foreachReverseDependency(pkg, foreachInstalled|depSatisfies, func(pkg0 *Package, _ *Dependency, _ *Package) {
		ss.csetGenNameRemove(pkg0)
	})
	ss.csetCheckByReverseIif(pkg, ss.csetCheckRemovalByIif)
	ss.recordChange(pkg, nil)
	ss.csetTrackDepsRemoved(pkg)
}

func (ss *solverState) csetGenDep(ppkg *Package, dep *Dependency) {
	name := dep.Name
	pkg := name.ss.chosen.pkg
	if dep.Conflict() && ss.ignoreConflict {
		return
	}
	if !depIsProvided(ppkg, dep, &name.ss.chosen) {
		ss.markError(ppkg)
	}
	ss.csetGenNameChange(name)
	if pkg != nil && pkg.ss.error {
		ss.markError(ppkg)
	}
}

func (ss *solverState) generateChangeset(world []Dependency) {
	db := ss.db
	cs := ss.changeset
	cs.Changes = cs.Changes[:0]
	for _, name := range db.names {
		name.ss.installedPkg = nil
		name.ss.installedName = nil
		name.ss.requirers = 0
	}
	for _, ipkg := range db.installed {
		pkg := ipkg.Pkg
		pkg.Name.ss.installedPkg = pkg
		pkg.Name.ss.installedName = pkg.Name
		for i := range pkg.Provides {
			d := &pkg.Provides[i]
			if d.Version != "" {
				d.Name.ss.installedName = pkg.Name
			}
		}
	}
	for _, ipkg := range db.installed {
		csetTrackDepsAdded(ipkg.Pkg)
	}
	for _, ipkg := range db.installed {
		ss.csetCheckRemovalByDeps(ipkg.Pkg)
	}
	for i := range world {
		ss.csetGenDep(nil, &world[i])
	}
	for _, ipkg := range db.installed {
		ss.csetGenNameChange(ipkg.Pkg.Name)
	}
	cs.NumTotalChanges = cs.NumInstall + cs.NumRemove + cs.NumAdjust
}

func (db *Database) resetSolverState() {
	for _, name := range db.names {
		name.ss = nameState{}
	}
	for _, pkg := range db.pkgList {
		pkg.ss = pkgState{}
	}
}

// nameCmpDisplay is apk_name_cmp_display.
func nameCmpDisplay(a, b *Name) int {
	r := strcasecmp(a.Name, b.Name)
	if r != 0 {
		return r
	}
	return strings.Compare(a.Name, b.Name)
}

func strcasecmp(a, b string) int {
	n := min(len(a), len(b))
	for i := range n {
		ca, cb := toLower(a[i]), toLower(b[i])
		if ca != cb {
			return int(ca) - int(cb)
		}
	}
	return len(a) - len(b)
}

func toLower(c byte) byte {
	if c >= 'A' && c <= 'Z' {
		return c + 'a' - 'A'
	}
	return c
}

func sortDepsByName(deps []Dependency) {
	sort.SliceStable(deps, func(i, j int) bool { return nameCmpDisplay(deps[i].Name, deps[j].Name) < 0 })
}

// Solve is apk_solver_solve: it sorts world by name, fills cs and returns
// the number of errors.
func (db *Database) Solve(solverFlags uint16, world []Dependency, cs *Changeset) int {
	sortDepsByName(world)
	var ss *solverState
	for {
		ss = &solverState{db: db, changeset: cs}
		ss.defaultRepos = db.pinningMaskRepos(defaultPinningMask)
		ss.ignoreConflict = solverFlags&SolverIgnoreConflict != 0
		ss.dirtyHead.init()
		ss.unresolvedHead.init()
		ss.selectableHead.init()
		ss.resolvenowHead.init()
		ss.solverFlagsInherit = solverFlags
		for i := range world {
			if !world[i].Broken {
				ss.discoverName(world[i].Name)
			}
		}
		for i := range world {
			if !world[i].Broken {
				ss.pinningInherit = 1 << uint(world[i].RepositoryTag)
				ss.applyConstraint(nil, &world[i])
			}
		}
		ss.solverFlagsInherit = 0
		ss.pinningInherit = 0
		for {
			for !ss.dirtyHead.empty() {
				name := ss.dirtyHead.pop()
				ss.reconsiderName(name)
			}
			var name *Name
			switch {
			case !ss.resolvenowHead.empty():
				name = ss.resolvenowHead.pop()
			case !ss.selectableHead.empty():
				name = ss.selectableHead.pop()
			case !ss.unresolvedHead.empty():
				name = ss.unresolvedHead.pop()
			}
			if name == nil {
				break
			}
			ss.selectPackage(name)
		}
		ss.generateChangeset(world)
		if ss.errors != 0 && db.forceBrokenWorld {
			for i := range world {
				pkg := world[i].Name.ss.chosen.pkg
				if pkg == nil || pkg.ss.error {
					world[i].Broken = true
				}
			}
			db.resetSolverState()
			continue
		}
		break
	}
	for i := range world {
		if world[i].Name.ss.chosen.pkg == nil {
			continue
		}
		world[i].Layer = world[i].Name.ss.chosen.pkg.Layer
	}
	db.resetSolverState()
	return ss.errors
}

// foreachGenid is apk_foreach_genid.
func (db *Database) foreachGenid() uint32 {
	db.genid += (^uint32(foreachGenidMask)) + 1
	return db.genid
}

// pkgMatchGenid is apk_pkg_match_genid.
func pkgMatchGenid(pkg *Package, match uint32) bool {
	genid := match & foreachGenidMask
	if pkg != nil && genid != 0 {
		if pkg.foreachGenid >= genid {
			return true
		}
		pkg.foreachGenid = genid
	}
	return false
}

// foreachMatchingDependency is apk_pkg_foreach_matching_dependency.
func foreachMatchingDependency(pkg *Package, deps []Dependency, match uint32, mpkg *Package, cb func(*Package, *Dependency, *Package)) {
	oneDepOnly := match&foreachGenidMask != 0 && match&foreachDep == 0
	if pkgMatchGenid(pkg, match) {
		return
	}
	for i := range deps {
		d := &deps[i]
		if uint32(depAnalyze(pkg, d, mpkg))&match != 0 {
			cb(pkg, d, mpkg)
			if oneDepOnly {
				break
			}
		}
	}
}

func foreachReverseDependencyIn(pkg *Package, rdepends []*Name, match uint32, cb func(*Package, *Dependency, *Package)) {
	marked := match&foreachMarked != 0
	installed := match&foreachInstalled != 0
	oneDepOnly := match&foreachGenidMask != 0 && match&foreachDep == 0
	noConflicts := match&foreachNoConflicts != 0
	for _, name0 := range rdepends {
		for _, p0 := range name0.providers {
			pkg0 := p0.pkg
			if installed && pkg0.Ipkg == nil {
				continue
			}
			if marked && !pkg0.marked {
				continue
			}
			if pkgMatchGenid(pkg0, match) {
				continue
			}
			for i := range pkg0.Depends {
				d0 := &pkg0.Depends[i]
				if noConflicts && d0.Conflict() {
					continue
				}
				if uint32(depAnalyze(pkg0, d0, pkg))&match != 0 {
					cb(pkg0, d0, pkg)
					if oneDepOnly {
						break
					}
				}
			}
		}
	}
}

// foreachReverseDependency is apk_pkg_foreach_reverse_dependency.
func (db *Database) foreachReverseDependency(pkg *Package, match uint32, cb func(*Package, *Dependency, *Package)) {
	foreachReverseDependencyIn(pkg, pkg.Name.rdepends(), match, cb)
	for i := range pkg.Provides {
		foreachReverseDependencyIn(pkg, pkg.Provides[i].Name.rdepends(), match, cb)
	}
}

// pkgGetInstalled is apk_pkg_get_installed.
func pkgGetInstalled(name *Name) *Package {
	for _, p := range name.providers {
		if p.pkg.Name == name && p.pkg.Ipkg != nil {
			return p.pkg
		}
	}
	return nil
}

// pkgVersionCompare is apk_pkg_version_compare.
func pkgVersionCompare(a, b *Package) int {
	if a.Version == b.Version {
		return VersionEqual
	}
	return VersionCompare(a.Version, b.Version)
}

// pkgCmpDisplay is apk_pkg_cmp_display.
func pkgCmpDisplay(a, b *Package) int {
	if a.Name != b.Name {
		return nameCmpDisplay(a.Name, b.Name)
	}
	switch pkgVersionCompare(a, b) {
	case VersionLess:
		return -1
	case VersionGreater:
		return 1
	}
	return 0
}
