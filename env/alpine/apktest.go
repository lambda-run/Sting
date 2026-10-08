package alpine

// The `sting __apk-test` harness: one test of apk-tools v3.0.8
// test/solver.sh run as `apk --allow-untrusted --simulate --root-tmpfs=no
// [--no-cache] ARGS` in the root solver.sh prepares, with the applets add,
// del, fix and upgrade of src/app_add.c, app_del.c, app_fix.c and
// app_upgrade.c, and apk_db_open's loading order (src/database.c).

import (
	"bytes"
	"crypto/sha1"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"time"
)

// TestError is a harness error (exit status 2): `<file>:<line>: <reason>`
// or an unsupported option.
type TestError struct{ Msg string }

func (e *TestError) Error() string { return e.Msg }

type apkTestSpec struct {
	args      []string
	world     *string
	installed string
	cache     string
	repos     []struct{ tag, file string }
}

func parseApkTest(file string) (*apkTestSpec, error) {
	data, err := os.ReadFile(file)
	if err != nil {
		return nil, &TestError{fmt.Sprintf("%s:0: %s", file, sysErrorText(err))}
	}
	dir := filepath.Dir(file)
	abs, err := filepath.Abs(dir)
	if err == nil {
		dir = abs
	}
	spec := &apkTestSpec{}
	argText := ""
	runFound := false
	text := string(data)
	text = strings.TrimSuffix(text, "\n")
	for n, ln := range strings.Split(text, "\n") {
		lineNo := n + 1
		readable := func(rel string) (string, error) {
			p := filepath.Join(dir, rel)
			_, err := os.ReadFile(p)
			if err != nil {
				return "", &TestError{fmt.Sprintf("%s:%d: %s", file, lineNo, sysErrorText(err))}
			}
			return p, nil
		}
		switch {
		case strings.HasPrefix(ln, "@ARGS "):
			argText += " " + strings.SplitN(ln, " ", 2)[1]
			runFound = true
		case strings.HasPrefix(ln, "@WORLD "):
			w := strings.Join(strings.Fields(strings.SplitN(ln, " ", 2)[1]), "\n")
			if w != "" {
				w += "\n"
			}
			spec.world = &w
		case strings.HasPrefix(ln, "@INSTALLED "):
			p, err := readable(strings.SplitN(ln, " ", 2)[1])
			if err != nil {
				return nil, err
			}
			spec.installed = p
		case strings.HasPrefix(ln, "@REPO @"):
			rest := strings.SplitN(ln, " ", 2)[1]
			repo := rest
			i := strings.IndexByte(rest, ' ')
			if i >= 0 {
				repo = rest[i+1:]
			}
			tag := rest
			j := strings.LastIndexByte(rest, ' ')
			if j >= 0 {
				tag = rest[:j]
			}
			p, err := readable(repo)
			if err != nil {
				return nil, err
			}
			spec.repos = append(spec.repos, struct{ tag, file string }{tag, p})
		case strings.HasPrefix(ln, "@REPO "):
			p, err := readable(strings.SplitN(ln, " ", 2)[1])
			if err != nil {
				return nil, err
			}
			spec.repos = append(spec.repos, struct{ tag, file string }{"", p})
		case strings.HasPrefix(ln, "@CACHE "):
			p, err := readable(strings.SplitN(ln, " ", 2)[1])
			if err != nil {
				return nil, err
			}
			spec.cache = p
		case ln == "@EXPECT":
		case strings.HasPrefix(ln, "@"):
			return nil, &TestError{fmt.Sprintf("%s:%d: invalid spec: %s", file, lineNo, ln)}
		}
	}
	if !runFound {
		return nil, &TestError{fmt.Sprintf("%s:0: no @ARGS line", file)}
	}
	spec.args = strings.Fields(argText)
	return spec, nil
}

func sysErrorText(err error) string {
	var pe *os.PathError
	if errors.As(err, &pe) {
		return pe.Err.Error()
	}
	return err.Error()
}

