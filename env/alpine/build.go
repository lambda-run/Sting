package alpine

import (
	"bytes"
	"context"
	"errors"
	"fmt"
	"io"
	"os"
	"runtime"
	"slices"
	"strings"
	"sync"
	"time"

	"github.com/lambda-run/Sting/env/nix"
	"github.com/lambda-run/Sting/env/nix/storepath"
	"github.com/lambda-run/Sting/env/store"
	"github.com/lambda-run/Sting/toml"
)

// Options are the env.* settings a build uses.
type Options struct {
	Arch, Alpine, Mirror string
	Repositories         []string
	Packages             []string
	NixCache             string
	NixKeys              []string
	Scripts              bool
	IndexTTL             int64
}

// span is a phase's duration: first start to last end.
type span struct {
	mu         sync.Mutex
	start, end time.Time
	ran        bool
}

func (s *span) add(a, b time.Time) {
	s.mu.Lock()
	defer s.mu.Unlock()
	if !s.ran || a.Before(s.start) {
		s.start = a
	}
	if !s.ran || b.After(s.end) {
		s.end = b
	}
	s.ran = true
}

func (s *span) us() int64 { return s.end.Sub(s.start).Microseconds() }

// report collects the lines of spec/env.md section 7.
type report struct {
	w     io.Writer
	lines []string
}

func (r *report) line(name string, us int64, detail string) {
	l := fmt.Sprintf("%-12s%10s", name, store.FmtDuration(us))
	if detail != "" {
		l += "  " + detail
	}
	r.lines = append(r.lines, l)
}

func (r *report) flush() {
	if r.w == nil {
		return
	}
	for _, l := range r.lines {
		fmt.Fprintln(r.w, l)
	}
	r.lines = nil
}

// buildError is a failure whose lines are printed verbatim (apk's solver
// output), not as "sting: env: <message>".
type buildError struct{ lines []string }

func (e buildError) Error() string { return strings.Join(e.lines, "\n") }

// World returns the world of spec/env.md 3.5: packages + args, duplicates
// removed, bash appended when no Alpine entry names it. The first entry
// that is neither an Alpine dependency nor a Nix spec (the empty string
// included) is the error.
func World(packages, args []string) ([]string, error) {
	var w []string
	seen := map[string]bool{}
	bash := false
	for _, s := range append(slices.Clone(packages), args...) {
		if seen[s] {
			continue
		}
		seen[s] = true
		valid := false
		if strings.HasPrefix(s, "nix:") {
			_, valid = storepath.ParseSpec(s)
		} else {
			valid = ParseWorldDep(s) == nil
			if valid && depName(s) == "bash" {
				bash = true
			}
		}
		if !valid {
			return nil, fmt.Errorf("%s is not a package (name[@tag][op version], nix:<attribute> or nix:/nix/store/<hash>-<name>)", toml.Quote(s))
		}
		w = append(w, s)
	}
	if !bash {
		w = append(w, "bash")
	}
	return w, nil
}

// depName is the name part of a world dependency.
func depName(s string) string {
	s = strings.TrimPrefix(s, "!")
	i := strings.IndexAny(s, "@<>=~")
	if i >= 0 {
		s = s[:i]
	}
	return s
}

// envInputs is the env object without packages, layer and tree.
func envInputs(opts Options, world []string) (*store.Env, []Repo, error) {
	repos, elemErrs, keyErr := ExpandRepositories(opts.Repositories, opts.Mirror, opts.Alpine, opts.Arch)
	if len(elemErrs) > 0 {
		return nil, nil, fmt.Errorf("env.repositories[%d]: %s", elemErrs[0].Index, elemErrs[0].Msg)
	}
	if keyErr != nil {
		return nil, nil, fmt.Errorf("env.repositories: %s", keyErr)
	}
	e := &store.Env{Arch: opts.Arch, Alpine: opts.Alpine, Mirror: opts.Mirror, World: world, Scripts: opts.Scripts}
	for _, r := range repos {
		e.Repos = append(e.Repos, store.Repo{Tag: r.TagLabel(), Type: r.Type, URL: r.URL})
	}
	for _, s := range world {
		if strings.HasPrefix(s, "nix:") {
			e.NixCache = opts.NixCache
			break
		}
	}
	return e, repos, nil
}

