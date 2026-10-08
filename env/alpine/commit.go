package alpine

// Port of the output side of apk-tools v3.0.8 src/commit.c (change lines,
// summaries, the "unable to select packages" analysis) for a simulated
// commit, with the apk_out/apk_indent printers of src/print.c and
// apk_db_check_world of src/database.c.

import (
	"bytes"
	"fmt"
	"io"
	"sort"
	"strconv"
	"strings"
)

// Out is struct apk_out: messages go to Stdout, errors and warnings (and
// the error analysis) to Stderr. Width is the terminal width apk uses for
// wrapping (50 when the output is not a terminal).
type Out struct {
	Verbosity int
	Stdout    io.Writer
	Stderr    io.Writer
	Width     int
}

// NewOut returns apk's default output state (verbosity 1, width 50).
func NewOut(stdout, stderr io.Writer) *Out {
	return &Out{Verbosity: 1, Stdout: stdout, Stderr: stderr, Width: 50}
}

func (o *Out) line(w io.Writer, prefix, format string, a ...any) {
	io.WriteString(w, prefix+fmt.Sprintf(format, a...)+"\n")
}

// Err is apk_err.
func (o *Out) Err(format string, a ...any) { o.line(o.Stderr, "ERROR: ", format, a...) }

// Warn is apk_warn.
func (o *Out) Warn(format string, a ...any) {
	if o.Verbosity >= 0 {
		o.line(o.Stderr, "WARNING: ", format, a...)
	}
}

// Msg is apk_msg.
func (o *Out) Msg(format string, a ...any) {
	if o.Verbosity >= 1 {
		o.line(o.Stdout, "", format, a...)
	}
}

// Print is apk_out.
func (o *Out) Print(format string, a ...any) { o.line(o.Stdout, "", format, a...) }

// indent is struct apk_indent.
type indent struct {
	out       *Out
	err       bool
	x, indent int
}

func (i *indent) print(s string) int {
	w := i.out.Stdout
	if i.err {
		w = i.out.Stderr
	}
	io.WriteString(w, s)
	return len(s)
}

func (i *indent) line(s string) {
	i.print(s)
	i.x, i.indent = 0, 0
}

func (i *indent) group(ind int, s string) {
	i.x = i.print(s)
	if ind != 0 {
		i.indent = ind
	} else {
		i.indent = i.x + 1
	}
	if strings.HasSuffix(s, "\n") {
		i.x = 0
	}
}

func (i *indent) end() {
	if i.x != 0 {
		i.print("\n")
		i.x, i.indent = 0, 0
	}
}

func (i *indent) item(s string) {
	switch {
	case i.x <= i.indent:
		i.x += i.print(strings.Repeat(" ", i.indent-i.x) + s)
	case i.x+len(s)+1 >= i.out.Width:
		i.x = i.print("\n"+strings.Repeat(" ", i.indent)+s) - 1
	default:
		i.x += i.print(" " + s)
	}
}

func (i *indent) words(text string) {
	for _, w := range strings.Fields(text) {
		i.item(w)
	}
}

var sizeUnits = []string{"B", "KiB", "MiB", "GiB", "TiB"}

// humanSize is apk_fmt_human_size(..., 1).
func humanSize(val uint64) string {
	s := float32(val)
	i := 0
	for ; i < len(sizeUnits)-1 && s >= 10000; i++ {
		s /= 1024
		val /= 1024
	}
	if i < 2 {
		return strconv.FormatUint(val, 10) + " " + sizeUnits[i]
	}
	return fmt.Sprintf("%.1f %s", s, sizeUnits[i])
}

// CheckWorld is apk_db_check_world: a warning per world dependency whose
// tag no repository declares; it returns their number.
func (db *Database) CheckWorld(out *Out, world []Dependency) int {
	if db.forceBrokenWorld {
		return 0
	}
	bad := 0
	for i := range world {
		dep := &world[i]
		tag := dep.RepositoryTag
		if tag == 0 || (tag > 0 && db.repoTags[tag].AllowedRepos != 0) {
			continue
		}
		if tag < 0 {
			tag = 0
		}
		out.Warn("The repository tag for world dependency '%s%s' does not exist",
			dep.Name.Name, db.repoTags[tag].Tag)
		bad++
	}
	return bad
}

func (db *Database) pkgAvailableForCommit(pkg *Package) bool {
	return pkg.Cached || pkg.filenameNdx != 0 || db.pkgAvailable(pkg)
}

type commitStats struct {
	bytes    uint64
	changes  int
	packages int
}

