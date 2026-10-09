package nix

import (
	"context"
	"errors"
	"io"
	"slices"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/lambda-run/Sting/env/nix/storepath"
	"github.com/lambda-run/Sting/env/store"
)

// pathState is one store path of a closure.
type pathState struct {
	base string
	// id is the package manifest id: known when keys/nix-<hash> exists,
	// else set by Fetch.
	id   string
	m    *store.Manifest
	info *NarInfo // when id is not known at resolve time
	refs []string
	err  error
}

// Closure is the resolved closure of a world's nix: entries.
type Closure struct {
	src *Source
	// roots are the store path bases of the world's nix: entries, in
	// world order.
	roots []string
	paths map[string]*pathState
	// sorted are the bases of paths, sorted by bytes.
	sorted []string
}

// notPackage is the section 3.5 error for a world entry.
func notPackage(spec string) error {
	return errors.New(`"` + spec + `" is not a package (name[@tag][op version], nix:<attribute> or nix:/nix/store/<hash>-<name>)`)
}

// Resolve resolves the world's `nix:` entries (in world order; other
// entries are ignored) through Hydra and walks their closure over
// References (self-references skipped), in parallel. A path whose
// keys/nix-<hash> exists is taken from its package manifest without
// network access; the others need a verified narinfo (section 4.2).
//
// When several lookups fail, the error returned is that of the first
// failing Hydra lookup in world order, else that of the failing path whose
// base sorts first.
func (s *Source) Resolve(ctx context.Context, world []string) (*Closure, error) {
	var specs []storepath.Spec
	for _, w := range world {
		if !strings.HasPrefix(w, "nix:") {
			continue
		}
		sp, ok := storepath.ParseSpec(w)
		if !ok {
			return nil, notPackage(w)
		}
		specs = append(specs, sp)
	}
	c := &Closure{src: s, roots: make([]string, len(specs)), paths: map[string]*pathState{}}
	errs := make([]error, len(specs))
	var wg sync.WaitGroup
	var mu sync.Mutex
	sem := make(chan struct{}, narinfoWorkers)
	var visit func(base string)
	visit = func(base string) {
		mu.Lock()
		_, seen := c.paths[base]
		if seen {
			mu.Unlock()
			return
		}
		p := &pathState{base: base}
		c.paths[base] = p
		mu.Unlock()
		wg.Go(func() {
			sem <- struct{}{}
			p.err = s.lookup(ctx, p)
			<-sem
			if p.err != nil {
				return
			}
			for _, r := range p.refs {
				if r != base {
					visit(r)
				}
			}
		})
	}
	hydra := false
	for i, sp := range specs {
		if sp.Base != "" {
			c.roots[i] = sp.Base
			visit(sp.Base)
			continue
		}
		hydra = true
		// Each root's closure walk starts as soon as its lookup answers.
		wg.Go(func() {
			base, err := s.lookupAttr(ctx, sp.Attr)
			if err != nil {
				errs[i] = err
				return
			}
			c.roots[i] = base
			visit(base)
		})
	}
	if hydra {
		// Hydra answers take a second; the binary cache's connection and
		// nix-cache-info are ready by then (its error, if any, is reported
		// when a narinfo or NAR is needed).
		wg.Go(func() { s.cacheInfo(ctx) })
	}
	wg.Wait()
	for _, err := range errs {
		if err != nil {
			return nil, err
		}
	}
	for base := range c.paths {
		c.sorted = append(c.sorted, base)
	}
	slices.Sort(c.sorted)
	for _, base := range c.sorted {
		err := c.paths[base].err
		if err != nil {
			return nil, err
		}
	}
	return c, nil
}

