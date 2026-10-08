package alpine

import (
	"errors"
	"fmt"
	"io"
	"os"
	"strings"
	"sync/atomic"
	"time"

	"github.com/lambda-run/Sting/env/store"
)

// lastOptions are the options of the latest build or Ensure of this
// process: the repositories a missing object is re-fetched from.
var lastOptions atomic.Pointer[Options]

func init() { store.RegisterSource("alpine", refetch) }

// refetch writes an Alpine package's objects into tier t again: the
// package (by name, version and identity) is fetched from the first
// repository that lists it and verified as in spec/env.md 3.3.
func refetch(st *store.Store, t store.Tier, m *store.Manifest) error {
	opts := lastOptions.Load()
	one := func(k string) string {
		v := m.Get(k)
		if len(v) == 0 {
			return ""
		}
		return v[0]
	}
	info := PkgInfo{Name: one("name"), Version: one("version"), Arch: one("arch"), Identity: one("identity"), Index: m.Get("index")}
	if opts == nil {
		return fmt.Errorf("%s: no repositories to fetch it from", info.Label())
	}
	repos, _, _ := ExpandRepositories(opts.Repositories, opts.Mirror, opts.Alpine, opts.Arch)
	for _, r := range repos {
		s, err := RefreshIndex(st, r, opts.Arch, opts.IndexTTL, time.Now(), io.Discard)
		if err != nil {
			continue
		}
		text, err := s.Text()
		if err != nil || !indexHas(string(text), info.Name, info.Identity) {
			continue
		}
		u := r.PackageURL(opts.Arch, info.Name, info.Version)
		var body io.ReadCloser
		if r.Local() {
			body, err = os.Open(localPath(u))
		} else {
			body, err = fetch(u)
		}
		if err != nil {
			return fmt.Errorf("%s: %s: %s", info.Label(), u, requestError(err))
		}
		_, _, err = Extract(st, t, body, &info)
		body.Close()
		if err != nil {
			return fmt.Errorf("%s: %s", info.Label(), err)
		}
		return nil
	}
	return errors.New(info.Label() + ": no repository has it")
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
