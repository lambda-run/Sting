package alpine

import (
	"bytes"
	"encoding/base64"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"os"
	"path"
	"path/filepath"
	"slices"
	"strconv"
	"strings"
	"syscall"
	"time"

	"github.com/lambda-run/Sting/env/store"
	"github.com/lambda-run/Sting/sandbox"
)

// Replaces results (AT/src/apk_package.h).
const (
	replacesNo = iota
	replacesYes
	replacesConflict
)

// scriptTimeout is the limit of one package script or trigger.
const scriptTimeout = 300 * time.Second

// scriptPATH is the environment PATH of package scripts.
const scriptPATH = "PATH=/usr/sbin:/usr/bin:/sbin:/bin"

type scriptObj struct {
	sum  [32]byte
	size int64
}

// instPkg is one package of the changeset being installed.
type instPkg struct {
	pkg      *Package
	rec      *Package // parsed from the manifest's index lines
	man      *store.Manifest
	id       string
	tag      string // tag without '@' the solver assigned, or ""
	label    string
	replaces []Dependency
	replPrio int
	triggers []string
	scripts  map[string]scriptObj
	diris    []*diri
	dirIndex map[string]*diri
	broken   bool // a script failed (f:s)
	unpacked bool // I: is non-zero
	entries  map[string]store.Entry
	won      []string // paths this package set in the union
	// Owners of the first tar line, resolved before the pre-install (apk
	// resolves each header as it parses it and runs the pre-install at
	// the first data entry).
	firstUID, firstGID int
	haveFirst          bool
}

// diri is apk's directory instance: a package's view of one directory.
type diri struct {
	name     string
	uid, gid int
	mode     uint32
	acl      bool // a dir entry gave the ownership and mode
	files    []*dbFile
	pkg      *instPkg
}

type dbFile struct {
	name     string
	uid, gid int
	mode     uint32
	sha1     string
	audited  bool
}

type fileRef struct {
	f *dbFile
	p *instPkg
}

// installer installs a changeset into a union tree (spec/env.md 3.6-3.8).
type installer struct {
	st      *store.Store
	tier    store.Tier
	db      *Database
	arch    string
	pkgs    []*instPkg
	union   *store.Tree
	files   map[string]fileRef
	dirOwn  map[string]*diri
	dirSeen map[string]bool
	created []string // apk_db_dir_get creation order
	warn    io.Writer

	// apk's id cache (AT/src/io.c apk_id_cache).
	idValid bool
	users   map[string]int
	groups  map[string]int

	// Scripts.
	build    *sandbox.Build
	upper    string
	work     string
	farms    []string
	pending  []*instPkg
	log      *os.File
	logPath  string
	nScripts int
	nTrig    int
	nFailed  int
	tmpDirs  []string
}

func newInstallPkg(db *Database, p *Package, man *store.Manifest, id string, tag string) (*instPkg, error) {
	ip := &instPkg{pkg: p, man: man, id: id, tag: tag, label: p.String(), scripts: map[string]scriptObj{}, dirIndex: map[string]*diri{}, entries: map[string]store.Entry{}, unpacked: p.InstalledSize != 0}
	ip.rec = ParseRecord(man.Get("index"))
	if ip.rec == nil {
		ip.rec = p
	}
	for _, m := range man.Meta {
		if !ip.unpacked {
			// apk never reads the control member of a package with
			// I:0: no replaces, triggers or scripts are recorded.
			break
		}
		switch m.Key {
		case "pkginfo":
			k, v, _ := strings.Cut(m.Fields[0], " = ")
			switch k {
			case "replaces":
				deps, err := db.ParseDeps(v)
				if err == nil {
					ip.replaces = append(ip.replaces, deps...)
				}
			case "replaces_priority":
				n, _ := pullUint10(v)
				ip.replPrio = n
			case "triggers":
				ip.triggers = splitWords(v)
			}
		case "script":
			var o scriptObj
			b, err := hex.DecodeString(m.Fields[1])
			if err != nil || len(b) != 32 {
				return nil, fmt.Errorf("%s: corrupt manifest", ip.label)
			}
			copy(o.sum[:], b)
			o.size, _ = strconv.ParseInt(m.Fields[2], 10, 64)
			ip.scripts[m.Fields[0]] = o
		}
	}
	for _, e := range man.Entries {
		ip.entries[e.Path] = e
	}
	return ip, nil
}

// splitWords is apk_blob_foreach_word: tokens separated by spaces.
func splitWords(s string) []string {
	var out []string
	for _, w := range strings.Split(s, " ") {
		if w != "" {
			out = append(out, w)
		}
	}
	return out
}

