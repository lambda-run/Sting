package alpine

import (
	"bufio"
	"bytes"
	"crypto/sha1"
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"errors"
	"fmt"
	"hash"
	"io"
	"strconv"
	"strings"

	"github.com/lambda-run/Sting/env/store"
)

// ScriptTypes is apk's script type order (AT/src/package.c:383-405).
var ScriptTypes = []string{"pre-install", "post-install", "pre-deinstall", "post-deinstall", "pre-upgrade", "post-upgrade", "trigger"}

const maxScript = 262144

// Identity is a decoded C: value: the raw digest and whether it is SHA-1.
type Identity struct {
	Sum  []byte
	SHA1 bool
}

// Hex is the identity as lowercase hex (keys/apk-<hex>).
func (id Identity) Hex() string { return hex.EncodeToString(id.Sum) }

// ParseIdentity decodes an index C: value (Q1/Q2 base64, X1/X2 hex),
// as apk_blob_pull_digest does.
func ParseIdentity(c string) (Identity, bool) {
	if len(c) < 2 {
		return Identity{}, false
	}
	var size int
	switch c[1] {
	case '1':
		size = 20
	case '2':
		size = 32
	default:
		return Identity{}, false
	}
	var sum []byte
	var err error
	switch c[0] {
	case 'Q':
		sum, err = base64.StdEncoding.DecodeString(c[2:])
	case 'X':
		sum, err = hex.DecodeString(c[2:])
	default:
		return Identity{}, false
	}
	if err != nil || len(sum) != size {
		return Identity{}, false
	}
	return Identity{Sum: sum, SHA1: size == 20}, true
}

// PkgInfo is what an Alpine package manifest needs from the index.
type PkgInfo struct {
	Name, Version, Arch string
	Identity            string   // the C: value
	Index               []string // the record's lines, in order
}

// Label is <name>-<version>.
func (p *PkgInfo) Label() string { return p.Name + "-" + p.Version }

// pkgError is a package verification failure: "<P>-<V>: <msg>".
type pkgError struct{ msg string }

func (e pkgError) Error() string { return e.msg }

func corruptPkg(detail string) error { return pkgError{"corrupt package (" + detail + ")"} }

func pkgDecodeError(err error) error {
	d, ok := gzipDetail(err)
	if ok {
		return corruptPkg(d)
	}
	if err == errTarFormat || err == errNameTooLong {
		return corruptPkg(err.Error())
	}
	return err
}

// ExtractStats counts what extraction did.
type ExtractStats struct {
	Files      int
	NewObjects int
	Written    int64
}

type pkgFile struct {
	mode uint32
	size int64
	sum  [32]byte
	sha1 string
}

