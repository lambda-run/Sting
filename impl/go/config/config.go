// Package config loads Sting's TOML configuration (spec/config.md): the
// built-in defaults (spec/default-config.toml), the system files of
// $XDG_CONFIG_DIRS, the user file, the environment and --set arguments,
// merged key by key and validated against the schema. Problems never stop
// loading: each one becomes a Diag and the bad part is skipped. Only a bad
// --set argument is fatal (the caller exits with status 2).
package config

import (
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"slices"
	"strconv"
	"strings"
	"syscall"

	"github.com/lambda-run/Sting/hooks"
	"github.com/lambda-run/Sting/spec"
	"github.com/lambda-run/Sting/toml"
)

// Options are the global command-line options and the environment.
type Options struct {
	File   string              // --config FILE: the user layer's file
	Sets   []string            // --set KEY=VALUE arguments, in command-line order
	Getenv func(string) string // nil = os.Getenv
}

// SplitGlobal takes the leading global options (--config FILE,
// --config=FILE, --set KEY=VALUE, --set=KEY=VALUE) off args and returns
// them with the remaining arguments. It does not look inside --set values;
// Load does. The error text (e.g. "--config: missing FILE") is printed
// after "sting: " and the command exits with status 2.
func SplitGlobal(args []string) (Options, []string, error) {
	var o Options
	for len(args) > 0 {
		name, val, inline := strings.Cut(args[0], "=")
		if name != "--config" && name != "--set" {
			break
		}
		args = args[1:]
		if !inline {
			if len(args) == 0 {
				if name == "--set" {
					return o, nil, errors.New("--set: missing KEY=VALUE")
				}
				return o, nil, errors.New("--config: missing FILE")
			}
			val, args = args[0], args[1:]
		}
		if name == "--set" {
			o.Sets = append(o.Sets, val)
			continue
		}
		if val == "" {
			return o, nil, errors.New("--config: missing FILE")
		}
		o.File = val
	}
	return o, args, nil
}

// Severity of a Diag.
type Severity string

// Severities.
const (
	Error   Severity = "error"
	Warning Severity = "warning"
)

// Diag is one configuration problem.
type Diag struct {
	Where    string // "<path>:<line>:<col>", "<path>" or "$NAME"
	Severity Severity
	Message  string

	line, col int // position within a file, for ordering
}

// String renders the diagnostic as "<where>: <severity>: <message>".
func (d Diag) String() string {
	return d.Where + ": " + string(d.Severity) + ": " + d.Message
}

// SetError is a problem with a --set argument. The caller prints
// "sting: " + Error() and exits with status 2.
type SetError struct {
	Arg string // the argument as given
	Msg string
}

func (e *SetError) Error() string { return "--set " + e.Arg + ": " + e.Msg }

// Load reads every layer of spec/config.md in precedence order and
// returns the effective configuration with the diagnostics in layer order,
// then position. The error, always a *SetError, is reserved for --set.
func Load(o Options) (*Config, []Diag, error) {
	getenv := o.Getenv
	if getenv == nil {
		getenv = os.Getenv
	}
	l := newLoader()
	for _, dir := range slices.Backward(systemDirs(getenv("XDG_CONFIG_DIRS"))) {
		l.file("system", filepath.Join(dir, "sting", "config.toml"), false)
	}
	path, explicit := userPath(o.File, getenv)
	if path != "" {
		l.file("user", path, explicit)
	}
	for _, k := range keys {
		if k.env == "" {
			continue
		}
		v := getenv(k.env)
		if v == "" {
			continue
		}
		where := "$" + k.env
		l.apply(k, &toml.Value{Kind: toml.KindString, Str: v}, where, func(msg string) {
			l.diags = append(l.diags, Diag{Where: where, Severity: Error, Message: msg})
		})
	}
	for _, arg := range o.Sets {
		msg := l.set(arg)
		if msg != "" {
			return nil, nil, &SetError{Arg: arg, Msg: msg}
		}
	}
	return l.cfg, l.diags, nil
}

// CheckFile loads only the defaults and path, as the user layer (`sting
// config check FILE`), and returns the file's diagnostics.
func CheckFile(path string) []Diag {
	l := newLoader()
	l.file("user", path, true)
	return l.diags
}

