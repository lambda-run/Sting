package store

import (
	"bufio"
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"fmt"
	"hash"
	"io"
	"io/fs"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"syscall"
)

// Tier is a store tier: Disk (persistent) or RAM (tmpfs).
type Tier uint8

// Tiers.
const (
	Disk Tier = iota
	RAM
)

func (t Tier) String() string {
	if t == RAM {
		return "ram"
	}
	return "disk"
}

// Options are the [env] values the store uses (spec/env.md section 2).
type Options struct {
	Store              string // "ram" or "disk"
	RAMStoreMaxBytes   int64  // env.ram_store_max: bytes, or
	RAMStoreMaxPercent int    // a percentage of MemTotal
	Keep               int    // generations per ref kept by gc
	IndexTTL           int    // seconds a cache/ entry is kept by gc
	NixCache           string // for re-fetching Nix paths
	NixKeys            []string
}

// Store is an open store: the disk tier and, with env.store = "ram" and a
// usable tmpfs, the RAM tier.
type Store struct {
	opts     Options
	root     [2]string // "" for an absent RAM tier
	objfd    [2]int    // objects/ directory fds (-1 when absent)
	lockf    [2]*os.File
	lockMu   sync.Mutex
	lockN    int
	ramMax   int64 // env.ram_store_max resolved against MemTotal
	wb       writeBehind
	rootsMu  sync.Mutex
	roots    map[string]int // temp root path -> users in this process
	fitMu    sync.Mutex
	group    groupCommit // shared syncfs of disk-tier object writes
	crossDev bool        // tier objects live on different devices
}

var diskDirs = []string{"objects", "pkgs", "trees", "envs", "refs", "keys", "cache", "logs", "roots", "tmp"}
var ramDirs = []string{"objects", "trees", "roots", "tmp"}

var noticeOnce sync.Once

// DiskDir returns the disk tier's absolute directory:
// $XDG_CACHE_HOME/sting/store, $HOME/.cache/sting/store when
// XDG_CACHE_HOME is unset, empty or relative.
func DiskDir() (string, error) {
	c := os.Getenv("XDG_CACHE_HOME")
	if c == "" || !filepath.IsAbs(c) {
		h := os.Getenv("HOME")
		if h == "" {
			return "", errors.New("$HOME is not set")
		}
		c = filepath.Join(h, ".cache")
	}
	return filepath.Abs(filepath.Join(c, "sting", "store"))
}

// RAMName is <D> of spec/env.md section 2.1: the first 16 lowercase hex
// digits of the SHA-256 of the disk tier's absolute path, so a RAM tier
// caches exactly one disk tier.
func RAMName(diskDir string) string {
	return ID([]byte(diskDir))[:16]
}

func isTmpfs(path string) bool {
	var st syscall.Statfs_t
	err := syscall.Statfs(path, &st)
	return err == nil && uint32(st.Type) == tmpfsMagic
}

// shmDir is /dev/shm (tests point it at a private directory).
var shmDir = "/dev/shm"

// RAMDir returns the RAM tier's directory for the disk tier diskDir, or
// "" with the two reasons of spec/env.md section 2.1 why neither location
// is usable.
func RAMDir(diskDir string) (dir, whyRun, whyShm string) {
	name := RAMName(diskDir)
	r := os.Getenv("XDG_RUNTIME_DIR")
	switch {
	case r == "":
		whyRun = "is not set"
	case !filepath.IsAbs(r):
		whyRun = "is not absolute"
	default:
		fi, err := os.Stat(r)
		switch {
		case err != nil || !fi.IsDir():
			whyRun = "is not a directory"
		case !isTmpfs(r):
			whyRun = "is not a tmpfs"
		default:
			return filepath.Join(r, "sting", name), "", ""
		}
	}
	if !isTmpfs(shmDir) {
		return "", whyRun, "is not a tmpfs"
	}
	d := filepath.Join(shmDir, "sting-"+strconv.Itoa(os.Geteuid()))
	err := os.Mkdir(d, 0700)
	if err != nil && !errors.Is(err, fs.ErrExist) {
		return "", whyRun, "is not usable"
	}
	var st syscall.Stat_t
	err = syscall.Lstat(d, &st)
	if err != nil || st.Mode&syscall.S_IFMT != syscall.S_IFDIR || int(st.Uid) != os.Geteuid() || st.Mode&07777 != 0700 {
		return "", whyRun, "is not usable"
	}
	return filepath.Join(d, name), whyRun, ""
}