func changeSize(c *Change) uint64 {
	if c.NewPkg != nil {
		return c.NewPkg.Size
	}
	return c.OldPkg.Size / 16
}

func countChange(c *Change, st *commitStats) {
	if c.NewPkg != c.OldPkg || c.Reinstall {
		st.bytes += changeSize(c)
	} else if c.NewRepositoryTag == c.OldRepositoryTag {
		return
	}
	st.packages++
	st.changes++
}

func calcPrecision(num int) int {
	p := 1
	for num >= 10 {
		p++
		num /= 10
	}
	return p
}

func (db *Database) printChange(out *Out, c *Change, done, total, digits int) bool {
	oldpkg, newpkg := c.OldPkg, c.NewPkg
	status := fmt.Sprintf("(%*d/%d)", digits, done+1, total)
	var name *Name
	if newpkg != nil {
		name = newpkg.Name
	} else {
		name = oldpkg.Name
	}
	msg := ""
	oneversion := ""
	hasOne := false
	switch {
	case oldpkg == nil:
		msg = "Installing"
		oneversion, hasOne = newpkg.Version, true
	case newpkg == nil:
		msg = "Purging"
		oneversion, hasOne = oldpkg.Version, true
	case newpkg == oldpkg:
		if c.Reinstall {
			if db.pkgAvailableForCommit(newpkg) {
				msg = "Reinstalling"
			} else {
				msg = "[APK unavailable, skipped] Reinstalling"
			}
		} else if c.OldRepositoryTag != c.NewRepositoryTag {
			msg = "Updating pinning"
		}
		oneversion, hasOne = newpkg.Version, true
	default:
		switch pkgVersionCompare(newpkg, oldpkg) {
		case VersionLess:
			msg = "Downgrading"
		case VersionEqual:
			msg = "Replacing"
		case VersionGreater:
			msg = "Upgrading"
		}
	}
	if msg == "" {
		return false
	}
	tag := db.repoTags[c.NewRepositoryTag].Tag
	if hasOne {
		out.Msg("%s %s %s%s (%s)", status, msg, name.Name, tag, oneversion)
	} else {
		out.Msg("%s %s %s%s (%s -> %s)", status, msg, name.Name, tag, oldpkg.Version, newpkg.Version)
	}
	return true
}

func (db *Database) dumpPackages(out *Out, changes []Change, cmp func(*Change) bool, details bool, msg string) int {
	ind := indent{out: out}
	match := 0
	for k := range changes {
		c := &changes[k]
		if !cmp(c) {
			continue
		}
		if match == 0 {
			ind.group(2, msg+":\n")
		}
		var name *Name
		if c.NewPkg != nil {
			name = c.NewPkg.Name
		} else {
			name = c.OldPkg.Name
		}
		tag := db.repoTags[c.NewRepositoryTag].Tag
		if details {
			if !c.Reinstall && c.NewPkg != nil && c.OldPkg != nil {
				out.Print("  %s%s (%s -> %s)", name.Name, tag, c.OldPkg.Version, c.NewPkg.Version)
			} else {
				v := ""
				if c.OldPkg != nil {
					v = c.OldPkg.Version
				} else {
					v = c.NewPkg.Version
				}
				out.Print("  %s%s (%s)", name.Name, tag, v)
			}
		} else {
			ind.item(name.Name)
		}
		match++
	}
	ind.end()
	return match
}

func changeName(c *Change) *Name {
	if c.OldPkg != nil {
		return c.OldPkg.Name
	}
	return c.NewPkg.Name
}

func cmpNonRepositoryVerbose(c *Change) bool {
	return c.NewPkg != nil && !c.NewPkg.Name.hasRepositoryProviders
}

func cmpNonRepository(c *Change) bool {
	if !cmpNonRepositoryVerbose(c) {
		return false
	}
	return !strings.HasPrefix(c.NewPkg.Name.Name, ".")
}

func cmpRemove(c *Change) bool    { return c.NewPkg == nil }
func cmpNew(c *Change) bool       { return c.OldPkg == nil }
func cmpReinstall(c *Change) bool { return c.Reinstall }

func cmpDowngrade(c *Change) bool {
	if c.NewPkg == nil || c.OldPkg == nil {
		return false
	}
	return pkgVersionCompare(c.NewPkg, c.OldPkg)&VersionLess != 0
}