// Build is `sting env build`: it builds the world and points ref name at
// it, printing the report on stdout and errors on stderr. Exit status.
func Build(st *store.Store, opts Options, name string, pkgs []string, stdout, stderr io.Writer) int {
	_, err := build(st, opts, name, pkgs, stdout, stderr, true)
	if err != nil {
		var be buildError
		if errors.As(err, &be) {
			for _, l := range be.lines {
				fmt.Fprintln(stderr, l)
			}
			return 1
		}
		fmt.Fprintf(stderr, "sting: env: %s\n", err)
		return 1
	}
	return 0
}

// Ensure returns the env ref names, building it (section 7, report to
// report when not nil) when the ref is missing or its built env's inputs
// differ from opts (spec/env.md 8.4). An env with a parent is never rebuilt.
func Ensure(st *store.Store, opts Options, ref string, report io.Writer) (string, error) {
	id, ok, err := st.Ref(ref)
	if err != nil {
		return "", err
	}
	if ok {
		e, err := st.Env(id)
		if err != nil {
			return "", err
		}
		if e.Parent != "" {
			return id, nil
		}
		world, err := World(opts.Packages, nil)
		if err != nil {
			return "", err
		}
		want, _, err := envInputs(opts, world)
		if err != nil {
			return "", err
		}
		if sameInputs(e, want) {
			return id, nil
		}
	}
	id, err = build(st, opts, ref, nil, report, os.Stderr, false)
	if err != nil {
		var be buildError
		if errors.As(err, &be) {
			for _, l := range be.lines {
				fmt.Fprintln(os.Stderr, l)
			}
			return "", errors.New("the environment build failed")
		}
		return "", err
	}
	return id, nil
}

func sameInputs(a, b *store.Env) bool {
	return a.Arch == b.Arch && a.Alpine == b.Alpine && a.Mirror == b.Mirror &&
		slices.Equal(a.Repos, b.Repos) && slices.Equal(a.World, b.World) &&
		a.Scripts == b.Scripts && a.NixCache == b.NixCache
}

// fetched is one package to fetch and extract.
type fetched struct {
	idx  int
	pkg  *Package
	info PkgInfo
	url  string
	path string // local repositories
}

// spool streams a download to a reader that may start later, so a busy
// extraction worker never stalls the HTTP/2 stream.
type spool struct {
	mu   sync.Mutex
	cond *sync.Cond
	buf  []byte
	off  int
	done bool
	err  error
}

func newSpool() *spool {
	s := &spool{}
	s.cond = sync.NewCond(&s.mu)
	return s
}

func (s *spool) fill(r io.Reader) {
	b := make([]byte, 64<<10)
	for {
		n, err := r.Read(b)
		s.mu.Lock()
		s.buf = append(s.buf, b[:n]...)
		if err != nil {
			s.done = true
			if err != io.EOF {
				s.err = err
			}
		}
		s.cond.Broadcast()
		s.mu.Unlock()
		if err != nil {
			return
		}
	}
}

func (s *spool) Read(p []byte) (int, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	for s.off == len(s.buf) && !s.done {
		s.cond.Wait()
	}
	if s.off == len(s.buf) {
		if s.err != nil {
			return 0, s.err
		}
		return 0, io.EOF
	}
	n := copy(p, s.buf[s.off:])
	s.off += n
	if s.off == len(s.buf) && s.done {
		s.buf = nil
		s.off = 0
		s.buf = s.buf[:0]
	}
	return n, nil
}

