package alpine

import (
	"bytes"
	"crypto/sha1"
	"crypto/sha256"
	"crypto/tls"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/url"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"syscall"
	"time"

	"github.com/lambda-run/Sting/env/store"
)

// httpClient multiplexes every request to a host over one HTTP/2
// connection (spec/env.md section 7) and follows at most 10 redirects
// (section 4.2).
var httpClient = &http.Client{
	Transport: &http.Transport{
		Proxy:               http.ProxyFromEnvironment,
		ForceAttemptHTTP2:   true,
		MaxConnsPerHost:     1,
		MaxIdleConnsPerHost: 1,
		IdleConnTimeout:     90 * time.Second,
		TLSHandshakeTimeout: 30 * time.Second,
		TLSClientConfig:     &tls.Config{},
		DialContext:         (&net.Dialer{Timeout: 30 * time.Second, KeepAlive: 30 * time.Second}).DialContext,
	},
	CheckRedirect: func(req *http.Request, via []*http.Request) error {
		if len(via) > 10 {
			return errTooManyRedirects
		}
		return nil
	},
}

// errTooManyRedirects is a download that was redirected more than 10 times.
var errTooManyRedirects = errors.New("too many redirects")

// sysError is the system error text of a failed request: the innermost
// error, as strerror would word it.
func sysError(err error) string {
	var errno syscall.Errno
	if errors.As(err, &errno) {
		return errno.Error()
	}
	var dns *net.DNSError
	if errors.As(err, &dns) {
		return dns.Err
	}
	var ne net.Error
	if errors.As(err, &ne) && ne.Timeout() {
		return syscall.ETIMEDOUT.Error()
	}
	var ue *url.Error
	if errors.As(err, &ue) {
		err = ue.Err
	}
	for {
		u := errors.Unwrap(err)
		if u == nil {
			return err.Error()
		}
		err = u
	}
}

// httpStatusError is a response other than the expected ones.
type httpStatusError struct{ code int }

func (e httpStatusError) Error() string { return "HTTP " + strconv.Itoa(e.code) }

// requestError words a failed request: "HTTP <status>", "too many
// redirects" or the system error.
func requestError(err error) string {
	var he httpStatusError
	if errors.As(err, &he) {
		return he.Error()
	}
	if errors.Is(err, errTooManyRedirects) {
		return errTooManyRedirects.Error()
	}
	return sysError(err)
}

// fetch GETs u and returns the open body (status 200).
func fetch(u string) (io.ReadCloser, error) {
	resp, err := httpClient.Get(u)
	if err != nil {
		return nil, err
	}
	if resp.StatusCode != http.StatusOK {
		resp.Body.Close()
		return nil, httpStatusError{resp.StatusCode}
	}
	return resp.Body, nil
}

// indexMeta is the .meta file next to a cached index.
type indexMeta struct {
	url, etag, lastModified string
	sha256                  string
	fetched                 int64
}

func (m indexMeta) encode() []byte {
	var b strings.Builder
	b.WriteString("url " + m.url + "\n")
	if m.etag != "" {
		b.WriteString("etag " + m.etag + "\n")
	}
	if m.lastModified != "" {
		b.WriteString("last-modified " + m.lastModified + "\n")
	}
	b.WriteString("sha256 " + m.sha256 + "\n")
	b.WriteString("fetched " + strconv.FormatInt(m.fetched, 10) + "\n")
	return []byte(b.String())
}

// parseMeta parses a .meta file: lines split at their first space,
// unknown keys ignored, a repeated key keeps its last value; ok needs a
// decimal fetched and a 64-character sha256.
func parseMeta(b []byte) (indexMeta, bool) {
	var m indexMeta
	fetched := ""
	for _, l := range strings.Split(string(b), "\n") {
		k, v, _ := strings.Cut(l, " ")
		switch k {
		case "url":
			m.url = v
		case "etag":
			m.etag = v
		case "last-modified":
			m.lastModified = v
		case "sha256":
			m.sha256 = v
		case "fetched":
			fetched = v
		}
	}
	if fetched == "" || strings.Trim(fetched, "0123456789") != "" {
		return m, false
	}
	n, err := strconv.ParseInt(fetched, 10, 64)
	if err != nil {
		return m, false
	}
	m.fetched = n
	return m, len(m.sha256) == 64
}

// IndexCacheName is cache/APKINDEX.<first 8 hex of SHA-1(url)>.tar.gz.
func IndexCacheName(indexURL string) string {
	s := sha1.Sum([]byte(indexURL))
	return "APKINDEX." + hex.EncodeToString(s[:4]) + ".tar.gz"
}