func cmpUpgrade(c *Change) bool {
	if c.NewPkg == nil || c.OldPkg == nil {
		return false
	}
	return pkgVersionCompare(c.NewPkg, c.OldPkg)&(VersionGreater|VersionEqual) != 0 &&
		c.NewPkg != c.OldPkg
}

// CommitChangeset is apk_solver_commit_changeset for a simulated commit
// (nothing is installed): it prints what apk prints and returns apk's
// result (negative for an aborted commit, else the number of errors).
func (db *Database) CommitChangeset(out *Out, cs *Changeset, world []Dependency) int {
	if db.CheckWorld(out, world) != 0 {
		out.Err("Not committing changes due to missing repository tags.")
		return -1
	}
	var total, done commitStats
	var sizeDiff int64
	var downloadSize uint64
	pkgDiff, errors := 0, 0
	for k := range cs.Changes {
		c := &cs.Changes[k]
		countChange(c, &total)
		if c.NewPkg != nil {
			sizeDiff += int64(c.NewPkg.InstalledSize)
			pkgDiff++
			if c.NewPkg != c.OldPkg && c.NewPkg.Repos&db.localRepos == 0 {
				downloadSize += c.NewPkg.Size
			}
		}
		if c.OldPkg != nil {
			sizeDiff -= int64(c.OldPkg.InstalledSize)
			pkgDiff--
		}
	}
	digits := calcPrecision(total.changes)

	if out.Verbosity > 1 {
		sorted := append([]Change(nil), cs.Changes...)
		sort.SliceStable(sorted, func(i, j int) bool {
			return nameCmpDisplay(changeName(&sorted[i]), changeName(&sorted[j])) < 0
		})
		details := out.Verbosity >= 2
		nonRepo := cmpNonRepository
		if details {
			nonRepo = cmpNonRepositoryVerbose
		}
		db.dumpPackages(out, sorted, nonRepo, false,
			"NOTE: Consider running apk upgrade with --prune and/or --available.\n"+
				"The following packages are no longer available from a repository")
		r := db.dumpPackages(out, sorted, cmpRemove, details, "The following packages will be REMOVED")
		r += db.dumpPackages(out, sorted, cmpDowngrade, details, "The following packages will be DOWNGRADED")
		if r != 0 || out.Verbosity > 2 {
			db.dumpPackages(out, sorted, cmpNew, details, "The following NEW packages will be installed")
			db.dumpPackages(out, sorted, cmpUpgrade, details, "The following packages will be upgraded")
			db.dumpPackages(out, sorted, cmpReinstall, details, "The following packages will be reinstalled")
			if downloadSize != 0 {
				out.Msg("Need to download %s of packages.", humanSize(downloadSize))
			}
			abs := sizeDiff
			what := "additional disk space will be used"
			if sizeDiff < 0 {
				abs = -sizeDiff
				what = "disk space will be freed"
			}
			out.Msg("After this operation, %s of %s.", humanSize(uint64(abs)), what)
		}
	}

	for k := range cs.Changes {
		c := &cs.Changes[k]
		r := 0
		if c.OldPkg != nil && (c.OldPkg.Ipkg.BrokenFiles || c.OldPkg.Ipkg.BrokenScript) {
			r = 1
		}
		if db.printChange(out, c, done.changes, total.changes, digits) {
			if c.NewPkg != nil && c.NewPkg.Ipkg != nil {
				c.NewPkg.Ipkg.RepositoryTag = c.NewRepositoryTag
			}
		}
		errors += r
		countChange(c, &done)
	}

	db.World = append([]Dependency(nil), world...)

	if !db.performingPreupgrade {
		msg := "OK:"
		if errors != 0 {
			s := ""
			if errors > 1 {
				s = "s"
			}
			msg = fmt.Sprintf("%d error%s;", errors, s)
		}
		installedBytes := uint64(int64(db.installedBytes) + sizeDiff)
		installedPackages := db.installedPkgs + pkgDiff
		if out.Verbosity > 1 {
			out.Msg("%s %d packages, %d dirs, %d files, %s", msg, installedPackages,
				len(db.dirs), len(db.files), humanSize(installedBytes))
		} else {
			out.Msg("%s %s in %d packages", msg, humanSize(installedBytes), installedPackages)
		}
	}
	return errors
}

// Commit is apk_solver_commit: check the world's tags, solve, then print
// the simulated commit or apk's error analysis. It returns apk's result.
func (db *Database) Commit(out *Out, solverFlags uint16, world []Dependency) int {
	if db.CheckWorld(out, world) != 0 {
		out.Err("Not committing changes due to missing repository tags.")
		return -1
	}
	var cs Changeset
	r := db.Solve(solverFlags, world, &cs)
	if r == 0 {
		return db.CommitChangeset(out, &cs, world)
	}
	db.PrintErrors(out, &cs, world)
	return r
}