func build(st *store.Store, opts Options, name string, args []string, out, warnW io.Writer, cmd bool) (string, error) {
	st.Begin()
	defer st.End()
	rep := &report{w: out}
	defer rep.flush()
	t0 := time.Now()
	world, err := World(opts.Packages, args)
	if err != nil {
		return "", err
	}
	envText, repos, err := envInputs(opts, world)
	if err != nil {
		return "", err
	}
	_, err = Arch(opts.Arch)
	if err != nil {
		return "", err
	}

	// 1. index
	now := time.Now()
	states := make([]*IndexState, len(repos))
	errs := make([]error, len(repos))
	warns := make([]bytes.Buffer, len(repos))
	var wg sync.WaitGroup
	for i, r := range repos {
		wg.Add(1)
		go func() {
			defer wg.Done()
			states[i], errs[i] = RefreshIndex(st, r, opts.Arch, opts.IndexTTL, now, &warns[i])
		}()
	}
	wg.Wait()
	// Fallback warnings in repository index order, then the first error.
	for i := range warns {
		warnW.Write(warns[i].Bytes())
	}
	for _, e := range errs {
		if e != nil {
			return "", e
		}
	}
	downloaded := 0
	fresh := true
	for i, s := range states {
		if s.Downloaded {
			downloaded++
		}
		if !repos[i].Local() && !s.Fresh {
			fresh = false
		}
	}
	tIndex := time.Now()
	rep.line("index", tIndex.Sub(t0).Microseconds(), fmt.Sprintf("%d repositories, %d downloaded", len(repos), downloaded))

	// 2. resolve
	hasNix := envText.NixCache != ""
	var src *nix.Source
	if hasNix {
		src, err = nix.NewSource(st, nix.Config{Cache: opts.NixCache, Keys: opts.NixKeys, Arch: opts.Arch, TTL: time.Duration(opts.IndexTTL) * time.Second}, httpClient,
			func(m string) { fmt.Fprintf(warnW, "sting: env: %s\n", m) })
		if err != nil {
			return "", err
		}
	}
	if fresh {
		rk, ok := resolveKey(envText, states, world, src)
		if ok {
			bk, hit, err := st.Key("resolve-" + rk)
			if err != nil {
				return "", err
			}
			if hit {
				envID, hit, err := st.Key("build-" + bk)
				if err != nil {
					return "", err
				}
				if hit {
					e, err := st.Env(envID)
					if err != nil {
						return "", err
					}
					rep.line("resolve", time.Since(tIndex).Microseconds(), resolveDetail(e, hasNix))
					return finish(st, rep, name, envID, e, t0, false)
				}
			}
		}
	}
	var cl *nix.Closure
	var nixErr error
	var nixWG sync.WaitGroup
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	if hasNix {
		nixWG.Add(1)
		go func() {
			defer nixWG.Done()
			cl, nixErr = src.Resolve(ctx, world)
		}()
	}
	texts := make([][]byte, len(repos))
	for i, s := range states {
		wg.Add(1)
		go func() {
			defer wg.Done()
			texts[i], errs[i] = s.Text()
		}()
	}
	wg.Wait()
	for _, e := range errs {
		if e != nil {
			return "", e
		}
	}
	db := NewDatabase(opts.Arch)
	for i, r := range repos {
		db.AddRepository(r.URL, r.Tag, !r.Local())
		err = db.LoadRepositoryIndex(i, string(texts[i]))
		if err != nil {
			return "", fmt.Errorf("%s: corrupt index (%v)", r.IndexURL(opts.Arch), err)
		}
	}
	for _, w := range db.FinishOpen() {
		fmt.Fprintf(warnW, "WARNING: %s\n", w)
	}
	var alpineWorld []string
	for _, s := range world {
		if !strings.HasPrefix(s, "nix:") {
			alpineWorld = append(alpineWorld, s)
		}
	}
	res := db.InstallWorld(alpineWorld)
	if !res.OK {
		return "", buildError{append(slices.Clone(res.Stdout), res.Stderr...)}
	}
	nixWG.Wait()
	if nixErr != nil {
		return "", nixErr
	}
	tResolve := time.Now()
	detail := fmt.Sprintf("%d packages", len(res.Changes))
	if hasNix {
		detail += fmt.Sprintf(", %d nix paths", cl.Paths())
	}
	rep.line("resolve", tResolve.Sub(tIndex).Microseconds(), detail)
	// keys/resolve-<key> once the build key is known.
	saveResolve := func(buildKey string) error {
		rk, ok := resolveKey(envText, states, world, src)
		if !ok {
			return nil
		}
		return st.SetKey("resolve-"+rk, buildKey)
	}

	// Known package manifests and the build key.
	pkgIDs := make([]string, len(res.Changes))
	var missing []*fetched
	var need int64
	for i, c := range res.Changes {
		p := c.NewPkg
		id, ok := ParseIdentity(identityOf(p))
		if !ok {
			return "", fmt.Errorf("%s: identity mismatch", p.String())
		}
		mid, have, err := st.Key("apk-" + id.Hex())
		if err != nil {
			return "", err
		}
		if have {
			pkgIDs[i] = mid
			continue
		}
		f := &fetched{idx: i, pkg: p, info: PkgInfo{Name: p.Name.Name, Version: p.Version, Arch: p.Arch, Identity: identityOf(p), Index: p.Lines}}
		r, ok := selectRepo(repos, p.Repos)
		if !ok {
			return "", fmt.Errorf("%s: no repository has it", p.String())
		}
		f.url = r.PackageURL(p.Arch, p.Name.Name, p.Version)
		if r.Local() {
			f.path = localPath(f.url)
		}
		missing = append(missing, f)
		need += (int64(p.InstalledSize) + 4095) / 4096 * 4096
	}
	envText.Pkgs = nil
	if len(missing) == 0 {
		var nixRefs []store.PkgRef
		known := true
		if hasNix {
			nixRefs, known = cl.Known()
		}
		if known {
			e := *envText
			for i, c := range res.Changes {
				e.Pkgs = append(e.Pkgs, store.PkgRef{ID: pkgIDs[i], Label: c.NewPkg.String()})
			}
			e.Pkgs = append(e.Pkgs, nixRefs...)
			envID, hit, err := st.Key("build-" + e.BuildKey())
			if err != nil {
				return "", err
			}
			if hit {
				err = saveResolve(e.BuildKey())
				if err != nil {
					return "", err
				}
				return finish(st, rep, name, envID, nil, t0, false)
			}
		}
	}

	// 3-6: fetch, verify, extract, nix.
	tier := store.Disk
	if st.HasRAM() {
		if hasNix {
			need += cl.Need()
		}
		fits, err := st.MakeRoom(need)
		if err != nil {
			return "", err
		}
		if fits {
			tier = store.RAM
		}
	}
	var nixRes *nix.Result
	if hasNix {
		nixWG.Add(1)
		go func() {
			defer nixWG.Done()
			nixRes, nixErr = cl.Fetch(ctx, tier)
			if nixErr != nil {
				cancel()
			}
		}()
	}
	var fetchSpan, verifySpan, extractSpan span
	var mu sync.Mutex
	// With several failing packages the first in install order is
	// reported (spec/env.md 3.3).
	var firstErr error
	firstIdx := -1
	var bytesDown int64
	var stats ExtractStats
	fail := func(idx int, e error) {
		mu.Lock()
		if firstIdx < 0 || idx < firstIdx {
			firstIdx, firstErr = idx, e
		}
		mu.Unlock()
	}
	workers := min(runtime.NumCPU(), 8)
	sem := make(chan struct{}, workers)
	var ewg sync.WaitGroup
	for _, f := range missing {
		ewg.Add(1)
		go func() {
			defer ewg.Done()
			label := f.pkg.String()
			fs := time.Now()
			var body io.ReadCloser
			if f.path != "" {
				fh, err := os.Open(f.path)
				if err != nil {
					fail(f.idx, fmt.Errorf("%s: %s", f.path, sysError(err)))
					return
				}
				body = fh
			} else {
				b, err := fetch(f.url)
				if err != nil {
					fail(f.idx, fmt.Errorf("%s: %s: %s", label, f.url, requestError(err)))
					return
				}
				body = b
			}
			sp := newSpool()
			counter := &countReader{r: body}
			fillDone := make(chan struct{})
			go func() {
				sp.fill(counter)
				body.Close()
				fetchSpan.add(fs, time.Now())
				close(fillDone)
			}()
			sem <- struct{}{}
			es := time.Now()
			man, st1, err := Extract(st, tier, sp, &f.info)
			ee := time.Now()
			<-sem
			<-fillDone
			mu.Lock()
			bytesDown += counter.n
			mu.Unlock()
			if err != nil {
				if sp.err != nil && !isPkgError(err) {
					if f.path != "" {
						fail(f.idx, fmt.Errorf("%s: %s", f.path, sysError(sp.err)))
					} else {
						fail(f.idx, fmt.Errorf("%s: %s: %s", label, f.url, requestError(sp.err)))
					}
					return
				}
				fail(f.idx, fmt.Errorf("%s: %s", label, err))
				return
			}
			verifySpan.add(es, ee)
			extractSpan.add(es, ee)
			id, err := st.PutManifest(man)
			if err == nil {
				ident, _ := ParseIdentity(f.info.Identity)
				err = st.SetKey("apk-"+ident.Hex(), id)
			}
			if err != nil {
				fail(f.idx, err)
				return
			}
			mu.Lock()
			pkgIDs[f.idx] = id
			stats.Files += st1.Files
			stats.NewObjects += st1.NewObjects
			stats.Written += st1.Written
			mu.Unlock()
		}()
	}
	ewg.Wait()
	nixWG.Wait()
	if firstErr != nil {
		return "", firstErr
	}
	if nixErr != nil {
		return "", nixErr
	}
	if len(missing) > 0 {
		rep.line("fetch", fetchSpan.us(), fmt.Sprintf("%d packages, %s downloaded", len(missing), store.FmtSize(bytesDown)))
		rep.line("verify", verifySpan.us(), "")
		rep.line("extract", extractSpan.us(), fmt.Sprintf("%d files, %d new objects, %s written", stats.Files, stats.NewObjects, store.FmtSize(stats.Written)))
	}
	if hasNix {
		rep.line("nix", nixRes.End.Sub(nixRes.Start).Microseconds(), nixRes.Detail())
	}

	// 7-8. scripts, tree
	var nixPkgs []store.PkgRef
	var profile []store.Entry
	if hasNix {
		nixPkgs, profile = nixRes.Pkgs, nixRes.Profile
	}
	a, err := assemble(st, tier, db, opts, res, pkgIDs, nixPkgs, profile, envText, warnW)
	if err != nil {
		return "", err
	}
	err = saveResolve(a.env.BuildKey())
	if err != nil {
		return "", err
	}
	if opts.Scripts {
		rep.line("scripts", a.scriptsUs, fmt.Sprintf("%d scripts, %d triggers, %d failed", a.scripts, a.triggers, a.failed))
	} else {
		rep.line("scripts", a.scriptsUs, "off")
	}
	rep.line("tree", a.treeUs, fmt.Sprintf("%d entries, %s", a.entries, store.FmtSize(a.size)))
	return finish(st, rep, name, a.envID, a.env, t0, cmd)
}