func pullUint10(s string) (int, string) {
	n, i := 0, 0
	for i < len(s) && s[i] >= '0' && s[i] <= '9' {
		n = n*10 + int(s[i]-'0')
		i++
	}
	return n, s[i:]
}

// replacesDir is apk_pkg_replaces_dir for a fresh install.
func replacesDir(a, b *instPkg) int {
	if a == nil {
		return replacesNo
	}
	if b == nil {
		return replacesYes
	}
	if a.pkg.Name == b.pkg.Name {
		return replacesYes
	}
	if a.replPrio > b.replPrio {
		return replacesNo
	}
	if a.replPrio < b.replPrio {
		return replacesYes
	}
	if a.pkg.Origin != "" && a.pkg.Origin == b.pkg.Origin {
		if a.pkg.Origin == a.pkg.Name.Name {
			return replacesNo
		}
		if b.pkg.Origin == b.pkg.Name.Name {
			return replacesYes
		}
	}
	if a.pkg.Name.Name <= b.pkg.Name.Name {
		return replacesNo
	}
	return replacesYes
}

// replacesFile is apk_pkg_replaces_file for a fresh install.
func replacesFile(a, b *instPkg) int {
	if a.pkg.Name == b.pkg.Name {
		return replacesYes
	}
	aPrio, bPrio := -1, -1
	for i := range a.replaces {
		if DepIsMaterialized(&a.replaces[i], b.pkg) {
			aPrio = a.replPrio
			break
		}
	}
	for i := range b.replaces {
		if DepIsMaterialized(&b.replaces[i], a.pkg) {
			bPrio = b.replPrio
			break
		}
	}
	if aPrio > bPrio {
		return replacesNo
	}
	if bPrio >= 0 {
		return replacesYes
	}
	if a.pkg.Origin != "" && a.pkg.Origin == b.pkg.Origin {
		return replacesYes
	}
	return replacesConflict
}

// dirGet is apk_db_dir_get's creation of db->installed.dirs entries.
func (in *installer) dirGet(name string) {
	if in.dirSeen[name] {
		return
	}
	in.dirSeen[name] = true
	in.created = append(in.created, name)
	if name != "" {
		in.dirGet(parentDir(name))
	}
}

func parentDir(p string) string {
	i := strings.LastIndexByte(p, '/')
	if i < 0 {
		return ""
	}
	return p[:i]
}

func (in *installer) diriGet(p *instPkg, name string) *diri {
	d := p.dirIndex[name]
	if d != nil {
		return d
	}
	in.dirGet(name)
	d = &diri{name: name, pkg: p, mode: 0755}
	p.dirIndex[name] = d
	p.diris = append(p.diris, d)
	return d
}

// ensureAncestors creates missing ancestors of path in the union as d 0755.
func (in *installer) ensureAncestors(p string) {
	var missing []string
	for d := parentDir(p); d != ""; d = parentDir(d) {
		e, ok := in.union.Get(d)
		if ok && e.Type == store.TypeDir {
			break
		}
		missing = append(missing, d)
	}
	for i := len(missing) - 1; i >= 0; i-- {
		in.union.Set(store.Entry{Type: store.TypeDir, Mode: 0755, Path: missing[i]})
	}
}

// unpack applies package p's data entries to the union (apk_db_install_file
// and apk_db_migrate_files for a fresh root).
func (in *installer) unpack(p *instPkg) error {
	if !p.unpacked {
		return nil
	}
	first := true
	for _, m := range p.man.Meta {
		if m.Key != "tar" {
			continue
		}
		t, name := m.Fields[0], m.Fields[6]
		var uid, gid int
		if first && p.haveFirst {
			uid, gid = p.firstUID, p.firstGID
		} else {
			uid, gid = in.resolveIDs(m.Fields[1], m.Fields[2], m.Fields[3], m.Fields[4])
		}
		first = false
		sha := m.Fields[5]
		e := p.entries[name]
		if t == "d" {
			d := in.diriGet(p, name)
			d.uid, d.gid, d.mode, d.acl = uid, gid, e.Mode, true
			own := in.dirOwn[name]
			if own == nil || replacesDir(own.pkg, p) == replacesYes {
				in.dirOwn[name] = d
				in.ensureAncestors(name)
				in.union.Set(store.Entry{Type: store.TypeDir, Mode: e.Mode, Path: name})
				p.won = append(p.won, name)
			}
			continue
		}
		bdir := parentDir(name)
		d := in.diriGet(p, bdir)
		old, ok := in.files[name]
		if ok && old.p == p {
			// The package ships the path again: apk reuses its file
			// entry, the last occurrence counts.
			old.f.uid, old.f.gid, old.f.mode, old.f.sha1 = uid, gid, e.Mode, sha
			if e.Type == store.TypeSymlink {
				old.f.mode = 0777
			}
			in.ensureAncestors(name)
			in.union.Set(e)
			continue
		}
		if ok {
			switch replacesFile(old.p, p) {
			case replacesConflict:
				return fmt.Errorf("%s: trying to overwrite %s owned by %s.", p.label, name, old.p.label)
			case replacesNo:
				continue
			}
			old.f.audited = true
		}
		f := &dbFile{name: name[len(bdir)+boolInt(bdir != ""):], uid: uid, gid: gid, mode: e.Mode, sha1: sha}
		if e.Type == store.TypeSymlink {
			f.mode = 0777
		}
		d.files = append(d.files, f)
		in.files[name] = fileRef{f, p}
		in.ensureAncestors(name)
		in.union.Set(e)
		p.won = append(p.won, name)
	}
	return nil
}

