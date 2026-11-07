// Package recipe parses Alpine repository and dependency configuration without
// importing the installer, store, sandbox, or any execution backend. Parsing a
// recipe does not establish that its Linux packages can execute on the host.
package recipe

import (
	"fmt"
	"strings"

	"github.com/lambda-run/Sting/toml"
)

// Repository types (spec/env.md section 3.1).
const (
	TypeV2  = "v2"
	TypeNDX = "ndx"
)

// MaxRepos and MaxTags are apk's APK_MAX_REPOS and APK_MAX_TAGS-1.
const (
	MaxRepos = 32
	MaxTags  = 15
)

// Repo is one repository after expanding env.repositories.
type Repo struct {
	Tag  string // "@name", or "" when untagged
	Type string // TypeV2 or TypeNDX
	URL  string // base url (v2) or index url (ndx), no trailing '/'
}

// Local reports whether the repository is read from the filesystem.
func (r Repo) Local() bool {
	return strings.HasPrefix(r.URL, "/") || strings.HasPrefix(r.URL, "file://")
}

// localPath turns a local url into a filesystem path.
func localPath(u string) string {
	return strings.TrimPrefix(u, "file://")
}

// IndexURL is the url of the repository's APKINDEX.tar.gz.
func (r Repo) IndexURL(arch string) string {
	if r.Type == TypeNDX {
		return r.URL
	}
	return r.URL + "/" + arch + "/APKINDEX.tar.gz"
}

// PackageURL is the url a package of this repository is fetched from.
func (r Repo) PackageURL(arch, name, version string) string {
	file := name + "-" + version + ".apk"
	if r.Type == TypeNDX {
		i := strings.LastIndexByte(r.URL, '/')
		return r.URL[:i] + "/" + file
	}
	return r.URL + "/" + arch + "/" + file
}

// TagLabel is the env object's tag field: the tag or "-".
func (r Repo) TagLabel() string {
	if r.Tag == "" {
		return "-"
	}
	return r.Tag
}

// ReleaseDir is the mirror directory of an Alpine release: "v3.24" or "edge".
func ReleaseDir(release string) string {
	if release == "edge" {
		return "edge"
	}
	return "v" + release
}

// RepoError is a problem with one env.repositories element, worded as
// spec/config.md reports it (without the key path).
type RepoError struct {
	Index int
	Msg   string
}

// IsRepositoryName reports whether elem is a repository name R.
func IsRepositoryName(elem string) bool {
	if elem == "" || elem == "set" || elem == "v2" || elem == "v3" || elem == "ndx" {
		return false
	}
	for i := range len(elem) {
		c := elem[i]
		alnum := c >= 'a' && c <= 'z' || c >= '0' && c <= '9'
		if !alnum && (i == 0 || c != '.' && c != '_' && c != '-') {
			return false
		}
	}
	return true
}

// repoSep is apk's APK_CTYPE_REPOSITORY_SEPARATOR (space and tab).
func repoSep(c byte) bool { return c == ' ' || c == '\t' }

// getWord is repoparser.c get_word: the word up to a separator, then the
// separators skipped.
func getWord(line string) (word, rest string) {
	i := 0
	for i < len(line) && !repoSep(line[i]) {
		i++
	}
	word = line[:i]
	for i < len(line) && repoSep(line[i]) {
		i++
	}
	return word, line[i:]
}

func isURL(w string) bool {
	return strings.HasPrefix(w, "/") || strings.Contains(w, "://")
}

func isVarName(c byte) bool {
	return c >= 'a' && c <= 'z' || c >= 'A' && c <= 'Z' || c >= '0' && c <= '9' || c == '_'
}

type repoVar struct {
	value    string
	readonly bool
}

// repoParser is apk_repoparser with keywords allowed.
type repoParser struct {
	vars  map[string]repoVar
	elem  string
	repos []Repo
}

var errUndefined = fmt.Errorf("undefined")

// subst is apk_blob_subst: ${name} and ${name:len} expanded.
func (p *repoParser) subst(s string) (string, error) {
	var b strings.Builder
	for {
		i := strings.Index(s, "${")
		if i < 0 {
			break
		}
		b.WriteString(s[:i])
		key := s[i+2:]
		j := strings.IndexByte(key, '}')
		if j < 0 {
			return "", p.syntax()
		}
		s = key[j+1:]
		key = key[:j]
		limit := -1
		k := strings.IndexByte(key, ':')
		if k >= 0 {
			n, err := pullUint(key[k+1:])
			if err != nil {
				return "", p.syntax()
			}
			limit = n
			key = key[:k]
		}
		v, ok := p.vars[key]
		if !ok {
			return "", fmt.Errorf("%s: undefined variable %s", toml.Quote(p.elem), toml.Quote(key))
		}
		val := v.value
		if limit >= 0 && limit < len(val) {
			val = val[:limit]
		}
		b.WriteString(val)
	}
	b.WriteString(s)
	return b.String(), nil
}

// pullUint is apk_blob_pull_uint followed by the "nothing left" check.
func pullUint(s string) (int, error) {
	n := 0
	i := 0
	for i < len(s) && s[i] >= '0' && s[i] <= '9' {
		n = n*10 + int(s[i]-'0')
		i++
	}
	if i < len(s) {
		return 0, errUndefined
	}
	return n, nil
}

func (p *repoParser) syntax() error {
	return fmt.Errorf("%s is not a repository (a name, or [v2|ndx] [@tag] url [component…], or set [-default] key=value)", toml.Quote(p.elem))
}