// assembled is what assemble produced.
type assembled struct {
	envID                     string
	env                       *store.Env
	tree                      *store.Manifest
	scripts, triggers, failed int
	entries                   int
	size                      int64
	scriptsUs, treeUs         int64
}

// assemble runs steps 7 and 8 of spec/env.md section 7 on fetched
// packages: installation (3.6 or 3.8), Sting's files (3.7), the Nix
// manifests and profile, the scripts layer, the tree, the env object and
// its build key.
func assemble(st *store.Store, tier store.Tier, db *Database, opts Options, res InstallResult, pkgIDs []string, nixPkgs []store.PkgRef, profile []store.Entry, envText *store.Env, warnW io.Writer) (*assembled, error) {
	tScripts := time.Now()
	in := &installer{st: st, tier: tier, db: db, arch: opts.Arch, union: store.NewTree(), files: map[string]fileRef{}, dirOwn: map[string]*diri{}, dirSeen: map[string]bool{}, warn: warnW}
	defer in.close()
	for i, c := range res.Changes {
		man, err := st.Manifest(pkgIDs[i])
		if err != nil {
			return nil, err
		}
		tag := strings.TrimPrefix(db.TagName(c.NewRepositoryTag), "@")
		ip, err := newInstallPkg(db, c.NewPkg, man, pkgIDs[i], tag)
		if err != nil {
			return nil, err
		}
		in.pkgs = append(in.pkgs, ip)
	}
	var nixMans []*store.Manifest
	for _, r := range nixPkgs {
		m, err := st.Manifest(r.ID)
		if err != nil {
			return nil, err
		}
		nixMans = append(nixMans, m)
	}
	err := in.install(opts.Scripts)
	if err != nil {
		return nil, err
	}
	for _, m := range nixMans {
		err = in.union.Apply(m)
		if err != nil {
			return nil, err
		}
	}
	baseText, err := in.union.Manifest().Encode()
	if err != nil {
		return nil, err
	}
	layer, err := in.layerEntries()
	if err != nil {
		return nil, err
	}
	if !opts.Scripts {
		err = in.genrootfs(layer)
		if err != nil {
			return nil, err
		}
	}
	err = in.stingFiles(layer, opts, res)
	if err != nil {
		return nil, err
	}
	for _, e := range profile {
		layer[e.Path] = e
	}
	lm := &store.Manifest{Kind: store.KindLayer, Meta: []store.Meta{{Key: "kind", Fields: []string{"scripts"}}, {Key: "base", Fields: []string{store.ID(baseText)}}}}
	for _, e := range layer {
		lm.Entries = append(lm.Entries, e)
	}
	lm.Sort()
	layerID, err := st.PutManifest(lm)
	if err != nil {
		return nil, err
	}
	tEndScripts := time.Now()
	a := &assembled{scripts: in.nScripts, triggers: in.nTrig, failed: in.nFailed, scriptsUs: tEndScripts.Sub(tScripts).Microseconds()}

	err = in.union.Apply(lm)
	if err != nil {
		return nil, err
	}
	tm := in.union.Manifest()
	treeID, err := st.PutManifest(tm)
	if err != nil {
		return nil, err
	}
	for _, e := range tm.Entries {
		if e.Type == store.TypeFile {
			a.size += e.Size
		}
	}
	e := *envText
	e.Pkgs = nil
	for i, c := range res.Changes {
		e.Pkgs = append(e.Pkgs, store.PkgRef{ID: pkgIDs[i], Label: c.NewPkg.String()})
	}
	e.Pkgs = append(e.Pkgs, nixPkgs...)
	e.Layer, e.Tree = layerID, treeID
	envID, err := st.PutEnv(&e)
	if err != nil {
		return nil, err
	}
	err = st.SetKey("build-"+e.BuildKey(), envID)
	if err != nil {
		return nil, err
	}
	if in.log != nil {
		in.log.Close()
		in.log = nil
		err = st.PublishLog(envID, in.logPath)
		if err != nil {
			return nil, err
		}
	}
	a.envID, a.env, a.tree, a.entries = envID, &e, tm, len(tm.Entries)
	a.treeUs = time.Since(tEndScripts).Microseconds()
	return a, nil
}