func boolInt(b bool) int {
	if b {
		return 1
	}
	return 0
}

// protected reports whether files in dir are under a protected path
// (the defaults +etc, @etc/init.d, !etc/apk; a fresh root has no
// etc/apk/protected_paths.d when the database is opened).
func protected(dir string) bool {
	return dir == "etc" || strings.HasPrefix(dir, "etc/")
}

// objectFile opens the object of e from whichever tier holds it.
func (in *installer) objectFile(sum [32]byte, mode uint32) (*os.File, error) {
	t, ok := in.st.HasObject(sum, mode)
	if !ok {
		return nil, fmt.Errorf("object %s is missing", store.ObjectName(sum, mode))
	}
	return os.Open(in.st.ObjectPath(t, sum, mode))
}

// ensureObject makes the object present in the installer's tier.
func (in *installer) ensureObject(sum [32]byte, mode uint32) error {
	t, ok := in.st.HasObject(sum, mode)
	if ok && t == in.tier {
		return nil
	}
	if ok {
		_, err := os.Stat(in.st.ObjectPath(in.tier, sum, mode))
		if err == nil {
			return nil
		}
	}
	f, err := in.objectFile(sum, mode)
	if err != nil {
		return err
	}
	defer f.Close()
	_, err = in.st.PutObject(in.tier, f, mode)
	return err
}

// --- scripts (spec/env.md section 3.6) ---

func (in *installer) startScripts() error {
	in.upper = in.st.TempPath(in.tier, "upper")
	in.work = in.st.TempPath(in.tier, "work")
	for _, d := range []string{in.upper, in.work} {
		err := os.Mkdir(d, 0755)
		if err != nil {
			return err
		}
		in.tmpDirs = append(in.tmpDirs, d)
	}
	in.logPath = in.st.TempPath(store.Disk, "log")
	f, err := os.OpenFile(in.logPath, os.O_WRONLY|os.O_CREATE|os.O_EXCL|os.O_APPEND, 0600)
	if err != nil {
		return err
	}
	in.log = f
	b, err := sandbox.NewBuild(in.upper, in.work)
	if err != nil {
		return err
	}
	in.build = b
	return nil
}

// flushFarm turns the pending packages into one more lower farm.
func (in *installer) flushFarm() error {
	if len(in.pending) == 0 {
		return nil
	}
	t := store.NewTree()
	add := func(p string) {
		e, ok := in.union.Get(p)
		if !ok {
			return
		}
		var anc []string
		for d := parentDir(p); d != ""; d = parentDir(d) {
			_, have := t.Get(d)
			if have {
				break
			}
			anc = append(anc, d)
		}
		for i := len(anc) - 1; i >= 0; i-- {
			de, _ := in.union.Get(anc[i])
			t.Set(de)
		}
		cur, have := t.Get(p)
		if have && cur.Type == store.TypeDir && e.Type == store.TypeDir {
			t.Set(e)
			return
		}
		t.Set(e)
	}
	for _, p := range in.pending {
		for _, w := range p.won {
			add(w)
		}
	}
	m := t.Manifest()
	for _, e := range m.Entries {
		if e.Type == store.TypeFile {
			err := in.ensureObject(e.Sum, e.Mode)
			if err != nil {
				return err
			}
		}
	}
	dir := in.st.TempPath(in.tier, "farm")
	err := os.Mkdir(dir, 0700)
	if err != nil {
		return err
	}
	in.tmpDirs = append(in.tmpDirs, dir)
	objfd, err := syscall.Open(filepath.Join(in.st.Root(in.tier), "objects"), syscall.O_RDONLY|syscall.O_DIRECTORY|syscall.O_CLOEXEC, 0)
	if err != nil {
		return err
	}
	err = store.Farm(m, objfd, dir)
	syscall.Close(objfd)
	if err != nil {
		return err
	}
	in.farms = append([]string{dir}, in.farms...)
	in.pending = nil
	return nil
}