const (
	statePresent     = 0x80000000
	stateMissing     = 0x40000000
	stateVirtualOnly = 0x20000000
	stateInstallIf   = 0x10000000
	stateCountMask   = 0x0000ffff
)

type printState struct {
	db        *Database
	world     []Dependency
	i         indent
	label     string
	hasLabel  bool
	numLabels int
	match     int
}

func (ps *printState) labelStart(text string) {
	if ps.hasLabel {
		ps.i.line("  " + ps.label + ":\n")
		ps.hasLabel = false
		ps.numLabels++
	}
	if ps.i.x == 0 {
		ps.i.group(0, "    "+text)
	}
}

func (ps *printState) labelEnd() { ps.i.end() }

func (ps *printState) setLabel(s string) {
	ps.label = s
	ps.hasLabel = true
}

func (ps *printState) printPinningErrors(pkg *Package, tag int) {
	db := ps.db
	if pkg.Ipkg != nil {
		return
	}
	switch {
	case !db.pkgAvailable(pkg) && !pkg.Cached && pkg.filenameNdx == 0:
		ps.labelStart("masked in:")
		ps.i.item("--no-network")
	case (1<<uint(pkg.Layer))&db.activeLayers == 0:
		ps.labelStart("masked in:")
		ps.i.item("layer")
	case pkg.Repos == 0 && pkg.Cached:
		ps.labelStart("masked in:")
		ps.i.item("cache")
	default:
		if pkg.Repos&db.pinningMaskRepos(uint16(defaultPinningMask|1<<uint(tag))) != 0 {
			return
		}
		for i := range db.repoTags {
			if pkg.Repos&db.repoTags[i].AllowedRepos != 0 {
				ps.labelStart("masked in:")
				ps.i.item(db.repoTags[i].Tag)
			}
		}
	}
	ps.labelEnd()
}

func (ps *printState) printConflicts(pkg *Package) {
	for _, p := range pkg.Name.providers {
		if p.pkg == pkg || !p.pkg.marked {
			continue
		}
		ps.labelStart("conflicts:")
		ps.i.item(p.pkg.String())
	}
	for k := range pkg.Provides {
		d := &pkg.Provides[k]
		once := true
		for _, p := range d.Name.providers {
			if !p.pkg.marked {
				continue
			}
			if d.Version == "" && p.version == "" {
				continue
			}
			if once && p.pkg == pkg && p.version == d.Version {
				once = false
				continue
			}
			ps.labelStart("conflicts:")
			ps.i.item(p.pkg.String() + "[" + d.String() + "]")
		}
	}
	ps.labelEnd()
}

type matchedDep struct {
	pkg *Package
	dep *Dependency
}

func (ps *printState) printMdeps(label string, deps *[]matchedDep) {
	if len(*deps) == 0 {
		return
	}
	ps.labelStart(label)
	sort.SliceStable(*deps, func(a, b int) bool {
		m1, m2 := (*deps)[a], (*deps)[b]
		if m1.pkg != nil && m2.pkg != nil {
			r := pkgCmpDisplay(m1.pkg, m2.pkg)
			if r != 0 {
				return r < 0
			}
		}
		return m1.dep.Op < m2.dep.Op
	})
	for _, m := range *deps {
		if m.pkg == nil {
			ps.i.item("world[" + m.dep.String() + ps.db.repoTags[m.dep.RepositoryTag].Tag + "]")
		} else {
			ps.i.item(m.pkg.String() + "[" + m.dep.String() + "]")
		}
	}
	*deps = (*deps)[:0]
}

func (ps *printState) printDeps(pkg *Package, match int) {
	label := "breaks:"
	if match&depSatisfies != 0 {
		label = "satisfies:"
	}
	var deps []matchedDep
	cb := func(pkg0 *Package, d0 *Dependency, _ *Package) {
		deps = append(deps, matchedDep{pkg: pkg0, dep: d0})
	}
	ps.match = match
	m := uint32(match | foreachMarked | foreachDep)
	foreachMatchingDependency(nil, ps.world, m|ps.db.foreachGenid(), pkg, cb)
	ps.printMdeps(label, &deps)
	ps.db.foreachReverseDependency(pkg, m|ps.db.foreachGenid(), cb)
	ps.printMdeps(label, &deps)
	ps.labelEnd()
}