// MemTotal returns MemTotal of /proc/meminfo in bytes.
func MemTotal() (int64, error) {
	f, err := os.Open("/proc/meminfo")
	if err != nil {
		return 0, err
	}
	defer f.Close()
	sc := bufio.NewScanner(f)
	for sc.Scan() {
		v, ok := strings.CutPrefix(sc.Text(), "MemTotal:")
		if !ok {
			continue
		}
		kb, err := strconv.ParseInt(strings.TrimSuffix(strings.TrimSpace(v), " kB"), 10, 64)
		if err != nil {
			break
		}
		return kb * 1024, nil
	}
	return 0, errors.New("/proc/meminfo has no MemTotal")
}

// Open opens (creating as needed) the store's tiers. With Store = "ram"
// and no usable tmpfs it prints the notice of spec/env.md section 2.1 on
// warn, once per process.
func Open(o Options, warn io.Writer) (*Store, error) {
	s := &Store{opts: o, objfd: [2]int{-1, -1}, roots: map[string]int{}}
	d, err := DiskDir()
	if err != nil {
		return nil, err
	}
	s.root[Disk] = d
	if o.Store != "disk" {
		r, whyRun, whyShm := RAMDir(d)
		if r == "" {
			noticeOnce.Do(func() {
				fmt.Fprintf(warn, "sting: env: no tmpfs for the RAM store ($XDG_RUNTIME_DIR %s, /dev/shm %s); using the disk store\n", whyRun, whyShm)
			})
		}
		s.root[RAM] = r
	}
	if s.root[RAM] != "" {
		s.ramMax = o.RAMStoreMaxBytes
		if o.RAMStoreMaxPercent != 0 {
			mt, err := MemTotal()
			if err != nil {
				return nil, err
			}
			s.ramMax = mt * int64(o.RAMStoreMaxPercent) / 100
		}
	}
	for t := Disk; t <= RAM; t++ {
		if s.root[t] == "" {
			continue
		}
		err := s.openTier(t)
		if err != nil {
			s.closeFds()
			return nil, err
		}
	}
	if s.root[RAM] != "" {
		var disk, ram syscall.Stat_t
		if syscall.Fstat(s.objfd[Disk], &disk) == nil && syscall.Fstat(s.objfd[RAM], &ram) == nil {
			s.crossDev = disk.Dev != ram.Dev
		}
		err := s.writeDiskFile()
		if err != nil {
			s.closeFds()
			return nil, err
		}
		s.sweepSiblings()
	}
	s.wb.init(s)
	return s, nil
}

func (s *Store) openTier(t Tier) error {
	r := s.root[t]
	err := os.MkdirAll(r, 0700)
	if err != nil {
		return err
	}
	dirs := diskDirs
	if t == RAM {
		dirs = ramDirs
	}
	for _, d := range dirs {
		err := os.Mkdir(filepath.Join(r, d), 0700)
		if err != nil && !errors.Is(err, fs.ErrExist) {
			return err
		}
	}
	f, err := os.OpenFile(filepath.Join(r, "lock"), os.O_RDWR|os.O_CREATE, 0600)
	if err != nil {
		return err
	}
	s.lockf[t] = f
	fd, err := syscall.Open(filepath.Join(r, "objects"), syscall.O_RDONLY|syscall.O_DIRECTORY|syscall.O_CLOEXEC, 0)
	if err != nil {
		return &os.PathError{Op: "open", Path: filepath.Join(r, "objects"), Err: err}
	}
	s.objfd[t] = fd
	return nil
}