// runScript runs one script with the overlay mounted with every farm.
func (in *installer) runScript(p *instPkg, typ string, args []string) error {
	o := p.scripts[typ]
	f, err := in.objectFile(o.sum, 0755)
	if err != nil {
		return err
	}
	script, err := io.ReadAll(f)
	f.Close()
	if err != nil {
		return err
	}
	err = in.flushFarm()
	if err != nil {
		return err
	}
	err = in.build.SetLowers(in.farms)
	if err != nil {
		return err
	}
	name := p.label + "." + typ
	fmt.Fprintf(in.log, "* %s\n", name)
	argv := append([]string{"lib/apk/exec/" + name}, args...)
	env := []string{scriptPATH, "APK_SCRIPT=" + typ, "APK_PACKAGE=" + p.pkg.Name.Name}
	res, err := in.build.Run(script, argv, env, in.log, scriptTimeout)
	uerr := in.build.Unmount()
	if err != nil {
		return err
	}
	if uerr != nil {
		return uerr
	}
	if typ == "trigger" {
		in.nTrig++
	} else {
		in.nScripts++
	}
	var why string
	switch {
	case res.TimedOut:
		why = "timed out after 300 s"
	case res.Signal != 0:
		why = "killed by signal " + strconv.Itoa(res.Signal)
	case res.Exit != 0:
		why = "exit status " + strconv.Itoa(res.Exit)
	}
	if why != "" {
		p.broken = true
		in.nFailed++
		fmt.Fprintf(in.warn, "sting: env: %s: %s\n", name, why)
		return nil
	}
	// The script may have changed etc/passwd or etc/group.
	in.idValid = false
	return nil
}

// upperPath is path inside the upper directory.
func (in *installer) upperPath(p string) string { return filepath.Join(in.upper, p) }

// Marker xattrs a pulled guest-build upper carries on a host that cannot
// recreate overlayfs's special entries: a whiteout is a zero-size file
// with user.overlay.whiteout, another device node one with
// user.sting.devnode="c|b:major:minor". They mirror the constants of
// package sandbox's guestbuild.go.
const (
	whiteoutXattrName = "user.overlay.whiteout"
	devnodeXattrName  = "user.sting.devnode"
)

// isWhiteout reports whether fi at path is an overlayfs whiteout: a 0/0
// character device on Linux, or on a host that cannot mknod (the guest
// build's pulled upper on Darwin) a plain file carrying the
// user.overlay.whiteout marker.
func isWhiteout(path string, fi os.FileInfo) bool {
	st, ok := fi.Sys().(*syscall.Stat_t)
	if ok && fi.Mode()&os.ModeCharDevice != 0 && st.Rdev == 0 {
		return true
	}
	return fi.Mode().IsRegular() && whiteoutXattr(path)
}

// protectUpper applies the protected-path rule for p's files to the
// upper while it is unmounted.
func (in *installer) protectUpper(p *instPkg) error {
	for _, w := range p.won {
		e, _ := in.union.Get(w)
		if e.Type == store.TypeDir {
			continue
		}
		up := in.upperPath(w)
		fi, err := os.Lstat(up)
		if err != nil {
			continue
		}
		if fi.IsDir() {
			continue
		}
		if isWhiteout(up, fi) || !protected(parentDir(w)) {
			err = os.Remove(up)
			if err != nil {
				return err
			}
			continue
		}
		same, err := in.sameAsEntry(up, fi, e)
		if err != nil {
			return err
		}
		if same {
			continue
		}
		err = in.writeEntry(up+".apk-new", e)
		if err != nil {
			return err
		}
	}
	return nil
}

func (in *installer) sameAsEntry(up string, fi os.FileInfo, e store.Entry) (bool, error) {
	switch e.Type {
	case store.TypeSymlink:
		if fi.Mode()&os.ModeSymlink == 0 {
			return false, nil
		}
		t, err := os.Readlink(up)
		return err == nil && t == e.Target, err
	case store.TypeFile:
		if !fi.Mode().IsRegular() || fi.Size() != e.Size {
			return false, nil
		}
		a, err := os.ReadFile(up)
		if err != nil {
			return false, err
		}
		f, err := in.objectFile(e.Sum, e.Mode)
		if err != nil {
			return false, err
		}
		b, err := io.ReadAll(f)
		f.Close()
		return bytes.Equal(a, b), err
	}
	return false, nil
}

