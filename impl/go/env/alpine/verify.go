package alpine

import (
	"crypto"
	"crypto/rsa"
	"crypto/sha1"
	"crypto/sha256"
	"crypto/sha512"
	"crypto/x509"
	"encoding/pem"
	"errors"
	"fmt"
	"hash"
	"io"
	"io/fs"
	"strings"
	"sync"

	"github.com/lambda-run/Sting/spec"
)

// trustedKeys are the embedded Alpine keys of one arch, by file name.
type trustedKeys map[string]*rsa.PublicKey

var (
	keysMu    sync.Mutex
	keysByArc = map[string]trustedKeys{}
)

// Keys returns the trusted keys of arch (spec/keys/alpine/<arch>/).
func Keys(arch string) (trustedKeys, error) {
	keysMu.Lock()
	defer keysMu.Unlock()
	k, ok := keysByArc[arch]
	if ok {
		return k, nil
	}
	dir := "keys/alpine/" + arch
	ents, err := fs.ReadDir(spec.AlpineKeys, dir)
	if err != nil {
		return nil, err
	}
	k = trustedKeys{}
	for _, e := range ents {
		b, err := fs.ReadFile(spec.AlpineKeys, dir+"/"+e.Name())
		if err != nil {
			return nil, err
		}
		blk, _ := pem.Decode(b)
		if blk == nil {
			return nil, fmt.Errorf("%s: not a PEM key", e.Name())
		}
		pub, err := x509.ParsePKIXPublicKey(blk.Bytes)
		if err != nil {
			return nil, fmt.Errorf("%s: %v", e.Name(), err)
		}
		rk, ok := pub.(*rsa.PublicKey)
		if !ok {
			return nil, fmt.Errorf("%s: not an RSA key", e.Name())
		}
		k[e.Name()] = rk
	}
	keysByArc[arch] = k
	return k, nil
}

// KeyFiles returns the embedded key files of arch, name to content, for
// etc/apk/keys (spec/env.md section 3.7).
func KeyFiles(arch string) (names []string, contents map[string][]byte, err error) {
	dir := "keys/alpine/" + arch
	ents, err := fs.ReadDir(spec.AlpineKeys, dir)
	if err != nil {
		return nil, nil, err
	}
	contents = map[string][]byte{}
	for _, e := range ents {
		b, err := fs.ReadFile(spec.AlpineKeys, dir+"/"+e.Name())
		if err != nil {
			return nil, nil, err
		}
		names = append(names, e.Name())
		contents[e.Name()] = b
	}
	return names, contents, nil
}

// sigTypes is apk's signature type order (AT/src/extract_v2.c).
var sigTypes = []struct {
	name string
	hash crypto.Hash
}{
	{"RSA512", crypto.SHA512},
	{"RSA256", crypto.SHA256},
	{"RSA", crypto.SHA1},
}

func newHash(h crypto.Hash) hash.Hash {
	switch h {
	case crypto.SHA512:
		return sha512.New()
	case crypto.SHA256:
		return sha256.New()
	}
	return sha1.New()
}

// IndexError is an index verification failure; Error is the message
// after "<url>: ".
type indexError struct{ msg string }

func (e indexError) Error() string { return e.msg }

func corruptIndex(detail string) error {
	return indexError{"corrupt index (" + detail + ")"}
}

func indexDecodeError(err error) error {
	d, ok := gzipDetail(err)
	if ok {
		return corruptIndex(d)
	}
	if err == errTarFormat || err == errNameTooLong {
		return corruptIndex(err.Error())
	}
	return err
}

// VerifyIndex checks a signed APKINDEX.tar.gz (spec/env.md section 3.2)
// and returns the APKINDEX text. Errors are the messages after "<url>: ".
func VerifyIndex(r io.Reader, keys trustedKeys) ([]byte, error) {
	m := newMembers(r)
	ok, err := m.next(nil)
	if err != nil {
		return nil, indexDecodeError(err)
	}
	_ = ok
	type sig struct {
		typ  int
		key  string
		data []byte
	}
	var sigs []sig
	tr := newTarReader(m)
	for {
		e, err := tr.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			return nil, indexDecodeError(err)
		}
		name := strings.TrimSuffix(e.Name, "/")
		if !strings.HasPrefix(name, ".SIGN.") || e.Size > 65536 {
			continue
		}
		rest := name[6:]
		for i, st := range sigTypes {
			if strings.HasPrefix(rest, st.name+".") {
				key := rest[len(st.name)+1:]
				if keys[key] == nil {
					break
				}
				data, err := io.ReadAll(tr)
				if err != nil {
					return nil, indexDecodeError(err)
				}
				sigs = append(sigs, sig{i, key, data})
				break
			}
		}
	}
	var chosen *sig
	for t := range sigTypes {
		for i := range sigs {
			if sigs[i].typ == t {
				chosen = &sigs[i]
				break
			}
		}
		if chosen != nil {
			break
		}
	}
	h := sha1.New()
	if chosen != nil {
		h = newHash(sigTypes[chosen.typ].hash)
	}
	ok, err = m.next(h)
	if err != nil {
		return nil, indexDecodeError(err)
	}
	if !ok {
		return nil, corruptIndex("expected 2 gzip members, found 1")
	}
	var text []byte
	found := false
	tr = newTarReader(m)
	for {
		e, err := tr.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			return nil, indexDecodeError(err)
		}
		if strings.HasPrefix(e.Name, ".") {
			return nil, corruptIndex("dot entry in index")
		}
		if e.Name == "APKINDEX" && e.Type == tarReg {
			text, err = io.ReadAll(tr)
			if err != nil {
				return nil, indexDecodeError(err)
			}
			found = true
		}
	}
	// The rest of member 2 (zero padding the tar did not need).
	_, err = io.Copy(io.Discard, m)
	if err != nil {
		return nil, indexDecodeError(err)
	}
	digest := h.Sum(nil)
	n, err := m.drain()
	if err != nil {
		return nil, indexDecodeError(err)
	}
	if n != 2 {
		return nil, corruptIndex(fmt.Sprintf("expected 2 gzip members, found %d", n))
	}
	if !found {
		return nil, corruptIndex("no APKINDEX")
	}
	if chosen == nil {
		return nil, indexError{"no signature by a trusted key"}
	}
	err = rsa.VerifyPKCS1v15(keys[chosen.key], sigTypes[chosen.typ].hash, digest, chosen.data)
	if err != nil {
		return nil, indexError{"signature does not verify"}
	}
	return text, nil
}

// isIndexError reports whether err is a verification failure (as opposed
// to an I/O error of the reader).
func isIndexError(err error) bool {
	var ie indexError
	return errors.As(err, &ie)
}