func (s *Store) closeFds() {
	for t := range s.objfd {
		if s.objfd[t] >= 0 {
			syscall.Close(s.objfd[t])
			s.objfd[t] = -1
		}
		if s.lockf[t] != nil {
			s.lockf[t].Close()
			s.lockf[t] = nil
		}
	}
}

// Close waits for the write-behind queue and releases the store. A
// process must call it before exiting (spec/env.md section 2.8).
func (s *Store) Close() error {
	_, _, err := s.Flush()
	s.wb.stop()
	s.closeFds()
	return err
}

// HasRAM reports whether the RAM tier is in use.
func (s *Store) HasRAM() bool { return s.root[RAM] != "" }

// Root returns a tier's directory ("" for an absent RAM tier).
func (s *Store) Root(t Tier) string { return s.root[t] }

// WriteTier is the tier new objects go to: RAM when present, else disk.
func (s *Store) WriteTier() Tier {
	if s.HasRAM() {
		return RAM
	}
	return Disk
}

// Begin takes the shared store lock of every tier (refcounted within the
// process); hold it across a multi-step publish so gc cannot sweep what is
// not yet referenced. End releases it.
func (s *Store) Begin() {
	s.lockMu.Lock()
	defer s.lockMu.Unlock()
	if s.lockN == 0 {
		for _, f := range s.lockf {
			if f != nil {
				_ = retryEINTR(func() error { return syscall.Flock(int(f.Fd()), syscall.LOCK_SH) })
			}
		}
	}
	s.lockN++
}

// CacheDir is the disk tier's cache/ directory.
func (s *Store) CacheDir() string { return filepath.Join(s.root[Disk], "cache") }

// Options returns the options the store was opened with.
func (s *Store) Options() Options { return s.opts }

// WriteCache writes cache/<rel> through tmp/ (fsync, then an atomic
// rename that replaces an older version); missing parents are created.
func (s *Store) WriteCache(rel string, data []byte) error {
	clean := filepath.Clean(rel)
	if rel == "" || filepath.IsAbs(rel) || clean != rel || strings.HasPrefix(clean, "..") {
		return errors.New("invalid cache path " + strconv.Quote(rel))
	}
	err := os.MkdirAll(filepath.Join(s.root[Disk], "cache", filepath.Dir(rel)), 0700)
	if err != nil {
		return err
	}
	s.Begin()
	defer s.End()
	_, err = s.writeText(filepath.Join("cache", rel), data, true)
	return err
}

// End releases what Begin took.
func (s *Store) End() {
	s.lockMu.Lock()
	defer s.lockMu.Unlock()
	s.lockN--
	if s.lockN == 0 {
		for _, f := range s.lockf {
			if f != nil {
				_ = syscall.Flock(int(f.Fd()), syscall.LOCK_UN)
			}
		}
	}
}

// TempPath returns a fresh (not created) staging path in a tier's tmp/:
// "<tier>/tmp/<pid>-<starttime>-<16 random hex>[-<purpose>]".
func (s *Store) TempPath(t Tier, purpose string) string {
	return filepath.Join(s.root[t], "tmp", tmpName(purpose))
}

// LogPath is logs/<env id>.log in the disk tier.
func (s *Store) LogPath(envID string) string {
	return filepath.Join(s.root[Disk], "logs", envID+".log")
}

// PublishLog moves a file written in the disk tier's tmp/ (TempPath(Disk,
// "log")) to logs/<env id>.log; an existing log is kept.
func (s *Store) PublishLog(envID, tmp string) error {
	if !ValidID(envID) {
		return errors.New("invalid env id " + strconv.Quote(envID))
	}
	s.Begin()
	defer s.End()
	f, err := os.OpenFile(tmp, os.O_RDWR, 0)
	if err != nil {
		return err
	}
	err = f.Sync()
	f.Close()
	if err != nil {
		return err
	}
	err = renameNoReplace(-100, tmp, -100, s.LogPath(envID))
	if errnoIs(err, syscall.EEXIST) {
		return os.Remove(tmp)
	}
	if err != nil {
		return &os.LinkError{Op: "rename", Old: tmp, New: s.LogPath(envID), Err: err}
	}
	return nil
}