// fmtAge is "<n>s", "<n>m", "<n>h" or "<n>d".
func fmtAge(sec int64) string {
	switch {
	case sec >= 86400:
		return fmt.Sprintf("%dd", sec/86400)
	case sec >= 3600:
		return fmt.Sprintf("%dh", sec/3600)
	case sec >= 60:
		return fmt.Sprintf("%dm", sec/60)
	}
	if sec < 0 {
		sec = 0
	}
	return fmt.Sprintf("%ds", sec)
}

// IndexState is a repository index after its cache was brought up to date
// (spec/env.md section 7 step 1). The index is parsed only by Text.
type IndexState struct {
	URL        string // index url
	SHA256     string // of the verified index file (the resolve key's index line)
	Downloaded bool   // a 200 response replaced the cache
	Fresh      bool   // no request was needed
	path       string // the cached (or local) index file
	text       []byte // APKINDEX, when already verified
	keys       trustedKeys
}

// Text returns the verified APKINDEX text.
func (s *IndexState) Text() ([]byte, error) {
	if s.text != nil {
		return s.text, nil
	}
	b, err := os.ReadFile(s.path)
	if err != nil {
		return nil, fmt.Errorf("%s: %s", s.path, sysError(err))
	}
	text, err := VerifyIndex(bytes.NewReader(b), s.keys)
	if err != nil {
		return nil, fmt.Errorf("%s: %s", s.URL, err.Error())
	}
	s.text = text
	return text, nil
}

func sha256Hex(b []byte) string {
	s := sha256.Sum256(b)
	return hex.EncodeToString(s[:])
}

// RefreshIndex brings the index cache of repository r up to date (spec/env.md
// section 3.2) without parsing a fresh cached index. Warnings go to warn.
// Errors carry their full message.
func RefreshIndex(st *store.Store, r Repo, arch string, ttl int64, now time.Time, warn io.Writer) (*IndexState, error) {
	keys, err := Keys(arch)
	if err != nil {
		return nil, err
	}
	u := r.IndexURL(arch)
	s := &IndexState{URL: u, keys: keys}
	if r.Local() {
		s.path = localPath(u)
		b, err := os.ReadFile(s.path)
		if err != nil {
			return nil, fmt.Errorf("%s: %s", s.path, sysError(err))
		}
		s.text, err = VerifyIndex(bytes.NewReader(b), keys)
		if err != nil {
			return nil, fmt.Errorf("%s: %s", u, err.Error())
		}
		s.SHA256 = sha256Hex(b)
		return s, nil
	}
	dir := st.CacheDir()
	name := IndexCacheName(u)
	s.path = filepath.Join(dir, name)
	mb, merr := os.ReadFile(s.path + ".meta")
	meta, mok := parseMeta(mb)
	haveCache := merr == nil && mok && meta.url == u
	if haveCache {
		_, err = os.Stat(s.path)
		haveCache = err == nil
	}
	if haveCache && now.Unix()-meta.fetched < ttl {
		s.SHA256, s.Fresh = meta.sha256, true
		return s, nil
	}
	req, err := http.NewRequest(http.MethodGet, u, nil)
	if err != nil {
		return nil, fmt.Errorf("%s: %s", u, sysError(err))
	}
	if haveCache {
		if meta.etag != "" {
			req.Header.Set("If-None-Match", meta.etag)
		}
		if meta.lastModified != "" {
			req.Header.Set("If-Modified-Since", meta.lastModified)
		}
	}
	var body []byte
	resp, err := httpClient.Do(req)
	if err == nil {
		switch {
		case resp.StatusCode == http.StatusNotModified && haveCache:
		case resp.StatusCode == http.StatusOK:
			body, err = io.ReadAll(resp.Body)
		default:
			err = httpStatusError{resp.StatusCode}
		}
		resp.Body.Close()
	}
	if err != nil {
		if !haveCache {
			return nil, fmt.Errorf("%s: %s", u, requestError(err))
		}
		fmt.Fprintf(warn, "sting: env: %s: %s; using the index fetched %s ago\n", u, requestError(err), fmtAge(now.Unix()-meta.fetched))
		s.SHA256 = meta.sha256
		return s, nil
	}
	if body == nil {
		meta.fetched = now.Unix()
		err = st.WriteCache(name+".meta", meta.encode())
		if err != nil {
			return nil, err
		}
		s.SHA256 = meta.sha256
		return s, nil
	}
	s.text, err = VerifyIndex(bytes.NewReader(body), keys)
	if err != nil {
		return nil, fmt.Errorf("%s: %s", u, err.Error())
	}
	s.SHA256 = sha256Hex(body)
	nm := indexMeta{url: u, etag: resp.Header.Get("ETag"), lastModified: resp.Header.Get("Last-Modified"), sha256: s.SHA256, fetched: now.Unix()}
	err = st.WriteCache(name, body)
	if err == nil {
		err = st.WriteCache(name+".meta", nm.encode())
	}
	if err != nil {
		return nil, err
	}
	s.Downloaded = true
	return s, nil
}
