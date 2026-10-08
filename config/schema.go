package config

import (
	"strconv"
	"strings"

	"github.com/lambda-run/Sting/hooks"
)

// Config is the effective configuration: every key of spec/config.md.
type Config struct {
	Model     string
	Agent     Agent
	Judge     Judge
	Sandbox   Sandbox
	Env       Env
	Providers Providers
	Proxy     Proxy
	History   History
	Hooks     Hooks

	// Files lists the default layer and the file layers in precedence
	// order, lowest first (`sting config path`).
	Files []File

	src map[string]string // key path -> source, for `config show`
}

// Agent is the [agent] table.
type Agent struct {
	MaxTokens   int // output tokens per model call
	BashTimeout int // seconds; the bash tool's default timeout_s
}

// Judge is the [judge] table.
type Judge struct {
	Enabled     bool   // false: done is checked mechanically only
	Model       string // "" = the agent's model
	SpecChecks  bool   // verifier-written specification checks
	MaxFailures int    // failed verdicts that end a task as failed
}

// Sandbox is the [sandbox] table.
type Sandbox struct {
	Enabled   bool
	Network   bool
	Size      string // validated by ParseSize
	Root      string // "env" or "host"
	Pool      int    // parked sandboxes
	RAMBudget string // validated by ParseSize; percent of MemTotal
}

// Env is the [env] table (spec/env.md).
type Env struct {
	Alpine       string   // "N.N" or "edge"
	Mirror       string   // http:// or https:// URL
	Repositories []string // names or apk repositories lines
	Packages     []string // world entries
	NixCache     string   // http:// or https:// URL
	NixKeys      []string // name:base64 of 32 bytes
	Store        string   // "ram" or "disk"
	RAMStoreMax  string   // validated by ParseSize; percent of MemTotal
	Scripts      bool
	HostPaths    []string // absolute paths
	HomeFiles    []string // paths relative to $HOME
	User         string   // "root" or "self"
	Keep         int      // generations kept per ref
	IndexTTL     int      // seconds
}

// Providers holds the [providers.*] tables.
type Providers struct {
	Anthropic, OpenAI, Codex Provider
}

// Provider is one [providers.<name>] table.
type Provider struct {
	BaseURL string // starts with http:// or https://
}

// Proxy is the [proxy] table.
type Proxy struct {
	Listen     string // host:port
	PerAccount int
}

// History is the [history] table.
type History struct {
	Size int // lines kept; 0 keeps no history
}

// Hooks is the [hooks] table: the ten slot stacks and the event hooks.
type Hooks struct {
	Slots [hooks.Slots]Hook     // Slots[0] is f1
	On    [len(eventNames)]Hook // in hooks.Events order
}

// eventNames mirrors hooks.Events (an array length must be constant).
var eventNames = [...]string{hooks.EventShellFail, hooks.EventShellDone, hooks.EventLLMDone, hooks.EventAgentDone, hooks.EventAgentFailed}

// Hook is one hooks key. Actions are validated hooks.ParseAction input,
// listed bottom to top; Array records whether the value was written as an
// array (a string is a one-action stack), so `config show` prints it back
// the way it was written.
type Hook struct {
	Set     bool
	Array   bool
	Actions []string
}

// File is one configuration layer.
type File struct {
	Layer string // "default", "system" or "user"
	Path  string // "(built in)" for the defaults
	State string // "loaded", "missing" or "invalid"
}

// File states.
const (
	StateLoaded  = "loaded"
	StateMissing = "missing"
	StateInvalid = "invalid"
)

// Source returns where the value of the key at path came from: "default",
// "<file>:<line>", "$NAME" or "--set"; "" for a key that is not set.
func (c *Config) Source(path string) string { return c.src[path] }

// Bases are the providers' base URLs; llm.Bases has the same shape, so
// callers convert with llm.Bases(c.Bases()).
type Bases struct {
	Anthropic, OpenAI, Codex string
}

// Bases returns the providers' base URLs for llm.NewClient and the proxy.
func (c *Config) Bases() Bases {
	return Bases{Anthropic: c.Providers.Anthropic.BaseURL, OpenAI: c.Providers.OpenAI.BaseURL, Codex: c.Providers.Codex.BaseURL}
}

// HookSet builds the hotkey and event stacks from the [hooks] table.
func (c *Config) HookSet() *hooks.Set {
	s := &hooks.Set{}
	push := func(t hooks.Target, h Hook) {
		for _, raw := range h.Actions {
			a, err := hooks.ParseAction(raw)
			if err != nil {
				panic("config: unvalidated hook action " + raw) // Load validated it
			}
			s.Push(t, a)
		}
	}
	for i, h := range c.Hooks.Slots {
		push(hooks.Target{Slot: i + 1}, h)
	}
	for i, h := range c.Hooks.On {
		push(hooks.Target{Event: eventNames[i]}, h)
	}
	return s
}

// Value types of the schema.
type valueType int

const (
	typeTable valueType = iota
	typeString
	typeInt
	typeBool
	typeHook
	typeStrings // array of strings
)