// apkOptions is the part of struct apk_ctx and the applet contexts the
// harness supports.
type apkOptions struct {
	applet           string
	args             []string
	verbosity        int
	noCache          bool
	noNetwork        bool
	rootTmpfs        bool
	forceBrokenWorld bool
	preupgradeDeps   []string

	// add
	virtpkg     string
	hasVirtpkg  bool
	solverFlags uint16
	// fix
	fixDepends bool
	// upgrade
	preupgradeOnly bool
	ignore         bool
	prune          bool
}

var apkApplets = map[string]bool{"add": true, "del": true, "fix": true, "upgrade": true}

func unsupported(arg string) error {
	return &TestError{"unsupported option " + arg}
}

func parseApkArgs(argv []string) (*apkOptions, error) {
	o := &apkOptions{verbosity: 1}
	// First pass: the applet is the first non-option that names one.
	for i := 0; i < len(argv); i++ {
		a := argv[i]
		if a == "--preupgrade-depends" || a == "-t" || a == "--virtual" {
			i++
			continue
		}
		if strings.HasPrefix(a, "-") && len(a) > 1 {
			continue
		}
		if apkApplets[a] {
			o.applet = a
			break
		}
	}
	if o.applet == "" {
		return nil, unsupported(strings.Join(argv, " "))
	}
	appletSeen := false
	for i := 0; i < len(argv); i++ {
		a := argv[i]
		next := func() (string, bool) {
			if i+1 >= len(argv) {
				return "", false
			}
			i++
			return argv[i], true
		}
		if !strings.HasPrefix(a, "-") || len(a) == 1 {
			if !appletSeen && a == o.applet {
				appletSeen = true
				continue
			}
			o.args = append(o.args, a)
			continue
		}
		if strings.HasPrefix(a, "--") {
			key, val, hasVal := strings.Cut(a[2:], "=")
			if hasVal && key != "root-tmpfs" {
				return nil, unsupported(a)
			}
			switch {
			case key == "allow-untrusted", key == "simulate":
			case key == "root-tmpfs":
				switch val {
				case "yes":
					o.rootTmpfs = true
				case "no":
					o.rootTmpfs = false
				default:
					return nil, unsupported(a)
				}
			case key == "no-cache":
				o.noCache = true
			case key == "no-network":
				o.noNetwork = true
			case key == "force-broken-world":
				o.forceBrokenWorld = true
			case key == "verbose":
				o.verbosity++
			case key == "preupgrade-depends":
				v, ok := next()
				if !ok {
					return nil, unsupported(a)
				}
				o.preupgradeDeps = append(o.preupgradeDeps, v)
			case o.applet == "add" && key == "latest", o.applet == "upgrade" && key == "latest":
				o.solverFlags |= SolverLatest
			case (o.applet == "add" || o.applet == "fix") && key == "upgrade":
				o.solverFlags |= SolverUpgrade
			case o.applet == "add" && key == "virtual":
				v, ok := next()
				if !ok {
					return nil, unsupported(a)
				}
				o.virtpkg, o.hasVirtpkg = v, true
			case o.applet == "fix" && key == "depends":
				o.fixDepends = true
			case o.applet == "upgrade" && key == "available":
				o.solverFlags |= SolverAvailable
			case o.applet == "upgrade" && key == "ignore":
				o.ignore = true
			case o.applet == "upgrade" && (key == "preupgrade-only" || key == "self-upgrade-only"):
				o.preupgradeOnly = true
			case o.applet == "upgrade" && key == "prune":
				o.prune = true
			default:
				return nil, unsupported(a)
			}
			continue
		}
		for j := 1; j < len(a); j++ {
			c := a[j]
			switch {
			case c == 'v':
				o.verbosity++
			case c == 't' && o.applet == "add":
				if j+1 < len(a) {
					o.virtpkg, o.hasVirtpkg = a[j+1:], true
				} else {
					v, ok := next()
					if !ok {
						return nil, unsupported(a)
					}
					o.virtpkg, o.hasVirtpkg = v, true
				}
				j = len(a)
			case c == 'a' && o.applet == "upgrade":
				o.solverFlags |= SolverAvailable
			case c == 'l' && (o.applet == "add" || o.applet == "upgrade"):
				o.solverFlags |= SolverLatest
			case c == 'u' && (o.applet == "add" || o.applet == "fix"):
				o.solverFlags |= SolverUpgrade
			case c == 'd' && o.applet == "fix":
				o.fixDepends = true
			default:
				return nil, unsupported(a)
			}
		}
	}
	return o, nil
}