// Extract verifies a package stream (spec/env.md section 3.3) and writes
// its files as objects into tier t, returning its package manifest (3.4).
// Errors are the messages after "<P>-<V>: ".
func Extract(st *store.Store, t store.Tier, r io.Reader, p *PkgInfo) (*store.Manifest, ExtractStats, error) {
	var stats ExtractStats
	id, ok := ParseIdentity(p.Identity)
	if !ok {
		return nil, stats, pkgError{"identity mismatch"}
	}
	batch := st.Batch(t)
	defer batch.Abort() // no-op after Commit
	m := newMembers(r)
	_, err := m.next(nil)
	if err != nil {
		return nil, stats, pkgDecodeError(err)
	}
	_, err = io.Copy(io.Discard, m)
	if err != nil {
		return nil, stats, pkgDecodeError(err)
	}
	var ih hash.Hash = sha256.New()
	if id.SHA1 {
		ih = sha1.New()
	}
	ok, err = m.next(ih)
	if err != nil {
		return nil, stats, pkgDecodeError(err)
	}
	if !ok {
		return nil, stats, corruptPkg("expected 3 gzip members, found 1")
	}
	man := &store.Manifest{Kind: "pkg"}
	meta := func(k string, f ...string) { man.Meta = append(man.Meta, store.Meta{Key: k, Fields: f}) }
	var pkginfo []byte
	havePkginfo := false
	scripts := map[string][]byte{}
	tr := newTarReader(m)
	for {
		e, err := tr.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			return nil, stats, pkgDecodeError(err)
		}
		name := e.Name
		if name == "" || name[0] != '.' || strings.Contains(name, "/") {
			return nil, stats, corruptPkg("data entry in control member")
		}
		switch {
		case name == ".PKGINFO":
			pkginfo, err = io.ReadAll(tr)
			if err != nil {
				return nil, stats, pkgDecodeError(err)
			}
			havePkginfo = true
		case name == ".INSTALL":
			return nil, stats, corruptPkg(".INSTALL is not supported")
		default:
			for _, typ := range ScriptTypes {
				if name[1:] == typ {
					if e.Size > maxScript {
						return nil, stats, corruptPkg("script larger than 262144 bytes")
					}
					b, err := io.ReadAll(tr)
					if err != nil {
						return nil, stats, pkgDecodeError(err)
					}
					scripts[typ] = b
				}
			}
		}
	}
	_, err = io.Copy(io.Discard, m)
	if err != nil {
		return nil, stats, pkgDecodeError(err)
	}
	if !bytes.Equal(ih.Sum(nil), id.Sum) {
		return nil, stats, pkgError{"identity mismatch"}
	}
	if !havePkginfo {
		return nil, stats, corruptPkg("no .PKGINFO")
	}
	var datahash []byte
	var infoLines []string
	sc := bufio.NewScanner(bytes.NewReader(pkginfo))
	sc.Buffer(nil, len(pkginfo)+1)
	for sc.Scan() {
		line := sc.Text()
		if line == "" || line[0] == '#' {
			continue
		}
		k, v, ok := strings.Cut(line, " = ")
		if !ok {
			continue
		}
		switch k {
		case "replaces", "replaces_priority", "triggers":
			infoLines = append(infoLines, line)
		case "datahash":
			d, err := hex.DecodeString(v[:min(len(v), 64)])
			if err == nil && len(d) == 32 {
				datahash = d
			}
		}
	}
	if datahash == nil {
		return nil, stats, corruptPkg("no datahash")
	}
	meta("source", "alpine")
	meta("name", p.Name)
	meta("version", p.Version)
	meta("arch", p.Arch)
	meta("identity", p.Identity)
	meta("datahash", hex.EncodeToString(datahash))
	for _, l := range p.Index {
		meta("index", l)
	}
	for _, l := range infoLines {
		meta("pkginfo", l)
	}
	for _, typ := range ScriptTypes {
		b, ok := scripts[typ]
		if !ok {
			continue
		}
		obj, err := batch.PutObject(bytes.NewReader(b), 0755)
		if err != nil {
			return nil, stats, err
		}
		meta("script", typ, hex.EncodeToString(obj.Sum[:]), fmt.Sprint(obj.Size))
	}

	dh := sha256.New()
	ok, err = m.next(dh)
	if err != nil {
		return nil, stats, pkgDecodeError(err)
	}
	if !ok {
		return nil, stats, corruptPkg("expected 3 gzip members, found 2")
	}
	files := map[string]*pkgFile{}
	entries := map[string]int{}
	add := func(e store.Entry) {
		i, ok := entries[e.Path]
		if ok {
			man.Entries[i] = e
			return
		}
		entries[e.Path] = len(man.Entries)
		man.Entries = append(man.Entries, e)
	}
	tr = newTarReader(m)
	s1 := sha1.New()
	for {
		e, err := tr.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			return nil, stats, pkgDecodeError(err)
		}
		if e.Name != "" && e.Name[0] == '.' {
			continue
		}
		path := strings.TrimRight(e.Name, "/")
		if maliciousPath(path) {
			return nil, stats, corruptPkg(path + ": invalid path")
		}
		switch e.Type {
		case tarDir:
			add(store.Entry{Type: 'd', Mode: e.Mode, Path: path})
			meta("tar", "d", e.Uname, e.Gname, strconv.FormatInt(e.UID, 10), strconv.FormatInt(e.GID, 10), "-", path)
		case tarReg:
			s1.Reset()
			var src io.Reader = tr
			if e.SHA1 == nil {
				src = io.TeeReader(tr, s1)
			}
			obj, err := batch.PutObject(src, e.Mode)
			if err != nil {
				return nil, stats, pkgDecodeError(err)
			}
			stats.Files++
			sum := e.SHA1
			if sum == nil {
				sum = s1.Sum(nil)
			}
			f := &pkgFile{mode: e.Mode, size: obj.Size, sum: obj.Sum, sha1: hex.EncodeToString(sum)}
			files[path] = f
			add(store.Entry{Type: 'f', Mode: e.Mode, Size: obj.Size, Sum: obj.Sum, Path: path})
			meta("tar", "f", e.Uname, e.Gname, strconv.FormatInt(e.UID, 10), strconv.FormatInt(e.GID, 10), f.sha1, path)
		case tarLink:
			f := files[strings.TrimRight(e.Link, "/")]
			if f == nil {
				return nil, stats, corruptPkg(path + ": hardlink to a missing entry")
			}
			files[path] = f
			stats.Files++
			add(store.Entry{Type: 'f', Mode: f.mode, Size: f.size, Sum: f.sum, Path: path})
			meta("tar", "h", e.Uname, e.Gname, strconv.FormatInt(e.UID, 10), strconv.FormatInt(e.GID, 10), f.sha1, path)
		case tarSymlink:
			if e.Link == "" {
				return nil, stats, corruptPkg(path + ": empty symlink target")
			}
			sum := e.SHA1
			if sum == nil {
				s := sha1.Sum([]byte(e.Link))
				sum = s[:]
			}
			add(store.Entry{Type: 'l', Mode: 0777, Path: path, Target: e.Link})
			meta("tar", "l", e.Uname, e.Gname, strconv.FormatInt(e.UID, 10), strconv.FormatInt(e.GID, 10), hex.EncodeToString(sum), path)
		}
	}
	_, err = io.Copy(io.Discard, m)
	if err != nil {
		return nil, stats, pkgDecodeError(err)
	}
	got := dh.Sum(nil)
	n, err := m.drain()
	if err != nil {
		return nil, stats, pkgDecodeError(err)
	}
	if n != 3 {
		return nil, stats, corruptPkg(fmt.Sprintf("expected 3 gzip members, found %d", n))
	}
	if !bytes.Equal(got, datahash) {
		return nil, stats, pkgError{"datahash mismatch"}
	}
	// Every check passed: publish the package's objects with one syncfs
	// in the disk tier (spec/env.md 2.7); the caller publishes the
	// manifest afterwards.
	n, written, err := batch.Commit()
	if err != nil {
		return nil, stats, err
	}
	stats.NewObjects += n
	stats.Written += written
	return man, stats, nil
}

// isPkgError reports whether err is a verification failure.
func isPkgError(err error) bool {
	var pe pkgError
	return errors.As(err, &pe)
}