// objRel is the object's path relative to objects/.
func objRel(sum [32]byte, mode uint32) string {
	b := make([]byte, 0, 72)
	b = hex.AppendEncode(b, sum[:1])
	b = append(b, '/')
	b = hex.AppendEncode(b, sum[1:])
	b = append(b, '-')
	return string(appendMode(b, mode))
}

// ObjectPath is the object's path in a tier.
func (s *Store) ObjectPath(t Tier, sum [32]byte, mode uint32) string {
	return filepath.Join(s.root[t], "objects", objRel(sum, mode))
}

// hasObject reports whether the object exists in tier t.
func (s *Store) hasObject(t Tier, rel string) bool {
	if s.objfd[t] < 0 {
		return false
	}
	var st syscall.Stat_t
	return fstatat(s.objfd[t], rel, &st) == nil
}

// HasObject returns the tier holding the object (RAM first).
func (s *Store) HasObject(sum [32]byte, mode uint32) (Tier, bool) {
	rel := objRel(sum, mode)
	if s.hasObject(RAM, rel) {
		return RAM, true
	}
	return Disk, s.hasObject(Disk, rel)
}

// Object is the result of PutObject: the content's SHA-256 and size, the
// mode, and whether this call created the object in the tier.
type Object struct {
	Sum  [32]byte
	Size int64
	Mode uint32
	New  bool
}

const smallObject = 64 << 10

var bufPool = sync.Pool{New: func() any { b := make([]byte, smallObject); return &b }}

// copyTier copies an object between tiers. Keep os.File's kernel-copy
// paths on one device; across devices copy_file_range cannot apply, and
// its generic fallback would allocate a fresh buffer for every object.
func (s *Store) copyTier(dst *os.File, src io.Reader) (int64, error) {
	_, file := src.(*os.File)
	if !s.crossDev || !file {
		return io.Copy(dst, src)
	}
	bp := bufPool.Get().(*[]byte)
	defer bufPool.Put(bp)
	return io.CopyBuffer(struct{ io.Writer }{dst}, struct{ io.Reader }{src}, *bp)
}

// PutObject stores r's content as object (sha256, mode) in tier t,
// hashing while it streams. An object already present is kept (the new
// copy is discarded); a new RAM object is queued for write-behind. In the
// disk tier the object is durable when PutObject returns (one syncfs
// shared with concurrent writers, then the rename).
func (s *Store) PutObject(t Tier, r io.Reader, mode uint32) (Object, error) {
	if s.root[t] == "" {
		return Object{}, errors.New("no " + t.String() + " tier")
	}
	s.Begin()
	defer s.End()
	o, p, err := s.stageObject(t, r, mode)
	if err != nil || p == nil {
		return o, err
	}
	err = s.publish(t, []*pending{p})
	if err != nil {
		return o, err
	}
	o.New = p.created
	if t == RAM && mode&0400 != 0 && (o.New || !s.hasObject(Disk, p.rel)) {
		s.wb.add(o.Sum, mode)
	}
	return o, nil
}