// HostArch is apk's default architecture for this build.
func HostArch() string {
	switch runtime.GOARCH {
	case "amd64":
		return "x86_64"
	case "arm64":
		return "aarch64"
	}
	return runtime.GOARCH
}

// RunApkTest runs one solver.sh test file and returns the combined output
// and whether apk would exit 0. A *TestError is a harness error.
func RunApkTest(file string) ([]byte, bool, error) {
	spec, err := parseApkTest(file)
	if err != nil {
		return nil, false, err
	}
	argv := []string{"--allow-untrusted", "--simulate", "--root-tmpfs=no"}
	if spec.cache == "" {
		argv = append(argv, "--no-cache")
	}
	argv = append(argv, spec.args...)
	o, err := parseApkArgs(argv)
	if err != nil {
		return nil, false, err
	}
	var buf bytes.Buffer
	out := NewOut(&buf, &buf)
	out.Verbosity = o.verbosity
	r := runApk(spec, o, out)
	return buf.Bytes(), r == 0, nil
}

func readText(p string) string {
	if p == "" {
		return ""
	}
	b, err := os.ReadFile(p)
	if err != nil {
		return ""
	}
	return string(b)
}

// openApkDB is apk_db_open for the test root.
func openApkDB(spec *apkTestSpec, o *apkOptions, out *Out) (*Database, error) {
	db := NewDatabase(HostArch())
	db.permanent = !o.rootTmpfs
	db.forceBrokenWorld = o.forceBrokenWorld
	db.cacheActive = !o.noCache

	world := ""
	if spec.world != nil {
		world = *spec.world
	}
	var err error
	db.World, err = db.pullDeps(blobTrim(world), nil, true)
	if err == nil {
		err = db.fdbRead(readText(spec.installed), RepoDBInstalled, 0)
		if err == errTooOld {
			out.Err("This apk-tools is too old to handle installed packages")
			err = ErrV2DBFormat
		}
	}
	if err != nil {
		out.Err("Unable to read database: %s", err)
		return nil, err
	}
	if !db.permanent && db.cacheActive && spec.cache != "" {
		db.fdbRead(readText(spec.cache), RepoCacheInstalled, 0)
	}
	for _, rp := range spec.repos {
		i := db.AddRepository("test:/"+rp.file+".tar.gz", rp.tag, true)
		if i < 0 {
			continue
		}
		e := db.fdbRead(readText(rp.file), i, 0)
		if e != nil {
			out.Warn("fetching %s: %s", db.repos[i].URL, e)
			continue
		}
		db.openRepository(i, !o.noNetwork)
	}
	for _, w := range db.FinishOpen() {
		out.Warn("%s", w)
	}
	return db, nil
}

func runApk(spec *apkTestSpec, o *apkOptions, out *Out) int {
	db, err := openApkDB(spec, o, out)
	if err != nil {
		out.Err("Failed to open apk database: %s", err)
		return 1
	}
	switch o.applet {
	case "add":
		return addMain(db, o, out)
	case "del":
		return delMain(db, o, out)
	case "fix":
		return fixMain(db, o, out)
	}
	return upgradeMain(db, o, out)
}

// depsAdd is apk_deps_add.
func depsAdd(deps *[]Dependency, dep Dependency) {
	for i := range *deps {
		if (*deps)[i].Name == dep.Name {
			(*deps)[i] = dep
			return
		}
	}
	*deps = append(*deps, dep)
}

// depsDel is apk_deps_del.
func depsDel(deps *[]Dependency, name *Name) {
	d := *deps
	for i := range d {
		if d[i].Name != name {
			continue
		}
		n := len(d) - 1
		d[i] = d[n]
		*deps = d[:n]
		return
	}
}