// finish runs ref and materialize and, when persist is set (sting env
// build after a real build, not a build-key hit), waits for the write-behind.
// e may be the env already read or assembled by this build; Load still
// reads the published env and performs its normal validation.
func finish(st *store.Store, rep *report, name, envID string, e *store.Env, t0 time.Time, persist bool) (string, error) {
	_, changed, err := st.UpdateRef(name, envID, "build")
	if err != nil {
		return "", err
	}
	if e == nil {
		e, err = st.Env(envID)
		if err != nil {
			return "", err
		}
	}
	resident := st.Resident(store.RAM, e.Tree) || st.Resident(store.Disk, e.Tree)
	tm := time.Now()
	u, err := st.Load(envID)
	if err != nil {
		return "", err
	}
	tier := u.Tier
	u.Release()
	if !resident {
		rep.line("materialize", time.Since(tm).Microseconds(), tier.String())
	}
	if persist && st.HasRAM() {
		tp := time.Now()
		n, b, err := st.Flush()
		if err != nil {
			return "", err
		}
		rep.line("persist", time.Since(tp).Microseconds(), fmt.Sprintf("%d objects, %s", n, store.FmtSize(b)))
	}
	rep.line("total", time.Since(t0).Microseconds(), "")
	last := name + " " + envID
	if !changed {
		last += " (unchanged)"
	}
	rep.lines = append(rep.lines, last)
	return envID, nil
}

