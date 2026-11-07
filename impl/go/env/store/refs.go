package store

import (
	"errors"
	"io"
	"io/fs"
	"os"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
	"syscall"
	"time"

	"github.com/lambda-run/Sting/toml"
)

// DefaultRef is the ref the session and `sting env build` use.
const DefaultRef = "default"

// ValidRefName checks [A-Za-z0-9][A-Za-z0-9._-]{0,63} not ending in .log.
func ValidRefName(name string) error {
	ok := len(name) >= 1 && len(name) <= 64 && !strings.HasSuffix(name, ".log")
	for i := 0; ok && i < len(name); i++ {
		c := name[i]
		alnum := c >= 'A' && c <= 'Z' || c >= 'a' && c <= 'z' || c >= '0' && c <= '9'
		ok = alnum || i > 0 && (c == '.' || c == '_' || c == '-')
	}
	if !ok {
		return errors.New(toml.Quote(name) + " is not a valid environment name")
	}
	return nil
}

func noEnv(x string) error { return errors.New("no environment named " + toml.Quote(x)) }

func (s *Store) refPath(name string) string { return filepath.Join(s.root[Disk], "refs", name) }

// Ref returns the env id refs/<name> names.
func (s *Store) Ref(name string) (string, bool, error) {
	err := ValidRefName(name)
	if err != nil {
		return "", false, err
	}
	b, err := os.ReadFile(s.refPath(name))
	if errors.Is(err, fs.ErrNotExist) {
		return "", false, nil
	}
	if err != nil {
		return "", false, err
	}
	id, ok := strings.CutSuffix(string(b), "\n")
	if !ok || !ValidID(id) {
		return "", false, errors.New("refs/" + name + " is corrupt")
	}
	return id, true, nil
}

// Refs returns every ref name sorted by bytes.
func (s *Store) Refs() ([]string, error) {
	ents, err := os.ReadDir(filepath.Join(s.root[Disk], "refs"))
	if err != nil {
		return nil, err
	}
	var names []string
	for _, d := range ents {
		n := d.Name()
		if d.Type().IsRegular() && ValidRefName(n) == nil {
			names = append(names, n)
		}
	}
	sort.Strings(names)
	return names, nil
}

// Generation is one line of refs/<name>.log.
type Generation struct {
	N      int
	EnvID  string
	Time   int64
	Reason string
}

func parseLog(b []byte) []Generation {
	var gs []Generation
	for _, l := range strings.Split(string(b), "\n") {
		f := strings.SplitN(l, " ", 4)
		if len(f) != 4 {
			continue
		}
		n, err1 := strconv.Atoi(f[0])
		t, err2 := strconv.ParseInt(f[2], 10, 64)
		if err1 != nil || err2 != nil || n < 1 || !ValidID(f[1]) {
			continue
		}
		gs = append(gs, Generation{N: n, EnvID: f[1], Time: t, Reason: f[3]})
	}
	return gs
}

// Generations reads refs/<name>.log in file order.
func (s *Store) Generations(name string) ([]Generation, error) {
	err := ValidRefName(name)
	if err != nil {
		return nil, err
	}
	b, err := os.ReadFile(s.refPath(name) + ".log")
	if errors.Is(err, fs.ErrNotExist) {
		return nil, nil
	}
	if err != nil {
		return nil, err
	}
	return parseLog(b), nil
}

// Current returns the current generation of a ref: the last log line.
func (s *Store) Current(name string) (Generation, bool, error) {
	gs, err := s.Generations(name)
	if err != nil || len(gs) == 0 {
		return Generation{}, false, err
	}
	return gs[len(gs)-1], true, nil
}

// lockLog opens refs/<name>.log locked exclusively and returns its lines.
func (s *Store) lockLog(name string) (*os.File, []Generation, error) {
	f, err := os.OpenFile(s.refPath(name)+".log", os.O_RDWR|os.O_CREATE|os.O_APPEND, 0644)
	if err != nil {
		return nil, nil, err
	}
	err = retryEINTR(func() error { return syscall.Flock(int(f.Fd()), syscall.LOCK_EX) })
	if err == nil {
		var b []byte
		b, err = io.ReadAll(io.NewSectionReader(f, 0, 1<<40))
		if err == nil {
			return f, parseLog(b), nil
		}
	}
	f.Close()
	return nil, nil, err
}