func (ps *printState) printBrokenDeps(deps []Dependency, label string) {
	for k := range deps {
		if !deps[k].Broken {
			continue
		}
		ps.labelStart(label)
		ps.i.item(deps[k].String())
	}
	ps.labelEnd()
}

func (ps *printState) analyzePackage(pkg *Package, tag int) {
	ps.setLabel(pkg.String())
	if pkg.Uninstallable {
		ps.labelStart("error:")
		ps.i.item("uninstallable")
		ps.labelEnd()
		if !ps.db.archCompatible(pkg.Arch) {
			ps.labelStart("arch:")
			ps.i.item(pkg.Arch)
			ps.labelEnd()
		}
		ps.printBrokenDeps(pkg.Depends, "depends:")
		ps.printBrokenDeps(pkg.Provides, "provides:")
		ps.printBrokenDeps(pkg.InstallIf, "install_if:")
	}
	ps.printPinningErrors(pkg, tag)
	ps.printConflicts(pkg)
	ps.printDeps(pkg, depConflicts)
	if !ps.hasLabel {
		ps.printDeps(pkg, depSatisfies)
	}
}

func (ps *printState) analyzeMissingName(name *Name) {
	db := ps.db
	if len(name.providers) != 0 {
		ps.setLabel(name.Name + " (virtual)")
		ps.labelStart("note:")
		ps.i.words("please select one of the 'provided by' packages explicitly")
		ps.labelEnd()

		ps.labelStart("provided by:")
		for _, p0 := range name.providers {
			p0.pkg.Name.stateInt++
		}
		for _, p0 := range name.providers {
			name0 := p0.pkg.Name
			refs := name0.stateInt & stateCountMask
			if refs == len(name0.providers) {
				ps.i.item(name0.Name)
				name0.stateInt &^= stateCountMask
			} else if refs > 0 {
				ps.i.item(p0.pkg.String())
				name0.stateInt--
			}
		}
		ps.labelEnd()
	} else {
		ps.setLabel(name.Name + " (no such package)")
	}

	ps.labelStart("required by:")
	for k := range ps.world {
		d0 := &ps.world[k]
		if d0.Name != name || d0.Conflict() {
			continue
		}
		ps.i.item("world[" + d0.String() + db.repoTags[d0.RepositoryTag].Tag + "]")
	}
	genid := db.foreachGenid()
	for _, name0 := range name.rdepends() {
	nextName:
		for _, p0 := range name0.providers {
			if !p0.pkg.marked {
				continue
			}
			if p0.pkg.foreachGenid == genid {
				continue
			}
			p0.pkg.foreachGenid = genid
			for k := range p0.pkg.Depends {
				d0 := &p0.pkg.Depends[k]
				if d0.Name != name || d0.Conflict() {
					continue
				}
				ps.i.item(p0.pkg.String() + "[" + d0.String() + "]")
				break nextName
			}
		}
	}
	ps.labelEnd()
}

func (ps *printState) analyzeDeps(deps []Dependency) {
	for k := range deps {
		d0 := &deps[k]
		name0 := d0.Name
		if d0.Conflict() {
			continue
		}
		if name0.stateInt&(stateInstallIf|statePresent|stateMissing) != 0 {
			continue
		}
		name0.stateInt |= stateMissing
		ps.analyzeMissingName(name0)
	}
}

func errDiscoverReverseIif(name *Name) {
	for _, name0 := range name.rinstallIf() {
		for _, p := range name0.providers {
			if !p.pkg.marked || len(p.pkg.InstallIf) == 0 {
				continue
			}
			ok := true
			for k := range p.pkg.InstallIf {
				d := &p.pkg.InstallIf[k]
				if d.Conflict() == (d.Name.stateInt&(statePresent|stateInstallIf) != 0) {
					ok = false
					break
				}
			}
			if ok {
				errDiscoverName(p.pkg.Name, stateInstallIf)
				for k := range p.pkg.Provides {
					errDiscoverName(p.pkg.Provides[k].Name, stateInstallIf)
				}
			}
		}
	}
}

func isNameConcrete(pkg *Package, name *Name) bool {
	if pkg.Name == name {
		return true
	}
	for k := range pkg.Provides {
		d := &pkg.Provides[k]
		if d.Name != name || d.Version == "" {
			continue
		}
		return true
	}
	return false
}