// writeEntry creates a file or symlink with e's content at a host path.
func (in *installer) writeEntry(dst string, e store.Entry) error {
	os.Remove(dst)
	if e.Type == store.TypeSymlink {
		return os.Symlink(e.Target, dst)
	}
	f, err := in.objectFile(e.Sum, e.Mode)
	if err != nil {
		return err
	}
	defer f.Close()
	out, err := os.OpenFile(dst, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0600)
	if err != nil {
		return err
	}
	_, err = io.Copy(out, f)
	cerr := out.Close()
	if err == nil {
		err = cerr
	}
	if err == nil {
		err = os.Chmod(dst, fileMode(e.Mode))
	}
	return err
}

func fileMode(m uint32) os.FileMode {
	fm := os.FileMode(m & 0777)
	if m&04000 != 0 {
		fm |= os.ModeSetuid
	}
	if m&02000 != 0 {
		fm |= os.ModeSetgid
	}
	if m&01000 != 0 {
		fm |= os.ModeSticky
	}
	return fm
}

// install runs the whole changeset (3.6 with scripts, 3.8 without).
func (in *installer) install(scripts bool) error {
	if scripts {
		err := in.startScripts()
		if err != nil {
			return err
		}
	}
	for _, p := range in.pkgs {
		if p.unpacked {
			p.resolveFirst(in)
		}
		if scripts && p.unpacked {
			_, ok := p.scripts["pre-install"]
			if ok {
				err := in.runScript(p, "pre-install", []string{p.pkg.Version})
				if err != nil {
					return err
				}
			}
		}
		err := in.unpack(p)
		if err != nil {
			return err
		}
		if scripts {
			err = in.protectUpper(p)
			if err != nil {
				return err
			}
		}
		in.invalidateIDs(p)
		if !scripts {
			continue
		}
		in.pending = append(in.pending, p)
		_, ok := p.scripts["post-install"]
		if ok {
			err = in.runScript(p, "post-install", []string{p.pkg.Version})
			if err != nil {
				return err
			}
		}
	}
	if scripts {
		return in.runTriggers()
	}
	return nil
}

// runTriggers is apk_db_fire_triggers + run_triggers for a fresh install.
func (in *installer) runTriggers() error {
	modified := map[string]bool{}
	for _, p := range in.pkgs {
		if !p.unpacked {
			continue
		}
		for _, d := range p.diris {
			modified[d.name] = true
		}
	}
	pending := map[*instPkg][]string{}
	var withTrig []*instPkg
	for _, p := range in.pkgs {
		if len(p.triggers) > 0 {
			withTrig = append(withTrig, p)
		}
	}
	for _, d := range dirHashOrder(in.created) {
		rooted := "/" + d
		for _, p := range withTrig {
			for _, t := range p.triggers {
				onlyChanged := strings.HasPrefix(t, "+")
				if onlyChanged {
					t = t[1:]
				}
				if !strings.HasPrefix(t, "/") || !fnmatch(t, rooted) {
					continue
				}
				if pending[p] == nil {
					pending[p] = []string{}
				}
				if !onlyChanged || modified[d] {
					pending[p] = append(pending[p], rooted)
				}
				break
			}
		}
	}
	for _, p := range in.pkgs {
		args, ok := pending[p]
		if !ok {
			continue
		}
		_, has := p.scripts["trigger"]
		if !has {
			continue
		}
		err := in.runScript(p, "trigger", args)
		if err != nil {
			return err
		}
	}
	return nil
}

// close releases the build sandbox and staging directories.
func (in *installer) close() {
	if in.build != nil {
		in.build.Close()
		in.build = nil
	}
	if in.log != nil {
		in.log.Close()
		in.log = nil
	}
	for _, d := range in.tmpDirs {
		removeAll(d)
	}
	in.tmpDirs = nil
}

// removeAll removes a tree whose directories may lack write permission.
func removeAll(p string) {
	filepath.Walk(p, func(q string, fi os.FileInfo, err error) error {
		if err == nil && fi.IsDir() {
			os.Chmod(q, 0700)
		}
		return nil
	})
	os.RemoveAll(p)
}

// discarded reports whether an upper path is dropped from the layer.
func discarded(p string) bool {
	for _, d := range []string{"dev/", "proc/", "sys/", "tmp/", "var/tmp/", "run/", "lib/apk/exec/"} {
		if strings.HasPrefix(p, d) {
			return true
		}
	}
	return false
}