func (db *Database) nonRepositoryCheck(out *Out) bool {
	if db.cacheActive || db.permanent {
		return false
	}
	out.Err("You tried to add a non-repository package to system, " +
		"but it would be lost on next reboot. Enable package caching " +
		"(apk cache --help) or use --force-non-repository " +
		"if you know what you are doing.")
	return true
}

func addMain(db *Database, o *apkOptions, out *Out) int {
	world := append([]Dependency(nil), db.World...)
	var virtpkg pkgTmpl
	var virtdep Dependency
	if o.hasVirtpkg {
		dep, _, ok := db.pullDep(o.virtpkg, true)
		bad := !ok || dep.Conflict() || dep.Broken
		if !bad {
			if !strings.HasPrefix(dep.Name.Name, ".") && db.nonRepositoryCheck(out) {
				return -1
			}
			switch dep.Op {
			case DepMaskAny:
				if dep.Version != "" {
					bad = true
					break
				}
				dep.Op = VersionEqual
				dep.Version = time.Now().UTC().Format("20060102.150405")
			case VersionEqual:
				bad = dep.Version == ""
			default:
				bad = true
			}
		}
		if bad {
			out.Err("%s: bad package specifier", o.virtpkg)
			return -1
		}
		virtdep = dep
		virtpkg.reset(0)
		virtpkg.pkg.Name = dep.Name
		virtpkg.pkg.Version = dep.Version
		virtpkg.pkg.Description = "virtual meta package"
		virtpkg.pkg.Arch = "noarch"
		virtpkg.pkg.Cached = true
		virtpkg.hasName, virtpkg.hasVersion = true, true
		h := sha1.Sum([]byte(fmt.Sprintf("%d\x00%s\x00%s", os.Getpid(), dep.Name.Name, dep.Version)))
		virtpkg.pkg.ID = Digest{Alg: digestSHA1, Data: h[:]}
		if len(o.args) == 0 {
			out.Warn("creating empty virtual package")
		}
	}
	for _, arg := range o.args {
		dep, ok := db.ParseDep(arg, !o.hasVirtpkg)
		if !ok {
			kind, format := "world", "name(@tag)([<>~=]version)"
			if o.hasVirtpkg {
				kind, format = "package", "name([<>~=]version)"
			}
			out.Err("'%s' is not a valid %s dependency, format is %s", arg, kind, format)
			return -1
		}
		if o.hasVirtpkg {
			depsAdd(&virtpkg.pkg.Depends, dep)
		} else {
			depsAdd(&world, dep)
			SetNameFlags(dep.Name, o.solverFlags, o.solverFlags)
		}
	}
	if o.hasVirtpkg {
		db.pkgAdd(&virtpkg)
		depsAdd(&world, virtdep)
		SetNameFlags(virtdep.Name, o.solverFlags, o.solverFlags)
	}
	return db.Commit(out, 0, world)
}

const (
	nameWasWorldConflict  = 1
	nameIsWorldDependency = 2
)

type notDeletedCtx struct {
	out     *Out
	ind     indent
	name    *Name
	matches uint32
	header  bool
	verbose bool
}

func (db *Database) printNotDeletedPkg(ctx *notDeletedCtx, pkg0 *Package) {
	if !ctx.header {
		ctx.out.Msg("World updated, but the following packages are not removed due to:")
		ctx.header = true
	}
	if ctx.ind.indent == 0 {
		ctx.ind.group(0, "  "+ctx.name.Name+":")
	}
	if pkg0.Name.stateInt&nameIsWorldDependency != 0 {
		ctx.ind.item(pkg0.Name.Name)
	}
	for k := range pkg0.Provides {
		d := &pkg0.Provides[k]
		if d.Name.stateInt&nameIsWorldDependency == 0 {
			continue
		}
		ctx.ind.item(d.Name.Name)
	}
	db.foreachReverseDependency(pkg0, ctx.matches, func(p *Package, _ *Dependency, _ *Package) {
		db.printNotDeletedPkg(ctx, p)
	})
	for k := range pkg0.InstallIf {
		d := &pkg0.InstallIf[k]
		for _, p := range d.Name.providers {
			if !p.pkg.marked {
				continue
			}
			if pkgMatchGenid(p.pkg, ctx.matches) {
				continue
			}
			if !ctx.verbose && p.pkg.Name.stateInt&nameIsWorldDependency == 0 {
				continue
			}
			db.printNotDeletedPkg(ctx, p.pkg)
		}
	}
}