func errDiscoverName(name *Name, pkgState int) {
	for _, p := range name.providers {
		state := pkgState
		if !p.pkg.marked {
			continue
		}
		if (state == statePresent || state == stateInstallIf) &&
			p.pkg.ProviderPriority == 0 && !isNameConcrete(p.pkg, name) {
			state = stateVirtualOnly
		}
		if p.pkg.stateInt&state != 0 {
			continue
		}
		p.pkg.stateInt |= state
		p.pkg.Name.stateInt |= state
		for k := range p.pkg.Provides {
			d := &p.pkg.Provides[k]
			depState := state
			if depState == stateInstallIf && d.Version == "" {
				depState = stateVirtualOnly
			}
			d.Name.stateInt |= depState
		}
		errDiscoverDeps(p.pkg.Depends)
		if state == statePresent || state == stateInstallIf {
			errDiscoverReverseIif(p.pkg.Name)
			for k := range p.pkg.Provides {
				errDiscoverReverseIif(p.pkg.Provides[k].Name)
			}
		}
	}
}

func errDiscoverDeps(deps []Dependency) {
	for k := range deps {
		if deps[k].Conflict() {
			continue
		}
		errDiscoverName(deps[k].Name, statePresent)
	}
}

// PrintErrors is apk_solver_print_errors.
func (db *Database) PrintErrors(out *Out, cs *Changeset, world []Dependency) {
	for k := range cs.Changes {
		if cs.Changes[k].NewPkg != nil {
			cs.Changes[k].NewPkg.marked = true
		}
	}
	errDiscoverDeps(world)
	ps := &printState{db: db, world: world}
	out.Err("unable to select packages:")
	ps.i = indent{out: out, err: true}
	ps.analyzeDeps(world)
	for k := range cs.Changes {
		pkg := cs.Changes[k].NewPkg
		if pkg == nil {
			continue
		}
		ps.analyzePackage(pkg, cs.Changes[k].NewRepositoryTag)
		ps.analyzeDeps(pkg.Depends)
	}
	if ps.numLabels == 0 {
		ps.i.line("Huh? Error reporter did not find the broken constraints.\n")
	}
}

// InstallResult is the outcome of InstallWorld.
type InstallResult struct {
	// Changes is the install-ordered changeset (every NewPkg is to be
	// installed; NewRepositoryTag is the tag get_tag assigned, see
	// Database.TagName).
	Changes []Change
	// World is the world as apk would write it (sorted, with tags).
	World []Dependency
	// Stderr is what apk prints on stderr (warnings and errors), one line
	// per element without the trailing newline; Stdout likewise.
	Stderr []string
	Stdout []string
	// OK is apk's exit status 0.
	OK bool
}

func splitLines(b []byte) []string {
	s := strings.TrimSuffix(string(b), "\n")
	if s == "" {
		return nil
	}
	return strings.Split(s, "\n")
}

// InstallWorld is `apk add --initdb --no-cache WORLD...` into an empty
// root over the repositories loaded into db (after FinishOpen): every
// world entry is parsed as apk add parses its arguments, the world's tags
// are checked (apk_db_check_world), and the solver's changeset is
// returned, or apk's exact error output in Stderr.
func (db *Database) InstallWorld(world []string) InstallResult {
	var stdout, stderr bytes.Buffer
	out := NewOut(&stdout, &stderr)
	deps := append([]Dependency(nil), db.World...)
	res := InstallResult{}
	for _, arg := range world {
		dep, ok := db.ParseDep(arg, true)
		if !ok {
			out.Err("'%s' is not a valid world dependency, format is name(@tag)([<>~=]version)", arg)
			res.Stderr = splitLines(stderr.Bytes())
			return res
		}
		depsAdd(&deps, dep)
		SetNameFlags(dep.Name, 0, 0)
	}
	if db.CheckWorld(out, deps) != 0 {
		out.Err("Not committing changes due to missing repository tags.")
		res.Stderr = splitLines(stderr.Bytes())
		return res
	}
	var cs Changeset
	r := db.Solve(0, deps, &cs)
	if r != 0 {
		db.PrintErrors(out, &cs, deps)
		res.Stderr = splitLines(stderr.Bytes())
		return res
	}
	r = db.CommitChangeset(out, &cs, deps)
	res.Changes = cs.Changes
	for k := range res.Changes {
		p := res.Changes[k].NewPkg
		if p != nil && p.Lines == nil {
			p.Lines = p.IndexLines()
		}
	}
	res.World = deps
	res.Stdout = splitLines(stdout.Bytes())
	res.Stderr = splitLines(stderr.Bytes())
	res.OK = r == 0
	return res
}