// layerEntries walks the upper after the triggers and returns its entries
// relative to the union (2.5): added or changed d/f/l, w for removed
// paths, o for opaque directories.
func (in *installer) layerEntries() (map[string]store.Entry, error) {
	out := map[string]store.Entry{}
	if in.upper == "" {
		return out, nil
	}
	// Below an o directory every entry is listed (2.5): opq makes the
	// walk treat the union as empty there.
	var walk func(rel string, opq bool) error
	walk = func(rel string, opq bool) error {
		dir := in.upperPath(rel)
		os.Chmod(dir, 0700)
		ents, err := os.ReadDir(dir)
		if err != nil {
			return err
		}
		for _, de := range ents {
			p := de.Name()
			if rel != "" {
				p = rel + "/" + p
			}
			if discarded(p) {
				continue
			}
			full := in.upperPath(p)
			fi, err := os.Lstat(full)
			if err != nil {
				return err
			}
			mode := uint32(fi.Mode().Perm())
			if fi.Mode()&os.ModeSetuid != 0 {
				mode |= 04000
			}
			if fi.Mode()&os.ModeSetgid != 0 {
				mode |= 02000
			}
			if fi.Mode()&os.ModeSticky != 0 {
				mode |= 01000
			}
			old, inUnion := in.union.Get(p)
			if opq {
				inUnion = false
			}
			switch {
			case isWhiteout(full, fi):
				if inUnion {
					out[p] = store.Entry{Type: store.TypeWhiteout, Path: p}
				}
			case fi.Mode().IsRegular() && devnodeXattr(full):
				// A device node pulled back as a marker file: the store
				// has no entry type for devices.
			case fi.IsDir():
				opaque := overlayOpaque(full)
				isO := opaque && inUnion && old.Type == store.TypeDir
				switch {
				case isO:
					out[p] = store.Entry{Type: store.TypeOpaque, Mode: mode, Path: p}
				case !inUnion || old.Type != store.TypeDir || old.Mode != mode:
					out[p] = store.Entry{Type: store.TypeDir, Mode: mode, Path: p}
				}
				err = walk(p, opq || isO)
				if err != nil {
					return err
				}
			case fi.Mode()&os.ModeSymlink != 0:
				t, err := os.Readlink(full)
				if err != nil {
					return err
				}
				if !inUnion || old.Type != store.TypeSymlink || old.Target != t {
					out[p] = store.Entry{Type: store.TypeSymlink, Mode: 0777, Path: p, Target: t}
				}
			case fi.Mode().IsRegular():
				os.Chmod(full, fileMode(mode)|0400)
				f, err := os.Open(full)
				if err != nil {
					return err
				}
				obj, err := in.st.PutObject(in.tier, f, mode)
				f.Close()
				if err != nil {
					return err
				}
				if !inUnion || old.Type != store.TypeFile || old.Mode != mode || old.Sum != obj.Sum {
					out[p] = store.Entry{Type: store.TypeFile, Mode: mode, Size: obj.Size, Sum: obj.Sum, Path: p}
				}
			}
		}
		return nil
	}
	return out, walk("", false)
}

// --- the installed database and Sting's files (spec/env.md 3.7) ---

// root is the union with the layer entries applied, for reading files.
type rootView struct {
	in    *installer
	layer map[string]store.Entry
}

func (r rootView) get(p string) (store.Entry, bool) {
	e, ok := r.layer[p]
	if ok {
		if e.Type == store.TypeWhiteout {
			return store.Entry{}, false
		}
		if e.Type == store.TypeOpaque {
			e.Type = store.TypeDir
		}
		return e, true
	}
	for d := parentDir(p); d != ""; d = parentDir(d) {
		pe, ok := r.layer[d]
		if ok && (pe.Type == store.TypeWhiteout || pe.Type == store.TypeOpaque || pe.Type != store.TypeDir) {
			return store.Entry{}, false
		}
	}
	return r.in.union.Get(p)
}

func (r rootView) read(p string) ([]byte, bool) {
	e, ok := r.get(p)
	if !ok || e.Type != store.TypeFile {
		return nil, false
	}
	f, err := r.in.objectFile(e.Sum, e.Mode)
	if err != nil {
		return nil, false
	}
	defer f.Close()
	b, err := io.ReadAll(f)
	return b, err == nil
}

// exists is test -e: the path resolves (symlinks followed) in the root.
func (r rootView) exists(p string) bool {
	_, ok := r.resolve(p, 0)
	return ok
}