// key is one known path: a table or a leaf with its type, validation,
// environment variable and place in Config.
type key struct {
	path   string
	typ    valueType
	header bool   // a table printed as a [header] by config show
	env    string // environment variable of the env layer
	min    int64  // integer range, inclusive
	max    int64
	check  func(string) string // string validation: the reason, or ""
	str    func(*Config) *string
	num    func(*Config) *int
	flag   func(*Config) *bool
	hook   func(*Config) *Hook
	list   func(*Config) *[]string
	// checkList validates an array of strings: per-element reasons
	// (index ≥ 0) and whole-key reasons (index -1), in report order.
	checkList func(c *Config, vals []string) []listProblem
}

// keys is every known path, tables before their keys, in the order of
// default-config.toml and the spec's key table. It is the order of
// `config show` and of the did-you-mean candidates.
var keys = buildKeys()

var byPath = func() map[string]*key {
	m := make(map[string]*key, len(keys))
	for _, k := range keys {
		m[k.path] = k
	}
	return m
}()

func buildKeys() []*key {
	ks := []*key{
		{path: "model", typ: typeString, env: "STING_MODEL", check: checkModel, str: func(c *Config) *string { return &c.Model }},
		{path: "agent", typ: typeTable, header: true},
		{path: "agent.max_tokens", typ: typeInt, min: 1, max: 1000000, num: func(c *Config) *int { return &c.Agent.MaxTokens }},
		{path: "agent.bash_timeout", typ: typeInt, min: 1, max: 1800, num: func(c *Config) *int { return &c.Agent.BashTimeout }},
		{path: "judge", typ: typeTable, header: true},
		{path: "judge.enabled", typ: typeBool, flag: func(c *Config) *bool { return &c.Judge.Enabled }},
		{path: "judge.model", typ: typeString, check: checkJudgeModel, str: func(c *Config) *string { return &c.Judge.Model }},
		{path: "judge.spec_checks", typ: typeBool, flag: func(c *Config) *bool { return &c.Judge.SpecChecks }},
		{path: "judge.max_failures", typ: typeInt, min: 1, max: 100, num: func(c *Config) *int { return &c.Judge.MaxFailures }},
		{path: "sandbox", typ: typeTable, header: true},
		{path: "sandbox.enabled", typ: typeBool, flag: func(c *Config) *bool { return &c.Sandbox.Enabled }},
		{path: "sandbox.network", typ: typeBool, flag: func(c *Config) *bool { return &c.Sandbox.Network }},
		{path: "sandbox.size", typ: typeString, check: checkSize, str: func(c *Config) *string { return &c.Sandbox.Size }},
		{path: "sandbox.root", typ: typeString, check: checkOneOf("env", "host"), str: func(c *Config) *string { return &c.Sandbox.Root }},
		{path: "sandbox.pool", typ: typeInt, min: 0, max: 16, num: func(c *Config) *int { return &c.Sandbox.Pool }},
		{path: "sandbox.ram_budget", typ: typeString, check: checkSize, str: func(c *Config) *string { return &c.Sandbox.RAMBudget }},
		{path: "env", typ: typeTable, header: true},
		{path: "env.alpine", typ: typeString, check: checkAlpine, str: func(c *Config) *string { return &c.Env.Alpine }},
		{path: "env.mirror", typ: typeString, check: checkURL, str: func(c *Config) *string { return &c.Env.Mirror }},
		{path: "env.repositories", typ: typeStrings, checkList: checkRepositories, list: func(c *Config) *[]string { return &c.Env.Repositories }},
		{path: "env.packages", typ: typeStrings, checkList: eachElem(checkPackage), list: func(c *Config) *[]string { return &c.Env.Packages }},
		{path: "env.nix_cache", typ: typeString, check: checkURL, str: func(c *Config) *string { return &c.Env.NixCache }},
		{path: "env.nix_keys", typ: typeStrings, checkList: eachElem(checkNixKey), list: func(c *Config) *[]string { return &c.Env.NixKeys }},
		{path: "env.store", typ: typeString, check: checkOneOf("ram", "disk"), str: func(c *Config) *string { return &c.Env.Store }},
		{path: "env.ram_store_max", typ: typeString, check: checkSize, str: func(c *Config) *string { return &c.Env.RAMStoreMax }},
		{path: "env.scripts", typ: typeBool, flag: func(c *Config) *bool { return &c.Env.Scripts }},
		{path: "env.host_paths", typ: typeStrings, checkList: eachElem(checkHostPath), list: func(c *Config) *[]string { return &c.Env.HostPaths }},
		{path: "env.home_files", typ: typeStrings, checkList: eachElem(checkHomeFile), list: func(c *Config) *[]string { return &c.Env.HomeFiles }},
		{path: "env.user", typ: typeString, check: checkOneOf("root", "self"), str: func(c *Config) *string { return &c.Env.User }},
		{path: "env.keep", typ: typeInt, min: 1, max: 1000, num: func(c *Config) *int { return &c.Env.Keep }},
		{path: "env.index_ttl", typ: typeInt, min: 0, max: 604800, num: func(c *Config) *int { return &c.Env.IndexTTL }},
		{path: "providers", typ: typeTable},
		{path: "providers.anthropic", typ: typeTable, header: true},
		{path: "providers.anthropic.base_url", typ: typeString, env: "STING_ANTHROPIC_BASE_URL", check: checkURL, str: func(c *Config) *string { return &c.Providers.Anthropic.BaseURL }},
		{path: "providers.openai", typ: typeTable, header: true},
		{path: "providers.openai.base_url", typ: typeString, env: "STING_OPENAI_BASE_URL", check: checkURL, str: func(c *Config) *string { return &c.Providers.OpenAI.BaseURL }},
		{path: "providers.codex", typ: typeTable, header: true},
		{path: "providers.codex.base_url", typ: typeString, env: "STING_CODEX_BASE_URL", check: checkURL, str: func(c *Config) *string { return &c.Providers.Codex.BaseURL }},
		{path: "proxy", typ: typeTable, header: true},
		{path: "proxy.listen", typ: typeString, check: checkHostPort, str: func(c *Config) *string { return &c.Proxy.Listen }},
		{path: "proxy.per_account", typ: typeInt, min: 1, max: 64, num: func(c *Config) *int { return &c.Proxy.PerAccount }},
		{path: "history", typ: typeTable, header: true},
		{path: "history.size", typ: typeInt, min: 0, max: 100000, num: func(c *Config) *int { return &c.History.Size }},
		{path: "hooks", typ: typeTable, header: true},
	}
	for i := range hooks.Slots {
		ks = append(ks, &key{path: "hooks.f" + strconv.Itoa(i+1), typ: typeHook, hook: func(c *Config) *Hook { return &c.Hooks.Slots[i] }})
	}
	ks = append(ks, &key{path: "hooks.on", typ: typeTable, header: true})
	seen := map[string]bool{}
	for i, e := range eventNames {
		group, _, _ := strings.Cut(e, ".")
		if !seen[group] {
			seen[group] = true
			ks = append(ks, &key{path: "hooks.on." + group, typ: typeTable})
		}
		ks = append(ks, &key{path: "hooks.on." + e, typ: typeHook, hook: func(c *Config) *Hook { return &c.Hooks.On[i] }})
	}
	return ks
}