// Default returns the built-in defaults alone.
func Default() *Config {
	return newLoader().cfg
}

// UserPath returns the user layer's file: --config FILE, else
// $STING_CONFIG, else $XDG_CONFIG_HOME/sting/config.toml (an absolute
// XDG_CONFIG_HOME only), else $HOME/.config/sting/config.toml; "" when
// none can be formed ($HOME empty).
func UserPath(o Options) string {
	getenv := o.Getenv
	if getenv == nil {
		getenv = os.Getenv
	}
	p, _ := userPath(o.File, getenv)
	return p
}

func userPath(file string, getenv func(string) string) (path string, explicit bool) {
	if file != "" {
		return file, true
	}
	v := getenv("STING_CONFIG")
	if v != "" {
		return v, true
	}
	x := getenv("XDG_CONFIG_HOME")
	if filepath.IsAbs(x) {
		return filepath.Join(x, "sting", "config.toml"), false
	}
	h := getenv("HOME")
	if h == "" {
		return "", false
	}
	return filepath.Join(h, ".config", "sting", "config.toml"), false
}

// systemDirs lists the absolute entries of XDG_CONFIG_DIRS, most important
// first; unset or empty means /etc/xdg.
func systemDirs(v string) []string {
	if v == "" {
		return []string{"/etc/xdg"}
	}
	var dirs []string
	for _, d := range strings.Split(v, ":") {
		if filepath.IsAbs(d) {
			dirs = append(dirs, d)
		}
	}
	return dirs
}

type loader struct {
	cfg   *Config
	diags []Diag
}

// report receives one problem at a position (0, 0 outside files).
type report func(line, col int, sev Severity, msg string)

// newLoader returns a loader holding the defaults layer.
func newLoader() *loader {
	l := &loader{cfg: &Config{src: map[string]string{}}}
	doc, err := toml.Parse([]byte(spec.DefaultConfig))
	if err != nil {
		panic("config: default-config.toml: " + err.Error())
	}
	l.walk("", doc, func(int) string { return "default" }, func(line, col int, sev Severity, msg string) {
		panic(fmt.Sprintf("config: default-config.toml:%d:%d: %s", line, col, msg))
	})
	l.cfg.Files = append(l.cfg.Files, File{Layer: "default", Path: "(built in)", State: StateLoaded})
	return l
}

// file applies one file layer. A missing file is an empty layer, reported
// only when the file was named explicitly.
func (l *loader) file(layer, path string, explicit bool) {
	f := File{Layer: layer, Path: path, State: StateLoaded}
	defer func() { l.cfg.Files = append(l.cfg.Files, f) }()
	data, err := os.ReadFile(path)
	if errors.Is(err, syscall.ENOENT) || errors.Is(err, syscall.ENOTDIR) {
		f.State = StateMissing
		if explicit {
			l.diags = append(l.diags, Diag{Where: path, Severity: Error, Message: "no such file"})
		}
		return
	}
	if err != nil {
		f.State = StateInvalid
		msg := err.Error()
		var errno syscall.Errno
		if errors.As(err, &errno) {
			msg = errno.Error()
		}
		l.diags = append(l.diags, Diag{Where: path, Severity: Error, Message: msg})
		return
	}
	doc, err := toml.Parse(data)
	if err != nil {
		f.State = StateInvalid
		var te *toml.Error
		if !errors.As(err, &te) {
			te = &toml.Error{Line: 1, Col: 1, Msg: err.Error()}
		}
		l.diags = append(l.diags, Diag{Where: fmt.Sprintf("%s:%d:%d", path, te.Line, te.Col), Severity: Error, Message: te.Msg})
		return
	}
	var ds []Diag
	l.walk("", doc, func(line int) string { return path + ":" + strconv.Itoa(line) }, func(line, col int, sev Severity, msg string) {
		ds = append(ds, Diag{Where: fmt.Sprintf("%s:%d:%d", path, line, col), Severity: sev, Message: msg, line: line, col: col})
	})
	slices.SortStableFunc(ds, func(a, b Diag) int {
		if a.line != b.line {
			return a.line - b.line
		}
		return a.col - b.col
	})
	l.diags = append(l.diags, ds...)
}