func (r rootView) resolve(p string, depth int) (store.Entry, bool) {
	if depth > 40 {
		return store.Entry{}, false
	}
	parts := strings.Split(strings.Trim(p, "/"), "/")
	cur := ""
	for i, c := range parts {
		if c == "" || c == "." {
			continue
		}
		if c == ".." {
			cur = parentDir(cur)
			continue
		}
		next := c
		if cur != "" {
			next = cur + "/" + c
		}
		e, ok := r.get(next)
		if !ok {
			return store.Entry{}, false
		}
		if e.Type == store.TypeSymlink {
			t := e.Target
			if !strings.HasPrefix(t, "/") {
				t = path.Join("/"+cur, t)
			}
			rest := strings.Join(parts[i+1:], "/")
			return r.resolve(t+"/"+rest, depth+1)
		}
		cur = next
	}
	if cur == "" {
		return store.Entry{Type: store.TypeDir}, true
	}
	return r.get(cur)
}

// idMap parses etc/passwd or etc/group: name to id.
func idMap(b []byte) map[string]int {
	m := map[string]int{}
	for _, l := range strings.Split(string(b), "\n") {
		f := strings.Split(l, ":")
		if len(f) < 3 {
			continue
		}
		n, err := strconv.Atoi(f[2])
		if err != nil {
			continue
		}
		_, dup := m[f[0]]
		if !dup {
			m[f[0]] = n
		}
	}
	return m
}

func q1(sha1hex string) (string, bool) {
	b, err := hex.DecodeString(sha1hex)
	if err != nil || len(b) != 20 {
		return "", false
	}
	return "Q1" + base64.StdEncoding.EncodeToString(b), true
}

// dbOrder returns the packages in installed-database order:
// apk_pkg_cmp_display (names by strcasecmp, then strcmp).
func (in *installer) dbOrder() []*instPkg {
	pkgs := slices.Clone(in.pkgs)
	slices.SortStableFunc(pkgs, func(a, b *instPkg) int { return nameCmpDisplay(a.pkg.Name, b.pkg.Name) })
	return pkgs
}

// installedDB writes lib/apk/db/installed (apk_db_fdb_write).
func (in *installer) installedDB() string {
	var b strings.Builder
	for _, p := range in.dbOrder() {
		b.WriteString(IndexHeader(p.rec))
		if len(p.replaces) > 0 {
			b.WriteString("r:" + PushDeps(in.db, p.replaces) + "\n")
		}
		if p.replPrio != 0 {
			b.WriteString("q:" + strconv.Itoa(p.replPrio) + "\n")
		}
		if p.tag != "" {
			b.WriteString("s:" + p.tag + "\n")
		}
		if p.broken {
			b.WriteString("f:s\n")
		}
		for _, d := range p.diris {
			b.WriteString("F:" + d.name + "\n")
			if d.acl {
				uid, gid := d.uid, d.gid
				if uid != 0 || gid != 0 || d.mode != 0755 {
					b.WriteString(aclLine('M', uid, gid, d.mode))
				}
			}
			for _, f := range d.files {
				if f.audited {
					continue
				}
				b.WriteString("R:" + f.name + "\n")
				if f.uid != 0 || f.gid != 0 || f.mode != 0644 {
					b.WriteString(aclLine('a', f.uid, f.gid, f.mode))
				}
				z, ok := q1(f.sha1)
				if ok {
					b.WriteString("Z:" + z + "\n")
				}
			}
		}
		b.WriteString("\n")
	}
	return b.String()
}

// scriptsTar is the tar of lib/apk/db/scripts.tar.gz (apk_db_scriptdb_write).
func (in *installer) scriptsTar() ([]byte, error) {
	var out []byte
	for _, p := range in.dbOrder() {
		if len(p.scripts) == 0 {
			continue
		}
		id := hex.EncodeToString(p.idHead())
		for _, typ := range ScriptTypes {
			o, ok := p.scripts[typ]
			if !ok {
				continue
			}
			f, err := in.objectFile(o.sum, 0755)
			if err != nil {
				return nil, err
			}
			data, err := io.ReadAll(f)
			f.Close()
			if err != nil {
				return nil, err
			}
			name := p.label + ".X1" + id + "." + typ
			out = tarWriteEntry(out, name, 0755, p.rec.BuildTime, data)
		}
	}
	return tarEnd(out), nil
}

// idHead is the first 20 bytes of the package's identity, which apk
// records for SHA-1 and SHA-256 identities alike.
func (p *instPkg) idHead() []byte {
	v := p.man.Get("identity")
	if len(v) == 0 {
		return nil
	}
	id, _ := ParseIdentity(v[0])
	return id.Sum[:min(len(id.Sum), 20)]
}