func (p *repoParser) v3() error {
	return fmt.Errorf("%s: v3 (Packages.adb) repositories are not supported", toml.Quote(p.elem))
}

func (p *repoParser) parseSet(line string) error {
	overwrite := true
	for line != "" && line[0] == '-' {
		var key string
		key, line = getWord(line)
		if key != "-default" {
			return p.syntax()
		}
		overwrite = false
	}
	eq := strings.IndexByte(line, '=')
	if eq < 0 {
		return p.syntax()
	}
	key, value := line[:eq], line[eq+1:]
	if strings.HasPrefix(key, "APK_") || key == "" || !(key[0] >= 'a' && key[0] <= 'z' || key[0] >= 'A' && key[0] <= 'Z') {
		return p.syntax()
	}
	for i := range len(key) {
		if !isVarName(key[i]) {
			return p.syntax()
		}
	}
	v, err := p.subst(value)
	if err != nil {
		return err
	}
	old, ok := p.vars[key]
	if ok && (!overwrite || old.readonly) {
		return nil
	}
	p.vars[key] = repoVar{value: v}
	return nil
}

// parse is apk_repoparser_parse(line, allow_keywords = true).
func (p *repoParser) parse(line string) error {
	if line == "" || line[0] == '#' {
		return p.syntax()
	}
	word, line := getWord(line)
	if word == "" {
		return p.syntax()
	}
	typ := ""
	if word[0] != '@' && word[0] != '$' && !isURL(word) {
		switch word {
		case "set":
			return p.parseSet(line)
		case "ndx":
			typ = TypeNDX
		case "v2":
			typ = TypeV2
		case "v3":
			return p.v3()
		default:
			return p.syntax()
		}
		word, line = getWord(line)
		if word == "" {
			return p.syntax()
		}
	}
	tag := ""
	if word[0] == '@' {
		tag = word
		word, line = getWord(line)
		if word == "" {
			return p.syntax()
		}
	}
	if typ == "" {
		if strings.HasSuffix(word, ".adb") || strings.HasSuffix(word, ".tar.gz") {
			typ = TypeNDX
		} else {
			typ = TypeV2
		}
	}
	u, err := p.subst(word)
	if err != nil {
		return err
	}
	u = strings.TrimRight(u, "/")
	if !isURL(u) {
		return p.syntax()
	}
	if !(strings.HasPrefix(u, "http://") || strings.HasPrefix(u, "https://") || strings.HasPrefix(u, "file://") || strings.HasPrefix(u, "/")) {
		return p.syntax()
	}
	if typ == TypeNDX && strings.HasSuffix(u, ".adb") {
		return p.v3()
	}
	if line == "" {
		p.repos = append(p.repos, Repo{Tag: tag, Type: typ, URL: u})
		return nil
	}
	if typ == TypeNDX {
		return p.syntax()
	}
	comps, err := p.subst(line)
	if err != nil {
		return err
	}
	for _, c := range strings.Split(comps, " ") {
		if c == "" {
			continue
		}
		p.repos = append(p.repos, Repo{Tag: tag, Type: typ, URL: u + "/" + c})
	}
	return nil
}

// ExpandRepositories expands env.repositories (spec/env.md section 3.1)
// into repositories in index order. Element problems are returned per
// element (every bad element is reported); whole-key problems as keyErr.
func ExpandRepositories(elems []string, mirror, release, arch string) (repos []Repo, elemErrs []RepoError, keyErr error) {
	p := &repoParser{vars: map[string]repoVar{"APK_ARCH": {value: arch, readonly: true}}}
	seen := map[string]bool{}
	for i, e := range elems {
		if seen[e] {
			elemErrs = append(elemErrs, RepoError{i, fmt.Sprintf("%s is listed twice", toml.Quote(e))})
			continue
		}
		seen[e] = true
		if IsRepositoryName(e) {
			p.repos = append(p.repos, Repo{Type: TypeV2, URL: strings.TrimRight(mirror, "/") + "/" + ReleaseDir(release) + "/" + e})
			continue
		}
		p.elem = e
		err := p.parse(e)
		if err != nil {
			elemErrs = append(elemErrs, RepoError{i, err.Error()})
		}
	}
	if len(elemErrs) > 0 {
		return nil, elemErrs, nil
	}
	if len(p.repos) < 1 || len(p.repos) > MaxRepos {
		return nil, nil, fmt.Errorf("must have between 1 and %d repositories, got %d", MaxRepos, len(p.repos))
	}
	tags := map[string]bool{}
	for _, r := range p.repos {
		if r.Tag != "" {
			tags[r.Tag] = true
		}
	}
	if len(tags) > MaxTags {
		return nil, nil, fmt.Errorf("must use at most %d tags, got %d", MaxTags, len(tags))
	}
	return p.repos, nil, nil
}

// RepositoriesFile is etc/apk/repositories (spec/env.md section 3.7).
func RepositoriesFile(elems []string, mirror, release string) string {
	var b strings.Builder
	for _, e := range elems {
		if IsRepositoryName(e) {
			e = strings.TrimRight(mirror, "/") + "/" + ReleaseDir(release) + "/" + e
		}
		b.WriteString(e)
		b.WriteByte('\n')
	}
	return b.String()
}

// Arch maps uname -m to an env arch.
func Arch(machine string) (string, error) {
	if machine == "x86_64" || machine == "aarch64" {
		return machine, nil
	}
	return "", fmt.Errorf("unsupported architecture %s (x86_64 and aarch64 are supported)", toml.Quote(machine))
}
