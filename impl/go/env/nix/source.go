package nix

import (
	"context"
	"crypto/sha1"
	"encoding/hex"
	"encoding/json"
	"errors"
	"io"
	"net"
	"net/http"
	"net/url"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/lambda-run/Sting/env/nix/storepath"
	"github.com/lambda-run/Sting/env/store"
)

// PATH is the PATH of every process in an env sandbox (section 4.3).
const PATH = "/nix/profile/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin"

// hydraURL is the Hydra job prefix of `nix:<attr>` lookups (section 4.1).
const hydraURL = "https://hydra.nixos.org/job/nixpkgs/trunk/"

// maxRedirects is how many redirects a Hydra lookup follows.
const maxRedirects = 10

// Parallelism of narinfo requests and NAR downloads (HTTP/2 streams on
// one connection per host).
const (
	narinfoWorkers = 32
	narWorkers     = 16
)

// Config is what the Nix source takes from the configuration.
type Config struct {
	// Cache is env.nix_cache, as configured.
	Cache string
	// Keys is env.nix_keys.
	Keys []string
	// Arch is x86_64 or aarch64.
	Arch string
	// TTL is env.index_ttl: how long Hydra answers and nix-cache-info
	// are used without a request.
	TTL time.Duration
}

// Source fetches Nix store paths from a binary cache into a store.
type Source struct {
	st     *store.Store
	cache  string // as configured, for messages and the cache file name
	base   string // cache without trailing slashes, for URLs
	keys   Keys
	system string
	ttl    time.Duration
	client *http.Client
	warn   func(string)
	// hydraURL is the Hydra job prefix (tests point it elsewhere).
	hydraURL string

	infoOnce sync.Once
	infoErr  error
}

// NewSource returns the Nix source of a build. client nil means a client
// of its own (HTTP/2 when the server offers it). warn receives warning
// messages that the caller prints as `sting: env: <msg>`.
func NewSource(st *store.Store, cfg Config, client *http.Client, warn func(string)) (*Source, error) {
	keys, ok := ParseKeys(cfg.Keys)
	if !ok {
		return nil, errors.New("env.nix_keys: not <name>:<base64 of 32 bytes>")
	}
	if client == nil {
		client = NewClient()
	} else {
		// The caller's transport with the redirect limit of section 4.1.
		c := *client
		c.CheckRedirect = checkRedirect
		client = &c
	}
	s := &Source{
		st:     st,
		cache:  cfg.Cache,
		base:   strings.TrimRight(cfg.Cache, "/"),
		keys:   keys,
		system: cfg.Arch + "-linux",
		ttl:    cfg.TTL,
		client: client,
		warn:   warn,

		hydraURL: hydraURL,
	}
	return s, nil
}

func init() { store.RegisterSource("nix", refetch) }

// refetch writes the objects of a Nix package manifest into tier t again
// (section 2.8): the path's narinfo (cache/narinfo or the binary cache of
// the store's configuration) is verified, must name the manifest's NarHash
// and NarSize, and its NAR is fetched, verified and unpacked as in a build.
func refetch(st *store.Store, t store.Tier, _ *store.Env, pkg *store.Manifest) error {
	cfg := st.Options()
	warn := func(msg string) { os.Stderr.WriteString("sting: env: " + msg + "\n") }
	s, err := NewSource(st, Config{Cache: cfg.NixCache, Keys: cfg.NixKeys, TTL: time.Duration(cfg.IndexTTL) * time.Second}, nil, warn)
	if err != nil {
		return err
	}
	path := pkg.Get("path")
	if len(path) != 1 {
		return errors.New("package manifest without a path line")
	}
	base, ok := strings.CutPrefix(path[0], storepath.StoreDir+"/")
	if !ok || !storepath.ValidBase(base) {
		return errors.New(path[0] + ": not a store path")
	}
	ctx := context.Background()
	info, err := s.narinfo(ctx, base)
	if err != nil {
		return err
	}
	narhash, narsize := pkg.Get("narhash"), pkg.Get("narsize")
	if len(narhash) != 1 || len(narsize) != 1 || narhash[0] != info.NarHash || narsize[0] != strconv.FormatUint(info.NarSize, 10) {
		return errPath(base, "narinfo does not match the package manifest")
	}
	err = s.cacheInfo(ctx)
	if err != nil {
		return err
	}
	_, err = s.extract(ctx, t, info)
	return err
}

// NewClient is an HTTP client for caches and Hydra: HTTP/2 multiplexed
// over one connection per host, at most 10 redirects.
func NewClient() *http.Client {
	tr := &http.Transport{
		Proxy:               http.ProxyFromEnvironment,
		ForceAttemptHTTP2:   true,
		MaxIdleConnsPerHost: narWorkers + narinfoWorkers,
		IdleConnTimeout:     90 * time.Second,
		TLSHandshakeTimeout: 30 * time.Second,
		DialContext:         (&net.Dialer{Timeout: 30 * time.Second, KeepAlive: 30 * time.Second}).DialContext,
	}
	return &http.Client{
		Transport:     tr,
		CheckRedirect: checkRedirect,
	}
}