// stageObject writes r's content into tier t's tmp/ with its mode, not
// yet renamed nor synced; p is nil when the tier already has the object
// (known only for contents shorter than 64 KiB, which are hashed before
// anything is written). The caller holds the shared lock.
func (s *Store) stageObject(t Tier, r io.Reader, mode uint32) (Object, *pending, error) {
	if mode > 07777 {
		return Object{}, nil, errors.New("invalid object mode " + strconv.FormatUint(uint64(mode), 8))
	}
	bp := bufPool.Get().(*[]byte)
	defer bufPool.Put(bp)
	buf := *bp
	n, err := io.ReadFull(r, buf)
	o := Object{Mode: mode}
	small := err == io.EOF || err == io.ErrUnexpectedEOF
	if err != nil && !small {
		return o, nil, err
	}
	var h hash.Hash
	if small {
		o.Sum = sha256.Sum256(buf[:n])
		o.Size = int64(n)
		rel := objRel(o.Sum, mode)
		if s.hasObject(t, rel) {
			// An earlier process may have died before its write-behind:
			// the disk tier must still get every RAM object.
			if t == RAM && !s.hasObject(Disk, rel) {
				created, size, err := s.copyInto(Disk, bytes.NewReader(buf[:n]), o.Sum, mode)
				if err != nil {
					return o, nil, err
				}
				if created {
					s.wb.count(size)
				}
			}
			return o, nil, nil
		}
	} else {
		h = sha256.New()
	}
	tmp := s.TempPath(t, "")
	f, err := os.OpenFile(tmp, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0600)
	if err != nil {
		return o, nil, err
	}
	err = writeContent(f, buf[:n], r, h, &o)
	if err == nil && t == RAM && mode&0400 == 0 {
		// Write-behind would have to open the object, which its mode
		// forbids; persist it now from the still owner-readable copy.
		err = s.persistNow(tmp, o)
	}
	if err == nil {
		err = finishObject(f, mode)
	}
	if err != nil {
		f.Close()
		os.Remove(tmp)
		return o, nil, err
	}
	return o, &pending{tmp: tmp, rel: objRel(o.Sum, mode), size: o.Size}, nil
}

// persistNow copies a RAM temp object to the disk tier at once, counting
// it with the write-behind.
func (s *Store) persistNow(tmp string, o Object) error {
	if s.hasObject(Disk, objRel(o.Sum, o.Mode)) {
		return nil
	}
	src, err := os.Open(tmp)
	if err != nil {
		return err
	}
	defer src.Close()
	created, n, err := s.copyInto(Disk, src, o.Sum, o.Mode)
	if err == nil && created {
		s.wb.count(n)
	}
	return err
}

// writeContent writes head and the rest of r to f; with h it hashes them
// and sets o's sum and size.
func writeContent(f *os.File, head []byte, r io.Reader, h hash.Hash, o *Object) error {
	_, err := f.Write(head)
	if err != nil {
		return err
	}
	if h != nil {
		h.Write(head)
		// The pooled head is no longer needed after writing and hashing it.
		// Reuse it for readers without WriterTo instead of allocating a
		// second streaming buffer (tar and NAR file readers take this path).
		n, err := io.CopyBuffer(io.MultiWriter(f, h), r, head)
		if err != nil {
			return err
		}
		o.Size = int64(len(head)) + n
		h.Sum(o.Sum[:0])
	}
	return nil
}

// finishObject gives a written temp object its mode and closes it; disk
// durability comes from the syncfs of publish.
func finishObject(f *os.File, mode uint32) error {
	err := f.Chmod(fs.FileMode(mode&0777) | modeBits(mode))
	if err != nil {
		f.Close()
		return err
	}
	return f.Close()
}

// modeBits converts setuid, setgid and sticky to fs.FileMode bits.
func modeBits(m uint32) fs.FileMode {
	var fm fs.FileMode
	if m&04000 != 0 {
		fm |= fs.ModeSetuid
	}
	if m&02000 != 0 {
		fm |= fs.ModeSetgid
	}
	if m&01000 != 0 {
		fm |= fs.ModeSticky
	}
	return fm
}

