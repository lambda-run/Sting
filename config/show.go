package config

import (
	"strconv"
	"strings"

	"github.com/lambda-run/Sting/toml"
)

// TOML renders the effective configuration as `sting config show` prints
// it: tables and keys in default-config.toml order, every [header] (even
// an empty one) after a blank line, hooks keys only when set, and with
// sources each value followed by two spaces and "# <source>".
func (c *Config) TOML(sources bool) string {
	var b strings.Builder
	header := ""
	for _, k := range keys {
		if k.typ == typeTable {
			if k.header {
				header = k.path
				b.WriteString("\n[" + k.path + "]\n")
			}
			continue
		}
		val, set := c.format(k)
		if !set {
			continue
		}
		name := k.path
		if header != "" {
			name = strings.TrimPrefix(k.path, header+".")
		}
		b.WriteString(name + " = " + val)
		if sources {
			b.WriteString("  # " + c.src[k.path])
		}
		b.WriteByte('\n')
	}
	return b.String()
}

// JSON renders the effective configuration as canonical tagged JSON (the
// `sting toml` format) with a trailing newline.
func (c *Config) JSON() []byte {
	doc, err := toml.Parse([]byte(c.TOML(false)))
	if err != nil {
		panic("config: show output does not parse: " + err.Error())
	}
	return append(doc.TaggedJSON(), '\n')
}

// format renders k's value as TOML; set is false for an unset hooks key.
func (c *Config) format(k *key) (val string, set bool) {
	switch k.typ {
	case typeString:
		return quote(*k.str(c)), true
	case typeInt:
		return strconv.Itoa(*k.num(c)), true
	case typeBool:
		return strconv.FormatBool(*k.flag(c)), true
	case typeStrings:
		return quoteList(*k.list(c)), true
	}
	h := k.hook(c)
	if !h.Set {
		return "", false
	}
	if !h.Array {
		return quote(h.Actions[0]), true
	}
	return quoteList(h.Actions), true
}

// quoteList renders strings as a TOML array: ["a", "b"].
func quoteList(vs []string) string {
	q := make([]string, len(vs))
	for i, a := range vs {
		q[i] = quote(a)
	}
	return "[" + strings.Join(q, ", ") + "]"
}