type countReader struct {
	r io.Reader
	n int64
}

func (c *countReader) Read(p []byte) (int, error) {
	n, err := c.r.Read(p)
	c.n += int64(n)
	return n, err
}

// identityOf is the package's C: value from its index record.
func identityOf(p *Package) string {
	for _, l := range p.Lines {
		if strings.HasPrefix(l, "C:") {
			return l[2:]
		}
	}
	return ""
}

// selectRepo is apk_db_select_repo: the first repository by index whose
// index lists the package, local repositories first.
func selectRepo(repos []Repo, mask uint32) (Repo, bool) {
	for _, local := range []bool{true, false} {
		for i, r := range repos {
			if mask&(1<<i) != 0 && r.Local() == local {
				return r, true
			}
		}
	}
	return Repo{}, false
}

// stingFiles adds the files of spec/env.md 3.7 to the layer.
func (in *installer) stingFiles(layer map[string]store.Entry, opts Options, res InstallResult) error {
	err := in.putFile(layer, "lib/apk/db/installed", []byte(in.installedDB()), 0644)
	if err != nil {
		return err
	}
	tarb, err := in.scriptsTar()
	if err != nil {
		return err
	}
	files := []struct {
		path string
		data []byte
		mode uint32
	}{
		{"lib/apk/db/scripts.tar.gz", storedGzip(tarb), 0644},
		{"lib/apk/db/triggers", []byte(in.triggersDB()), 0644},
		{"lib/apk/db/lock", nil, 0600},
		{"etc/apk/world", []byte(WriteWorld(in.db, res.World)), 0644},
		{"etc/apk/arch", []byte(opts.Arch + "\n"), 0644},
		{"etc/apk/repositories", []byte(RepositoriesFile(opts.Repositories, opts.Mirror, opts.Alpine)), 0644},
	}
	for _, f := range files {
		err = in.putFile(layer, f.path, f.data, f.mode)
		if err != nil {
			return err
		}
	}
	names, contents, err := KeyFiles(opts.Arch)
	if err != nil {
		return err
	}
	for _, n := range names {
		p := "etc/apk/keys/" + n
		_, owned := in.files[p]
		if owned {
			continue
		}
		err = in.putFile(layer, p, contents[n], 0644)
		if err != nil {
			return err
		}
	}
	return nil
}