func delMain(db *Database, o *apkOptions, out *Out) int {
	origWorld := append([]Dependency(nil), db.World...)
	world := append([]Dependency(nil), db.World...)
	errors := 0
	for _, arg := range o.args {
		name := db.queryName(arg)
		if name == nil {
			out.Err("No such package: %s", arg)
			errors++
			continue
		}
		pkg := pkgGetInstalled(name)
		if pkg != nil {
			depsDel(&world, pkg.Name)
			SetNameFlags(pkg.Name, SolverRemove, 0)
		} else {
			depsDel(&world, name)
		}
	}
	if errors != 0 {
		return errors
	}
	var cs Changeset
	r := db.Solve(0, world, &cs)
	if r != 0 {
		db.PrintErrors(out, &cs, world)
		return r
	}
	if out.Verbosity >= 1 {
		ctx := &notDeletedCtx{out: out, verbose: out.Verbosity >= 2}
		for i := range origWorld {
			if origWorld[i].Op&VersionConflict != 0 {
				origWorld[i].Name.stateInt |= nameWasWorldConflict
			}
		}
		for i := range world {
			if world[i].Op&VersionConflict == 0 {
				world[i].Name.stateInt |= nameIsWorldDependency
			}
		}
		for k := range cs.Changes {
			if cs.Changes[k].NewPkg != nil {
				cs.Changes[k].NewPkg.marked = true
			}
		}
		for _, name := range db.sortedMatchingNames(o.args) {
			if name.stateInt&nameWasWorldConflict != 0 {
				continue
			}
			ctx.name = name
			ctx.matches = db.foreachGenid() | foreachMarked | depSatisfies
			ctx.ind = indent{out: out}
			for _, p := range name.providers {
				if p.pkg.marked {
					db.printNotDeletedPkg(ctx, p.pkg)
				}
			}
			ctx.ind.end()
		}
		if ctx.header {
			out.Stdout.Write([]byte("\n"))
		}
	}
	return db.CommitChangeset(out, &cs, world)
}

// sortedMatchingNames is apk_db_foreach_sorted_name for literal names (the
// missing ones are skipped, as their callback ignores them).
func (db *Database) sortedMatchingNames(args []string) []*Name {
	var res []*Name
	for _, a := range args {
		n := db.queryName(a)
		if n != nil {
			res = append(res, n)
		}
	}
	sortNames(res)
	return res
}

func sortNames(names []*Name) {
	for i := 1; i < len(names); i++ {
		for j := i; j > 0 && nameCmpDisplay(names[j], names[j-1]) < 0; j-- {
			names[j], names[j-1] = names[j-1], names[j]
		}
	}
}

func fixMain(db *Database, o *apkOptions, out *Out) int {
	flags := o.solverFlags
	if flags == 0 {
		flags = SolverReinstall
	}
	mark := func(name *Name) {
		inh := uint16(0)
		if o.fixDepends {
			inh = flags
		}
		SetNameFlags(name, flags, inh)
	}
	errors := 0
	if len(o.args) == 0 {
		for _, ipkg := range db.installed {
			if ipkg.BrokenFiles || ipkg.BrokenScript {
				mark(ipkg.Pkg.Name)
			}
		}
	} else {
		for _, arg := range o.args {
			name := db.queryName(arg)
			if name == nil {
				out.Err("Package '%s' not found", arg)
				errors++
				continue
			}
			mark(name)
		}
	}
	if errors != 0 {
		return errors
	}
	return db.Commit(out, 0, db.World)
}