// triggersDB writes lib/apk/db/triggers (apk_db_triggers_write).
func (in *installer) triggersDB() string {
	var b strings.Builder
	for _, p := range in.dbOrder() {
		if len(p.triggers) == 0 {
			continue
		}
		b.WriteString("Q1" + base64.StdEncoding.EncodeToString(p.idHead()))
		for _, t := range p.triggers {
			b.WriteString(" " + t)
		}
		b.WriteString("\n")
	}
	return b.String()
}

// putFile adds a file of Sting's to the layer.
func (in *installer) putFile(layer map[string]store.Entry, p string, data []byte, mode uint32) error {
	obj, err := in.st.PutObject(in.tier, bytes.NewReader(data), mode)
	if err != nil {
		return err
	}
	layer[p] = store.Entry{Type: store.TypeFile, Mode: mode, Size: obj.Size, Sum: obj.Sum, Path: p}
	return nil
}

// genrootfs applies the fixups of spec/env.md 3.8.
func (in *installer) genrootfs(layer map[string]store.Entry) error {
	r := rootView{in, layer}
	busybox := false
	for _, p := range in.pkgs {
		if p.pkg.Name.Name == "busybox" {
			busybox = true
		}
	}
	if busybox {
		list, ok := r.read("etc/busybox-paths.d/busybox")
		if !ok {
			return errors.New("busybox has no etc/busybox-paths.d/busybox")
		}
		for _, l := range strings.Split(string(list), "\n") {
			l = strings.Trim(l, "/")
			if l == "" || r.exists(l) {
				continue
			}
			layer[l] = store.Entry{Type: store.TypeSymlink, Mode: 0777, Path: l, Target: "/bin/busybox"}
		}
	}
	e, ok := r.get("etc/shadow")
	if ok && e.Type == store.TypeFile {
		b, _ := r.read("etc/shadow")
		lines := strings.SplitAfter(string(b), "\n")
		changed := false
		for i, l := range lines {
			if strings.HasPrefix(l, "root::") {
				lines[i] = "root:*:" + l[len("root::"):]
				changed = true
			}
		}
		if changed {
			err := in.putFile(layer, "etc/shadow", []byte(strings.Join(lines, "")), e.Mode)
			if err != nil {
				return err
			}
		}
	}
	return nil
}

// loadIDs loads the id cache from the root as it is now: the upper (while
// unmounted) over the union.
func (in *installer) loadIDs() {
	in.users = idMap(in.currentFile("etc/passwd"))
	in.groups = idMap(in.currentFile("etc/group"))
	in.idValid = true
}

// currentFile reads a file of the root being built.
func (in *installer) currentFile(p string) []byte {
	if in.upper != "" {
		fi, err := os.Lstat(in.upperPath(p))
		if err == nil {
			if !fi.Mode().IsRegular() {
				return nil
			}
			b, _ := os.ReadFile(in.upperPath(p))
			return b
		}
	}
	b, _ := rootView{in: in}.read(p)
	return b
}

// invalidateIDs resets the id cache when p's etc/passwd or etc/group was
// committed (apk_db_migrate_files_for_priority): p owns it and no
// protected script-made copy was kept instead.
func (in *installer) invalidateIDs(p *instPkg) {
	for _, f := range []string{"etc/passwd", "etc/group"} {
		ref, ok := in.files[f]
		if !ok || ref.p != p {
			continue
		}
		if in.upper != "" {
			_, err := os.Lstat(in.upperPath(f))
			if err == nil {
				continue
			}
		}
		in.idValid = false
	}
}

// resolveIDs is apk_id_cache_resolve_uid/gid: the name through the
// cache, "root" as 0, else the tar's numeric id.
func (in *installer) resolveIDs(uname, gname, uid, gid string) (int, int) {
	if !in.idValid {
		in.loadIDs()
	}
	return resolveID(in.users, uname, uid), resolveID(in.groups, gname, gid)
}

// resolveFirst resolves the owners of p's first tar line with the cache as
// it is before p's pre-install.
func (p *instPkg) resolveFirst(in *installer) {
	for _, m := range p.man.Meta {
		if m.Key == "tar" {
			p.firstUID, p.firstGID = in.resolveIDs(m.Fields[1], m.Fields[2], m.Fields[3], m.Fields[4])
			p.haveFirst = true
			return
		}
	}
}

func resolveID(m map[string]int, name, num string) int {
	id, ok := m[name]
	if ok {
		return id
	}
	if name == "root" {
		return 0
	}
	n, _ := strconv.Atoi(num)
	return n
}