// lookup fills a path's references from its manifest (when its key
// exists) or its verified narinfo.
func (s *Source) lookup(ctx context.Context, p *pathState) error {
	id, ok, err := s.st.Key("nix-" + storepath.HashPart(p.base))
	if err != nil {
		return err
	}
	if ok {
		m, err := s.st.Manifest(id)
		if err != nil {
			return err
		}
		p.id, p.m = id, m
		for _, meta := range m.Meta {
			if meta.Key == "reference" && len(meta.Fields) == 1 {
				p.refs = append(p.refs, meta.Fields[0])
			}
		}
		return nil
	}
	info, err := s.narinfo(ctx, p.base)
	if err != nil {
		return err
	}
	p.info, p.refs = info, info.References
	return nil
}

// Paths is the closure size (the m of the resolve line).
func (c *Closure) Paths() int { return len(c.sorted) }

// Need is Σ NarSize of the paths not yet in the store (section 2.8).
func (c *Closure) Need() int64 {
	var n int64
	for _, base := range c.sorted {
		p := c.paths[base]
		if p.id == "" {
			n += int64(p.info.NarSize)
		}
	}
	return n
}

// Known returns the package refs (sorted by base) when every path of the
// closure already has its package manifest.
func (c *Closure) Known() ([]store.PkgRef, bool) {
	refs := make([]store.PkgRef, 0, len(c.sorted))
	for _, base := range c.sorted {
		p := c.paths[base]
		if p.id == "" {
			return nil, false
		}
		refs = append(refs, store.PkgRef{ID: p.id, Label: storepath.StoreDir + "/" + base})
	}
	return refs, true
}

// Result is the outcome of Fetch.
type Result struct {
	// Pkgs are the package manifests of the closure, sorted by base,
	// labelled /nix/store/<base>.
	Pkgs []store.PkgRef
	// Profile are the scripts-layer entries of section 4.3.
	Profile []store.Entry
	// Downloaded is the number of NARs fetched, Bytes their compressed
	// size.
	Downloaded int
	Bytes      int64
	// Start and End bound the nix phase's work.
	Start, End time.Time
}

// Detail is the nix line's detail: `<p> paths, <k> downloaded, <fmtsize>`
// (fmtsize of the compressed bytes downloaded).
func (r *Result) Detail() string {
	return strconv.Itoa(len(r.Pkgs)) + " paths, " + strconv.Itoa(r.Downloaded) + " downloaded, " + store.FmtSize(r.Bytes)
}

// Fetch downloads, decodes, verifies and extracts every path of the
// closure without a package manifest, in parallel, writing objects into
// tier t, then publishes their manifests and keys/nix-<hash>. Errors as in
// Resolve: the failing path whose base sorts first.
func (c *Closure) Fetch(ctx context.Context, t store.Tier) (*Result, error) {
	s := c.src
	res := &Result{Start: time.Now()}
	var todo []*pathState
	for _, base := range c.sorted {
		p := c.paths[base]
		if p.id == "" {
			todo = append(todo, p)
		}
	}
	if len(todo) > 0 {
		err := s.cacheInfo(ctx)
		if err != nil {
			return nil, err
		}
	}
	var mu sync.Mutex
	var wg sync.WaitGroup
	sem := make(chan struct{}, narWorkers)
	for _, p := range todo {
		wg.Go(func() {
			sem <- struct{}{}
			defer func() { <-sem }()
			n, err := s.fetchPath(ctx, t, p)
			p.err = err
			if err == nil {
				mu.Lock()
				res.Downloaded++
				res.Bytes += n
				mu.Unlock()
			}
		})
	}
	wg.Wait()
	for _, p := range todo {
		if p.err != nil {
			return nil, p.err
		}
	}
	for _, base := range c.sorted {
		res.Pkgs = append(res.Pkgs, store.PkgRef{ID: c.paths[base].id, Label: storepath.StoreDir + "/" + base})
	}
	res.Profile = c.profile()
	res.End = time.Now()
	return res, nil
}