// placeObject renames a finished temp file to objects/<rel> without
// replacing; it reports false (and removes tmp) when the object existed.
func (s *Store) placeObject(t Tier, tmp, rel string) (bool, error) {
	err := renameNoReplace(-100, tmp, s.objfd[t], rel)
	if errnoIs(err, syscall.ENOENT) {
		err = syscall.Mkdirat(s.objfd[t], rel[:2], 0700)
		if err != nil && err != syscall.EEXIST {
			os.Remove(tmp)
			return false, err
		}
		err = renameNoReplace(-100, tmp, s.objfd[t], rel)
	}
	if errnoIs(err, syscall.EEXIST) {
		os.Remove(tmp)
		return false, nil
	}
	if err != nil {
		os.Remove(tmp)
		return false, &os.LinkError{Op: "rename", Old: tmp, New: filepath.Join(s.root[t], "objects", rel), Err: err}
	}
	return true, nil
}

// copyObject copies an object from tier `from` to tier `to` (write-behind
// and loading); false when `to` already had it.
func (s *Store) copyObject(from, to Tier, sum [32]byte, mode uint32) (bool, int64, error) {
	rel := objRel(sum, mode)
	if s.hasObject(to, rel) {
		return false, 0, nil
	}
	if s.objfd[from] < 0 {
		return false, 0, errors.New("no " + from.String() + " tier")
	}
	src, err := openRead(s.objfd[from], rel)
	if err != nil {
		return false, 0, err
	}
	defer src.Close()
	return s.copyInto(to, src, sum, mode)
}

// copyInto writes src's content as object (sum, mode) of tier to; in the
// disk tier it is durable when copyInto returns. File sources belong to
// the other tier; in-memory readers are also accepted.
func (s *Store) copyInto(to Tier, src io.Reader, sum [32]byte, mode uint32) (bool, int64, error) {
	tmp := s.TempPath(to, "")
	f, err := os.OpenFile(tmp, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0600)
	if err != nil {
		return false, 0, err
	}
	n, err := s.copyTier(f, src)
	if err == nil {
		err = finishObject(f, mode)
	} else {
		f.Close()
	}
	if err != nil {
		os.Remove(tmp)
		return false, 0, err
	}
	p := &pending{tmp: tmp, rel: objRel(sum, mode), size: n}
	err = s.publish(to, []*pending{p})
	return p.created, n, err
}

// writeText writes a disk-tier file through tmp/ (fsync, then rename).
// Without replace an existing file is kept; it reports whether it wrote.
func (s *Store) writeText(rel string, text []byte, replace bool) (bool, error) {
	tmp := s.TempPath(Disk, "")
	f, err := os.OpenFile(tmp, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0644)
	if err != nil {
		return false, err
	}
	_, err = f.Write(text)
	if err == nil {
		err = f.Sync()
	}
	cerr := f.Close()
	if err == nil {
		err = cerr
	}
	if err != nil {
		os.Remove(tmp)
		return false, err
	}
	dst := filepath.Join(s.root[Disk], rel)
	if replace {
		err = os.Rename(tmp, dst)
		if err != nil {
			os.Remove(tmp)
			return false, err
		}
		return true, nil
	}
	err = renameNoReplace(-100, tmp, -100, dst)
	if errnoIs(err, syscall.EEXIST) {
		os.Remove(tmp)
		return false, nil
	}
	if err != nil {
		os.Remove(tmp)
		return false, &os.LinkError{Op: "rename", Old: tmp, New: dst, Err: err}
	}
	return true, nil
}

func manifestRel(kind, id string) string {
	if kind == KindTree {
		return "trees/" + id + ".manifest"
	}
	return "pkgs/" + id
}

// PutManifest publishes a manifest (sorting its entries) and returns its
// id: pkgs/<id> for package and layer manifests, trees/<id>.manifest for
// tree manifests, in the disk tier.
func (s *Store) PutManifest(m *Manifest) (string, error) {
	text, err := m.Encode()
	if err != nil {
		return "", err
	}
	id := ID(text)
	s.Begin()
	defer s.End()
	_, err = s.writeText(manifestRel(m.Kind, id), text, false)
	return id, err
}