// checkRedirect follows at most maxRedirects redirects.
func checkRedirect(req *http.Request, via []*http.Request) error {
	if len(via) > maxRedirects {
		return errTooManyRedirects
	}
	return nil
}

var errTooManyRedirects = errors.New("too many redirects")

// httpStatus is a response status other than the ones a caller handles.
type httpStatus int

func (h httpStatus) Error() string { return "HTTP " + strconv.Itoa(int(h)) }

// urlError is `<url>: <error>`.
func urlError(u string, err error) error { return errors.New(u + ": " + errText(err)) }

// errText is the text of a transport error: `HTTP <status>`, `too many
// redirects`, or the system error without Go's request wrapping.
func errText(err error) string {
	var ue *url.Error
	if errors.As(err, &ue) {
		err = ue.Err
	}
	return err.Error()
}

// get performs a GET and returns the body of a 200 response; any other
// status is httpStatus (the body closed).
func (s *Source) get(ctx context.Context, u string, accept string) (io.ReadCloser, error) {
	req, err := http.NewRequestWithContext(ctx, http.MethodGet, u, nil)
	if err != nil {
		return nil, err
	}
	if accept != "" {
		req.Header.Set("Accept", accept)
	}
	resp, err := s.client.Do(req)
	if err != nil {
		return nil, err
	}
	if resp.StatusCode != http.StatusOK {
		resp.Body.Close()
		return nil, httpStatus(resp.StatusCode)
	}
	return resp.Body, nil
}

// getAll is get reading the whole (small) body.
func (s *Source) getAll(ctx context.Context, u string, accept string) ([]byte, error) {
	body, err := s.get(ctx, u, accept)
	if err != nil {
		return nil, err
	}
	defer body.Close()
	return io.ReadAll(body)
}

// cachePath is the path of a file under the disk tier's cache/.
func (s *Source) cachePath(rel string) string { return filepath.Join(s.st.CacheDir(), rel) }

// readMeta returns the `fetched` time of a .meta file.
func (s *Source) readMeta(rel string) (time.Time, bool) {
	data, err := os.ReadFile(s.cachePath(rel))
	if err != nil {
		return time.Time{}, false
	}
	for l := range strings.SplitSeq(string(data), "\n") {
		v, ok := strings.CutPrefix(l, "fetched ")
		if ok {
			n, err := strconv.ParseInt(v, 10, 64)
			if err == nil {
				return time.Unix(n, 0), true
			}
		}
	}
	return time.Time{}, false
}

func metaText(t time.Time) []byte { return []byte("fetched " + strconv.FormatInt(t.Unix(), 10) + "\n") }

// Age formats a duration as `<n>s`, `<n>m`, `<n>h` or `<n>d`, the largest
// unit with n ≥ 1 (section 3.2).
func Age(d time.Duration) string {
	sec := int64(d / time.Second)
	switch {
	case sec >= 86400:
		return strconv.FormatInt(sec/86400, 10) + "d"
	case sec >= 3600:
		return strconv.FormatInt(sec/3600, 10) + "h"
	case sec >= 60:
		return strconv.FormatInt(sec/60, 10) + "m"
	}
	if sec < 0 {
		sec = 0
	}
	return strconv.FormatInt(sec, 10) + "s"
}

// cached fetches a small document with the TTL rule of Hydra answers and
// nix-cache-info: a fresh cache file (fetched less than TTL ago) is used
// without a request; otherwise a GET, whose 200 body is checked by valid
// and then replaces the file and its .meta. A failed request with a
// cached copy warns `<url>: <error>; using the answer fetched <age> ago`
// and uses the copy. notFound, when non-nil, is returned for HTTP 404
// (the cached copy is not used then).
func (s *Source) cached(ctx context.Context, u, rel, metaRel, accept string, notFound error, valid func([]byte) error) ([]byte, error) {
	now := time.Now()
	fetched, haveMeta := s.readMeta(metaRel)
	old, oldErr := os.ReadFile(s.cachePath(rel))
	haveOld := haveMeta && oldErr == nil && valid(old) == nil
	if haveOld && now.Sub(fetched) < s.ttl {
		return old, nil
	}
	data, err := s.getAll(ctx, u, accept)
	var st httpStatus
	if err != nil && notFound != nil && errors.As(err, &st) && st == http.StatusNotFound {
		return nil, notFound
	}
	if err == nil {
		err = valid(data)
		if err != nil {
			return nil, err
		}
		err = s.st.WriteCache(rel, data)
		if err == nil {
			err = s.st.WriteCache(metaRel, metaText(now))
		}
		if err != nil {
			return nil, err
		}
		return data, nil
	}
	if ctx.Err() != nil {
		return nil, ctx.Err()
	}
	if haveOld {
		s.warn(u + ": " + errText(err) + "; using the answer fetched " + Age(now.Sub(fetched)) + " ago")
		return old, nil
	}
	return nil, urlError(u, err)
}