// set applies one --set argument; it returns the problem's message, or "".
// KEY (the text before the first "=") must be a TOML key; VALUE is the
// TOML value of "KEY = VALUE" when that document is exactly KEY's chain of
// tables ending in one value, else the string VALUE verbatim.
func (l *loader) set(arg string) string {
	keyText, val, ok := strings.Cut(arg, "=")
	if !ok {
		return "expected KEY=VALUE"
	}
	if !keyChars(keyText) {
		return "invalid key " + quote(keyText)
	}
	doc0, err := toml.Parse([]byte(keyText + " = 0\n"))
	if err != nil {
		return "invalid key " + quote(keyText)
	}
	segs := chain(doc0, nil)
	doc, err := toml.Parse([]byte(keyText + " = " + val + "\n"))
	if err != nil || !chain1(doc, segs) {
		doc, err = toml.Parse([]byte(keyText + " = " + quote(val) + "\n"))
		if err != nil {
			return "invalid key " + quote(keyText)
		}
	}
	first := ""
	l.walk("", doc, func(int) string { return "--set" }, func(_, _ int, _ Severity, msg string) {
		if first == "" {
			first = msg
		}
	})
	return first
}

// keyChars reports whether s holds only what a TOML key may: bare-key
// characters (A-Z a-z 0-9 _ -), dots, spaces and tabs outside quotes, and
// quoted segments ("…" with backslash escapes, '…'). The decoder checks
// the rest of the grammar.
func keyChars(s string) bool {
	for i := 0; i < len(s); i++ {
		c := s[i]
		switch {
		case c == '"':
			for i++; i < len(s) && s[i] != '"'; i++ {
				if s[i] == '\\' {
					i++
				}
			}
		case c == '\'':
			for i++; i < len(s) && s[i] != '\''; i++ {
			}
		case c >= 'A' && c <= 'Z', c >= 'a' && c <= 'z', c >= '0' && c <= '9',
			c == '_', c == '-', c == '.', c == ' ', c == '\t':
		default:
			return false
		}
	}
	return true
}

// chain returns the key segments of a document that is a single chain of
// one-entry tables ending in a non-table value, or nil.
func chain(t *toml.Table, segs []string) []string {
	if len(t.Entries) != 1 {
		return nil
	}
	kv := t.Entries[0]
	segs = append(segs, kv.Key)
	if kv.Value.Kind == toml.KindTable {
		return chain(kv.Value.Table, segs)
	}
	return segs
}

// chain1 reports whether doc follows segs through one-entry tables (the
// last value may be anything, an inline table included).
func chain1(t *toml.Table, segs []string) bool {
	for i, s := range segs {
		if len(t.Entries) != 1 || t.Entries[0].Key != s {
			return false
		}
		v := t.Entries[0].Value
		if i == len(segs)-1 {
			return true
		}
		if v.Kind != toml.KindTable {
			return false
		}
		t = v.Table
	}
	return false
}

// walk validates and applies the entries of t, whose path is prefix.
func (l *loader) walk(prefix string, t *toml.Table, src func(line int) string, r report) {
	for _, kv := range t.Entries {
		path := kv.Key
		if prefix != "" {
			path = prefix + "." + kv.Key
		}
		k := byPath[path]
		switch {
		case k == nil:
			r(kv.Line, kv.Col, Warning, unknownKey(path))
		case k.typ == typeTable && kv.Value.Kind != toml.KindTable:
			r(kv.Line, kv.Col, Error, path+": expected table, got "+typeName(kv.Value))
		case k.typ == typeTable:
			l.walk(path, kv.Value.Table, src, r)
		default:
			l.apply(k, kv.Value, src(kv.Line), func(msg string) { r(kv.Line, kv.Col, Error, msg) })
		}
	}
}