// setRef writes the ref through tmp/ and appends the log line.
func (s *Store) setRef(f *os.File, name string, g Generation) error {
	_, err := s.writeText("refs/"+name, []byte(g.EnvID+"\n"), true)
	if err != nil {
		return err
	}
	_, err = f.WriteString(strconv.Itoa(g.N) + " " + g.EnvID + " " + strconv.FormatInt(g.Time, 10) + " " + g.Reason + "\n")
	if err != nil {
		return err
	}
	return finishTextData(f)
}

// UpdateRef points ref name at envID with reason ("build", "commit
// <agent>"): generation 1 + the largest N in the log. When the ref
// already names envID nothing changes and changed is false.
func (s *Store) UpdateRef(name, envID, reason string) (gen int, changed bool, err error) {
	err = ValidRefName(name)
	if err != nil {
		return 0, false, err
	}
	if !ValidID(envID) {
		return 0, false, errors.New("invalid env id " + strconv.Quote(envID))
	}
	s.Begin()
	defer s.End()
	f, gs, err := s.lockLog(name)
	if err != nil {
		return 0, false, err
	}
	defer f.Close()
	cur, ok, err := s.Ref(name)
	if err != nil {
		return 0, false, err
	}
	if ok && cur == envID && len(gs) > 0 {
		return gs[len(gs)-1].N, false, nil
	}
	n := 0
	for _, g := range gs {
		n = max(n, g.N)
	}
	g := Generation{N: n + 1, EnvID: envID, Time: time.Now().Unix(), Reason: reason}
	return g.N, true, s.setRef(f, name, g)
}

// Rollback moves ref name to the generation with the largest N below the
// current line's N and appends "<N> <env id> <now> rollback".
func (s *Store) Rollback(name string) (int, string, error) {
	err := ValidRefName(name)
	if err != nil {
		return 0, "", err
	}
	s.Begin()
	defer s.End()
	_, ok, err := s.Ref(name)
	if err != nil {
		return 0, "", err
	}
	if !ok {
		return 0, "", noEnv(name)
	}
	f, gs, err := s.lockLog(name)
	if err != nil {
		return 0, "", err
	}
	defer f.Close()
	if len(gs) == 0 {
		return 0, "", errors.New(name + " has no generation before 1")
	}
	cur := gs[len(gs)-1].N
	var target *Generation
	for i := range gs {
		if gs[i].N < cur && (target == nil || gs[i].N > target.N) {
			target = &gs[i]
		}
	}
	if target == nil {
		return 0, "", errors.New(name + " has no generation before " + strconv.Itoa(cur))
	}
	_, err = os.Lstat(filepath.Join(s.root[Disk], "envs", target.EnvID))
	if err != nil {
		return 0, "", errors.New("env " + target.EnvID + " is missing")
	}
	g := Generation{N: target.N, EnvID: target.EnvID, Time: time.Now().Unix(), Reason: "rollback"}
	return g.N, g.EnvID, s.setRef(f, name, g)
}

func isHex(s string) bool {
	for i := range len(s) {
		c := s[i]
		if (c < '0' || c > '9') && (c < 'a' || c > 'f') {
			return false
		}
	}
	return true
}

// Resolve turns ENV (spec/env.md section 9) into an env id: a ref name,
// or, when no ref has that name, a prefix of at least 8 hex digits of
// exactly one env id; "" means the ref default.
func (s *Store) Resolve(spec string) (string, error) {
	if spec == "" {
		spec = DefaultRef
	}
	if ValidRefName(spec) == nil {
		id, ok, err := s.Ref(spec)
		if err != nil {
			return "", err
		}
		if ok {
			return id, nil
		}
	}
	if len(spec) < 8 || len(spec) > 64 || !isHex(spec) {
		return "", noEnv(spec)
	}
	ents, err := os.ReadDir(filepath.Join(s.root[Disk], "envs"))
	if err != nil {
		return "", err
	}
	var hit string
	for _, d := range ents {
		n := d.Name()
		if !ValidID(n) || !strings.HasPrefix(n, spec) {
			continue
		}
		if hit != "" {
			return "", errors.New(toml.Quote(spec) + " matches several environments")
		}
		hit = n
	}
	if hit == "" {
		return "", noEnv(spec)
	}
	return hit, nil
}
