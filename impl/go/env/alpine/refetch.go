package alpine

import (
	"errors"
	"fmt"
	"io"
	"os"
	"strings"
	"time"

	"github.com/lambda-run/Sting/env/store"
)

func init() { store.RegisterSource("alpine", refetch) }

// refetch writes an Alpine package's objects into tier t again (spec/env.md
// 2.8): the package is fetched by name, version and identity from the
// repositories of e's repository lines, local ones first, then by index,
// as apk_db_select_repo, and verified as in section 3.
func refetch(st *store.Store, t store.Tier, e *store.Env, m *store.Manifest) error {
	one := func(k string) string {
		v := m.Get(k)
		if len(v) == 0 {
			return ""
		}
		return v[0]
	}
	info := PkgInfo{Name: one("name"), Version: one("version"), Arch: one("arch"), Identity: one("identity"), Index: m.Get("index")}
	label := info.Label()
	_, ok := ParseIdentity(info.Identity)
	if !ok {
		return errors.New(label + ": identity mismatch")
	}
	var repos []Repo
	for _, r := range e.Repos {
		tag := r.Tag
		if tag == "-" {
			tag = ""
		}
		repos = append(repos, Repo{Tag: tag, Type: r.Type, URL: r.URL})
	}
	now := time.Now()
	ttl := int64(st.Options().IndexTTL)
	for _, local := range []bool{true, false} {
		for _, r := range repos {
			if r.Local() != local {
				continue
			}
			s, err := RefreshIndex(st, r, e.Arch, ttl, now, io.Discard)
			if err != nil {
				continue
			}
			text, err := s.Text()
			if err != nil || !indexHas(string(text), info.Name, info.Identity) {
				continue
			}
			u := r.PackageURL(info.Arch, info.Name, info.Version)
			var body io.ReadCloser
			if local {
				path := localPath(u)
				body, err = os.Open(path)
				if err != nil {
					return fmt.Errorf("%s: %s", path, sysError(err))
				}
			} else {
				body, err = fetch(u)
				if err != nil {
					return fmt.Errorf("%s: %s: %s", label, u, requestError(err))
				}
			}
			src := &errReader{r: body}
			_, _, err = Extract(st, t, src, &info)
			body.Close()
			if err != nil {
				if src.err != nil && !isPkgError(err) {
					if local {
						return fmt.Errorf("%s: %s", localPath(u), sysError(src.err))
					}
					return fmt.Errorf("%s: %s: %s", label, u, requestError(src.err))
				}
				return fmt.Errorf("%s: %s", label, err)
			}
			return nil
		}
	}
	return errors.New(label + ": no repository has it")
}

// indexHas reports whether APKINDEX text has a record P:name with C:id.
func indexHas(text, name, id string) bool {
	for _, rec := range strings.Split(text, "\n\n") {
		if strings.Contains("\n"+rec+"\n", "\nP:"+name+"\n") && strings.Contains("\n"+rec+"\n", "\nC:"+id+"\n") {
			return true
		}
	}
	return false
}

// errReader records the first read error other than io.EOF.
type errReader struct {
	r   io.Reader
	err error
}

func (e *errReader) Read(p []byte) (int, error) {
	n, err := e.r.Read(p)
	if err != nil && err != io.EOF && e.err == nil {
		e.err = err
	}
	return n, err
}