// resolveKey is the resolve key of spec/env.md 2.6: the SHA-256 of the
// env text's arch, repository, world, scripts and nix-cache lines, an
// index line per repository and a hydra line per nix:<attr> world entry.
// ok is false when a Hydra answer is not cached and fresh.
func resolveKey(e *store.Env, states []*IndexState, world []string, src *nix.Source) (string, bool) {
	var b strings.Builder
	b.WriteString("arch " + store.Esc(e.Arch) + "\n")
	for _, r := range e.Repos {
		b.WriteString("repository " + store.Esc(r.Tag) + " " + store.Esc(r.Type) + " " + store.Esc(r.URL) + "\n")
	}
	for _, w := range e.World {
		b.WriteString("world " + store.Esc(w) + "\n")
	}
	b.WriteString(fmt.Sprintf("scripts %t\n", e.Scripts))
	if e.NixCache != "" {
		b.WriteString("nix-cache " + store.Esc(e.NixCache) + "\n")
	}
	for _, s := range states {
		b.WriteString("index " + s.SHA256 + "\n")
	}
	for _, w := range world {
		attr, ok := strings.CutPrefix(w, "nix:")
		if !ok || strings.HasPrefix(attr, "/") {
			continue
		}
		if src == nil {
			return "", false
		}
		path, fresh := src.FreshHydra(attr)
		if !fresh {
			return "", false
		}
		b.WriteString("hydra " + store.Esc(attr) + " " + store.Esc(path) + "\n")
	}
	return store.ID([]byte(b.String())), true
}

// resolveDetail is the resolve line's detail on a resolve-key hit.
func resolveDetail(e *store.Env, hasNix bool) string {
	alpine, nixPaths := 0, 0
	for _, p := range e.Pkgs {
		if strings.HasPrefix(p.Label, "/nix/store/") {
			nixPaths++
		} else {
			alpine++
		}
	}
	d := fmt.Sprintf("%d packages", alpine)
	if hasNix {
		d += fmt.Sprintf(", %d nix paths", nixPaths)
	}
	return d
}