// fileOwner is get_owner of src/query.c.
func (db *Database) fileOwner(path string) *Package {
	path = strings.TrimPrefix(path, "/")
	path = strings.TrimRight(path, "/")
	ip := db.dirOwners[path]
	if ip == nil {
		ip = db.files[path]
	}
	if ip != nil {
		return ip.Pkg
	}
	return nil
}

func (db *Database) doPreupgrade(o *apkOptions, out *Out, solverFlags uint16) int {
	var deps []Dependency
	owner := db.fileOwner("/proc/self/exe")
	if owner == nil {
		target, err := os.Readlink("/proc/self/exe")
		if err == nil && strings.HasPrefix(target, "/") {
			owner = db.fileOwner(target)
		}
	}
	if owner != nil {
		depsAdd(&deps, Dependency{Name: owner.Name, Op: DepMaskAny})
	}
	for _, s := range o.preupgradeDeps {
		warn := false
		b := s
		for len(b) > 0 {
			dep, rest, ok := db.pullDep(b, false)
			b = rest
			if ok && dep.Name != nil {
				depsAdd(&deps, dep)
			} else {
				warn = true
			}
		}
		if warn {
			out.Warn("Ignored invalid preupgrade dependencies from: %s", s)
		}
	}
	r := 0
	for i := range deps {
		dep := &deps[i]
		name := dep.Name
		pkg := pkgGetInstalled(name)
		if !DepIsMaterialized(dep, pkg) || pkg == nil {
			continue
		}
		for _, p0 := range name.providers {
			if p0.pkg.Repos == 0 {
				continue
			}
			if !VersionMatch(p0.pkg.Version, VersionGreater, pkg.Version) {
				continue
			}
			SetNameFlags(name, solverFlags, 0)
			r = 1
			break
		}
	}
	if r == 0 {
		return 0
	}
	db.performingPreupgrade = true
	defer func() { db.performingPreupgrade = false }()
	var cs Changeset
	if db.Solve(0, db.World, &cs) != 0 {
		out.Warn("Failed to perform initial preupgrade, continuing with a full upgrade.")
		return 0
	}
	if cs.NumTotalChanges == 0 {
		return 0
	}
	if !o.preupgradeOnly {
		out.Warn("This simulation might not reliable as a preupgrade is available.")
		return 0
	}
	db.performingPreupgrade = false
	out.Msg("Preupgrading:")
	return db.CommitChangeset(out, &cs, db.World)
}

func upgradeMain(db *Database, o *apkOptions, out *Out) int {
	if db.CheckWorld(out, db.World) != 0 {
		out.Err("Not continuing with upgrade due to missing repository tags.")
		return -1
	}
	solverFlags := SolverUpgrade | o.solverFlags
	// --root is always set by solver.sh: the preupgrade runs only with
	// --preupgrade-only (app_upgrade.c:220).
	if o.preupgradeOnly && len(o.args) == 0 {
		r := db.doPreupgrade(o, out, uint16(solverFlags))
		if r != 0 {
			return r
		}
	}
	if o.preupgradeOnly {
		return 0
	}
	world := db.World
	if o.prune || solverFlags&SolverAvailable != 0 {
		world = append([]Dependency(nil), db.World...)
		if solverFlags&SolverAvailable != 0 {
			for i := range world {
				if world[i].Op == DepMaskChecksum {
					world[i].Op = DepMaskAny
					world[i].Version = ""
				}
			}
		}
		if o.prune {
			j := 0
			for i := range world {
				for _, p := range world[i].Name.providers {
					if db.pkgAvailable(p.pkg) {
						world[j] = world[i]
						j++
						break
					}
				}
			}
			world = world[:j]
		}
	}
	if len(o.args) > 0 {
		if !o.ignore {
			solverFlags &^= SolverUpgrade
		}
		errors := 0
		for _, arg := range o.args {
			name := db.queryName(arg)
			if name == nil {
				out.Err("Package '%s' not found", arg)
				errors++
				continue
			}
			f := uint16(SolverUpgrade)
			if o.ignore {
				f = SolverInstalled
			}
			SetNameFlags(name, f, 0)
		}
		if errors != 0 {
			return errors
		}
	}
	return db.Commit(out, uint16(solverFlags), world)
}