// fetchPath downloads and extracts one path; it returns the compressed
// bytes read.
func (s *Source) fetchPath(ctx context.Context, t store.Tier, p *pathState) (int64, error) {
	u, err := s.extract(ctx, t, p.info)
	if err != nil {
		return 0, err
	}
	m := Manifest(p.info, u.Entries)
	id, err := s.st.PutManifest(m)
	if err != nil {
		return 0, err
	}
	err = s.st.SetKey("nix-"+storepath.HashPart(p.base), id)
	if err != nil {
		return 0, err
	}
	p.id, p.m = id, m
	return int64(u.FileBytes), nil
}

// extract downloads info's NAR from the cache and unpacks it into tier t.
func (s *Source) extract(ctx context.Context, t store.Tier, info *NarInfo) (*Unpacked, error) {
	u := s.base + "/" + info.URL
	body, err := s.get(ctx, u, "")
	if err != nil {
		if ctx.Err() != nil {
			return nil, ctx.Err()
		}
		return nil, urlError(u, err)
	}
	defer body.Close()
	write := func(r io.Reader, mode uint32) ([32]byte, error) {
		o, err := s.st.PutObject(t, r, mode)
		return o.Sum, err
	}
	up, err := Unpack(&bodyReader{r: body, url: u}, info, write)
	if err != nil {
		var be *bodyError
		if errors.As(err, &be) {
			if ctx.Err() != nil {
				return nil, ctx.Err()
			}
			return nil, urlError(u, be.err)
		}
		return nil, err
	}
	return up, nil
}

// bodyError marks a transport error while reading a NAR body, so it is
// reported as `<url>: <error>` and not mistaken for a decoder error.
type bodyError struct{ err error }

func (e *bodyError) Error() string { return e.err.Error() }
func (e *bodyError) Unwrap() error { return e.err }

type bodyReader struct {
	r   io.Reader
	url string
}

func (b *bodyReader) Read(p []byte) (int, error) {
	n, err := b.r.Read(p)
	if err != nil && err != io.EOF {
		err = &bodyError{err}
	}
	return n, err
}

// Manifest is the Nix package manifest of a verified path (section 2.4).
func Manifest(info *NarInfo, entries []Entry) *store.Manifest {
	m := &store.Manifest{Kind: store.KindPkg}
	m.Meta = append(m.Meta,
		store.Meta{Key: "source", Fields: []string{"nix"}},
		store.Meta{Key: "path", Fields: []string{info.StorePath}},
		store.Meta{Key: "narhash", Fields: []string{info.NarHash}},
		store.Meta{Key: "narsize", Fields: []string{strconv.FormatUint(info.NarSize, 10)}},
	)
	for _, r := range info.References {
		m.Meta = append(m.Meta, store.Meta{Key: "reference", Fields: []string{r}})
	}
	m.Entries = make([]store.Entry, len(entries))
	for i, e := range entries {
		m.Entries[i] = store.Entry{Type: e.Type, Mode: e.Mode, Size: e.Size, Sum: e.SHA256, Path: e.Path, Target: e.Target}
	}
	m.Sort()
	return m
}

// profile computes the profile entries of section 4.3: for each root in
// world order, every name directly under nix/store/<base>/bin becomes a
// symlink nix/profile/bin/<x> → /nix/store/<base>/bin/<x> unless an
// earlier root took <x>; nix/profile and nix/profile/bin are d 0755.
func (c *Closure) profile() []store.Entry {
	out := []store.Entry{
		{Type: store.TypeDir, Mode: 0o755, Path: "nix/profile"},
		{Type: store.TypeDir, Mode: 0o755, Path: "nix/profile/bin"},
	}
	taken := map[string]bool{}
	for _, base := range c.roots {
		prefix := "nix/store/" + base + "/bin/"
		for _, e := range c.paths[base].m.Entries {
			x, ok := strings.CutPrefix(e.Path, prefix)
			if !ok || x == "" || strings.IndexByte(x, '/') >= 0 || taken[x] {
				continue
			}
			taken[x] = true
			out = append(out, store.Entry{Type: store.TypeSymlink, Mode: 0o777, Path: "nix/profile/bin/" + x, Target: "/" + prefix + x})
		}
	}
	return out
}