// apply type-checks and validates v for leaf k and stores it with its
// source; each problem goes to bad and leaves the key unchanged.
func (l *loader) apply(k *key, v *toml.Value, src string, bad func(msg string)) {
	var problems []string
	want := map[valueType]string{typeString: "string", typeInt: "integer", typeBool: "boolean", typeHook: "string or array", typeStrings: "array"}[k.typ]
	switch {
	case k.typ == typeString && v.Kind == toml.KindString:
		reason := k.check(v.Str)
		if reason != "" {
			problems = append(problems, k.path+": "+reason)
		}
	case k.typ == typeInt && v.Kind == toml.KindInteger:
		if v.Int < k.min || v.Int > k.max {
			problems = append(problems, fmt.Sprintf("%s: must be between %d and %d, got %d", k.path, k.min, k.max, v.Int))
		}
	case k.typ == typeBool && v.Kind == toml.KindBool:
	case k.typ == typeHook && v.Kind == toml.KindString:
		_, err := hooks.ParseAction(v.Str)
		if err != nil {
			problems = append(problems, k.path+": "+err.Error())
		}
	case k.typ == typeHook && v.Kind == toml.KindArray:
		for i, e := range v.Array.Values {
			elem := k.path + "[" + strconv.Itoa(i) + "]"
			if e.Kind != toml.KindString {
				problems = append(problems, elem+": expected string, got "+typeName(e))
				continue
			}
			_, err := hooks.ParseAction(e.Str)
			if err != nil {
				problems = append(problems, elem+": "+err.Error())
			}
		}
	case k.typ == typeStrings && v.Kind == toml.KindArray:
		vals := make([]string, 0, len(v.Array.Values))
		for i, e := range v.Array.Values {
			if e.Kind != toml.KindString {
				problems = append(problems, k.path+"["+strconv.Itoa(i)+"]: expected string, got "+typeName(e))
				continue
			}
			vals = append(vals, e.Str)
		}
		if len(problems) > 0 {
			break
		}
		for _, p := range k.checkList(l.cfg, vals) {
			elem := k.path
			if p.index >= 0 {
				elem += "[" + strconv.Itoa(p.index) + "]"
			}
			problems = append(problems, elem+": "+p.reason)
		}
	default:
		problems = append(problems, k.path+": expected "+want+", got "+typeName(v))
	}
	for _, p := range problems {
		bad(p)
	}
	if len(problems) > 0 {
		return
	}
	c := l.cfg
	switch k.typ {
	case typeString:
		*k.str(c) = v.Str
	case typeInt:
		*k.num(c) = int(v.Int)
	case typeBool:
		*k.flag(c) = v.Bool
	case typeHook:
		h := Hook{Set: true, Array: v.Kind == toml.KindArray}
		if h.Array {
			h.Actions = make([]string, 0, len(v.Array.Values))
			for _, e := range v.Array.Values {
				h.Actions = append(h.Actions, e.Str)
			}
		} else {
			h.Actions = []string{v.Str}
		}
		*k.hook(c) = h
	case typeStrings:
		vals := make([]string, len(v.Array.Values))
		for i, e := range v.Array.Values {
			vals[i] = e.Str
		}
		*k.list(c) = vals
	}
	c.src[k.path] = src
}

// typeName names a value's type in diagnostics.
func typeName(v *toml.Value) string {
	switch v.Kind {
	case toml.KindString:
		return "string"
	case toml.KindInteger:
		return "integer"
	case toml.KindFloat:
		return "float"
	case toml.KindBool:
		return "boolean"
	case toml.KindArray:
		return "array"
	case toml.KindTable:
		return "table"
	}
	return "datetime"
}

// unknownKey is the warning text for an unknown path, with the closest
// known path (Levenshtein distance 1 or 2 in code points, the first in
// key order on ties).
func unknownKey(path string) string {
	msg := "unknown key " + quote(path)
	best, bestD := "", 3
	for _, k := range keys {
		d := distance(path, k.path)
		if d > 0 && d < bestD {
			best, bestD = k.path, d
		}
	}
	if best != "" {
		msg += " (did you mean " + quote(best) + "?)"
	}
	return msg
}

// distance is the Levenshtein distance between a and b in code points.
func distance(a, b string) int {
	ra, rb := []rune(a), []rune(b)
	prev := make([]int, len(rb)+1)
	cur := make([]int, len(rb)+1)
	for j := range prev {
		prev[j] = j
	}
	for i := 1; i <= len(ra); i++ {
		cur[0] = i
		for j := 1; j <= len(rb); j++ {
			cost := 1
			if ra[i-1] == rb[j-1] {
				cost = 0
			}
			cur[j] = min(prev[j]+1, cur[j-1]+1, prev[j-1]+cost)
		}
		prev, cur = cur, prev
	}
	return prev[len(rb)]
}

func quote(s string) string { return toml.Quote(s) }