// Manifest reads the manifest with this id (pkgs/ or trees/<id>.manifest).
func (s *Store) Manifest(id string) (*Manifest, error) {
	if !ValidID(id) {
		return nil, errors.New("invalid manifest id " + strconv.Quote(id))
	}
	b, err := os.ReadFile(filepath.Join(s.root[Disk], "pkgs", id))
	if errors.Is(err, fs.ErrNotExist) {
		b, err = os.ReadFile(filepath.Join(s.root[Disk], "trees", id+".manifest"))
	}
	if errors.Is(err, fs.ErrNotExist) {
		return nil, errors.New("manifest " + id + " is missing")
	}
	if err != nil {
		return nil, err
	}
	m, err := ParseManifest(b)
	if err != nil {
		return nil, errors.New("manifest " + id + ": " + err.Error())
	}
	return m, nil
}

// PutEnv publishes an env object and returns its id.
func (s *Store) PutEnv(e *Env) (string, error) {
	text, err := e.Encode()
	if err != nil {
		return "", err
	}
	id := ID(text)
	s.Begin()
	defer s.End()
	_, err = s.writeText("envs/"+id, text, false)
	return id, err
}

// Env reads the env object with this id.
func (s *Store) Env(id string) (*Env, error) {
	if !ValidID(id) {
		return nil, errors.New("invalid env id " + strconv.Quote(id))
	}
	b, err := os.ReadFile(filepath.Join(s.root[Disk], "envs", id))
	if errors.Is(err, fs.ErrNotExist) {
		return nil, errors.New("env " + id + " is missing")
	}
	if err != nil {
		return nil, err
	}
	e, err := ParseEnv(b)
	if err != nil {
		return nil, errors.New("env " + id + ": " + err.Error())
	}
	return e, nil
}

func validKeyName(name string) bool {
	k, v, ok := strings.Cut(name, "-")
	if !ok || v == "" || (k != "apk" && k != "nix" && k != "build" && k != "resolve") {
		return false
	}
	for i := range len(v) {
		c := v[i]
		if !(c >= '0' && c <= '9' || c >= 'a' && c <= 'z') {
			return false
		}
	}
	return true
}

// keyTarget is the file a key's id names.
func (s *Store) keyTarget(name, id string) string {
	if strings.HasPrefix(name, "build-") {
		return filepath.Join(s.root[Disk], "envs", id)
	}
	return filepath.Join(s.root[Disk], "pkgs", id)
}

// Key reads keys/<name> ("apk-<hex>", "nix-<hash>", "build-<key>",
// "resolve-<key>"); ok is false when the key or what it names (manifest,
// env, or for a resolve key the build key) is missing.
func (s *Store) Key(name string) (string, bool, error) {
	if !validKeyName(name) {
		return "", false, errors.New("invalid key name " + strconv.Quote(name))
	}
	b, err := os.ReadFile(filepath.Join(s.root[Disk], "keys", name))
	if errors.Is(err, fs.ErrNotExist) {
		return "", false, nil
	}
	if err != nil {
		return "", false, err
	}
	id, ok := strings.CutSuffix(string(b), "\n")
	if !ok || !ValidID(id) {
		return "", false, nil
	}
	if strings.HasPrefix(name, "resolve-") {
		// A resolve key names a build key; it holds while that does.
		_, ok, err := s.Key("build-" + id)
		if err != nil || !ok {
			return "", false, err
		}
		return id, true, nil
	}
	_, err = os.Stat(s.keyTarget(name, id))
	if err != nil {
		return "", false, nil
	}
	return id, true, nil
}

// SetKey writes keys/<name> = id. A key that names an existing target is
// kept; a dangling or corrupt one is replaced.
func (s *Store) SetKey(name, id string) error {
	if !ValidID(id) {
		return errors.New("invalid id " + strconv.Quote(id))
	}
	_, ok, err := s.Key(name)
	if err != nil || ok {
		return err
	}
	s.Begin()
	defer s.End()
	_, err = s.writeText("keys/"+name, []byte(id+"\n"), true)
	return err
}