// cacheInfo checks the cache's nix-cache-info once per Source (section
// 4.2): its StoreDir must be /nix/store.
func (s *Source) cacheInfo(ctx context.Context) error {
	s.infoOnce.Do(func() {
		sum := sha1.Sum([]byte(s.cache))
		name := "nix-cache-info." + hex.EncodeToString(sum[:4])
		_, s.infoErr = s.cached(ctx, s.base+"/nix-cache-info", name, name+".meta", "", nil, func(b []byte) error {
			dir := ""
			for l := range strings.SplitSeq(string(b), "\n") {
				v, ok := strings.CutPrefix(l, "StoreDir: ")
				if ok {
					dir = v
				}
			}
			if dir != storepath.StoreDir {
				return errors.New(s.cache + `: StoreDir is "` + dir + `", not /nix/store`)
			}
			return nil
		})
	})
	return s.infoErr
}

// hydra resolves `nix:<attr>` to a store path base (section 4.1).
func (s *Source) lookupAttr(ctx context.Context, attr string) (string, error) {
	job := attr + "." + s.system
	missing := errors.New("nix:" + attr + ": no finished Hydra build of nixpkgs/trunk/" + job)
	rel := hydraRel(job)
	var base string
	_, err := s.cached(ctx, s.hydraURL+job+"/latest-finished", rel, rel+".meta", "application/json", missing, func(b []byte) error {
		var ok bool
		base, ok = hydraOut(b)
		if !ok {
			return missing
		}
		return nil
	})
	if err != nil {
		return "", err
	}
	return base, nil
}

// hydraRel is the cache file of a Hydra job's answer.
func hydraRel(job string) string { return "hydra/" + job + ".json" }

// hydraOut returns the store path base of a Hydra build's
// buildoutputs.out.path.
func hydraOut(b []byte) (string, bool) {
	var doc struct {
		BuildOutputs map[string]struct {
			Path string `json:"path"`
		} `json:"buildoutputs"`
	}
	err := json.Unmarshal(b, &doc)
	if err != nil {
		return "", false
	}
	base, ok := strings.CutPrefix(doc.BuildOutputs["out"].Path, storepath.StoreDir+"/")
	if !ok || !storepath.ValidBase(base) {
		return "", false
	}
	return base, true
}

// FreshHydra returns the store path `/nix/store/<base>` of the cached
// Hydra answer for `nix:<attr>` without network access; ok is false unless
// cache/hydra/<attr>.<system>.json and its .meta exist, the answer was
// fetched less than TTL ago and it names an out path (the freshness rule
// Resolve applies, section 2.6's `hydra` lines).
func (s *Source) FreshHydra(attr string) (string, bool) {
	rel := hydraRel(attr + "." + s.system)
	fetched, ok := s.readMeta(rel + ".meta")
	if !ok || time.Since(fetched) >= s.ttl {
		return "", false
	}
	data, err := os.ReadFile(s.cachePath(rel))
	if err != nil {
		return "", false
	}
	base, ok := hydraOut(data)
	if !ok {
		return "", false
	}
	return storepath.StoreDir + "/" + base, true
}

// narinfo returns the verified narinfo of base: from cache/narinfo when
// present, else from the cache, written to cache/narinfo once verified.
func (s *Source) narinfo(ctx context.Context, base string) (*NarInfo, error) {
	hash := storepath.HashPart(base)
	rel := "narinfo/" + hash + ".narinfo"
	data, err := os.ReadFile(s.cachePath(rel))
	fromCache := err == nil
	if !fromCache {
		err = s.cacheInfo(ctx)
		if err != nil {
			return nil, err
		}
		u := s.base + "/" + hash + ".narinfo"
		data, err = s.getAll(ctx, u, "")
		var st httpStatus
		if errors.As(err, &st) && st == http.StatusNotFound {
			return nil, errPath(base, "no narinfo in "+s.cache)
		}
		if err != nil {
			if ctx.Err() != nil {
				return nil, ctx.Err()
			}
			return nil, urlError(u, err)
		}
	}
	info, err := s.verify(data, base)
	if err != nil {
		return nil, err
	}
	if !fromCache {
		err = s.st.WriteCache(rel, data)
		if err != nil {
			return nil, err
		}
	}
	return info, nil
}

// verify parses and verifies narinfo text (section 4.2).
func (s *Source) verify(data []byte, base string) (*NarInfo, error) {
	info, err := ParseNarInfo(data, base)
	if err != nil {
		return nil, errPath(base, "corrupt narinfo ("+err.Error()+")")
	}
	if !info.Verify(s.keys) {
		return nil, errPath(base, "no valid signature from a trusted key")
	}
	if !SupportedCompression(info.Compression) {
		return nil, errPath(base, `unsupported compression "`+info.Compression+`"`)
	}
	return info, nil
}