func checkModel(v string) string {
	for _, p := range []string{"anthropic/", "openai/"} {
		if len(v) > len(p) && strings.HasPrefix(v, p) {
			return ""
		}
	}
	return quote(v) + " is not anthropic/<id> or openai/<id>"
}

func checkJudgeModel(v string) string {
	if v == "" {
		return ""
	}
	return checkModel(v)
}

func checkSize(v string) string {
	_, _, ok := ParseSize(v)
	if ok {
		return ""
	}
	return quote(v) + " is not a size (N%, or bytes with an optional k, M, G or T suffix)"
}

func checkURL(v string) string {
	if strings.HasPrefix(v, "http://") || strings.HasPrefix(v, "https://") {
		return ""
	}
	return quote(v) + " is not an http:// or https:// URL"
}

func checkHostPort(v string) string {
	if validHostPort(v) {
		return ""
	}
	return quote(v) + " is not host:port"
}

// validHostPort accepts host:port with a non-empty host free of ':', '['
// and ']', or [v6]:port with a non-empty bracketed part free of ']'; the
// port is 1 to 5 digits with a value from 1 to 65535.
func validHostPort(v string) bool {
	i := strings.LastIndexByte(v, ':')
	if i < 0 {
		return false
	}
	host, port := v[:i], v[i+1:]
	if len(port) == 0 || len(port) > 5 || strings.Trim(port, "0123456789") != "" {
		return false
	}
	n, _ := strconv.Atoi(port)
	if n < 1 || n > 65535 {
		return false
	}
	inner, ok := strings.CutPrefix(host, "[")
	if ok {
		inner, ok = strings.CutSuffix(inner, "]")
		return ok && inner != "" && !strings.Contains(inner, "]")
	}
	return host != "" && !strings.ContainsAny(host, ":[]")
}

// ParseSize reads a sandbox.size value: "N%" with N from 1 to 100 (a share
// of MemAvailable, returned as percent), or N bytes with an optional k, M,
// G or T suffix (1024-based, returned as bytes), N ≥ 1 and the product
// within int64. Exactly one of bytes and percent is non-zero when ok.
func ParseSize(s string) (bytes int64, percent int, ok bool) {
	num, pct := strings.CutSuffix(s, "%")
	shift := 0
	if !pct && s != "" {
		switch s[len(s)-1] {
		case 'k':
			shift = 10
		case 'M':
			shift = 20
		case 'G':
			shift = 30
		case 'T':
			shift = 40
		}
		if shift != 0 {
			num = s[:len(s)-1]
		}
	}
	if num == "" || strings.Trim(num, "0123456789") != "" {
		return 0, 0, false
	}
	n, err := strconv.ParseInt(num, 10, 64)
	if err != nil || n < 1 {
		return 0, 0, false
	}
	if pct {
		if n > 100 {
			return 0, 0, false
		}
		return 0, int(n), true
	}
	if n > (1<<63-1)>>shift {
		return 0, 0, false
	}
	return n << shift, 0, true
}
