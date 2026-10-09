package agent

import (
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"sort"
	"strings"
	"unicode/utf8"
)

// schema is the JSON Schema subset the tool definitions use: object,
// string, integer and boolean types, properties, required,
// additionalProperties, enum, minLength, minimum and maximum. Keywords
// outside the subset are rejected when the schema is compiled, so a tool
// definition can never claim a constraint that is not enforced.
type schema struct {
	Type                 string             `json:"type"`
	Description          string             `json:"description,omitempty"`
	Properties           map[string]*schema `json:"properties,omitempty"`
	Required             []string           `json:"required,omitempty"`
	AdditionalProperties *bool              `json:"additionalProperties,omitempty"`
	Enum                 []string           `json:"enum,omitempty"`
	MinLength            *int               `json:"minLength,omitempty"`
	Minimum              *int64             `json:"minimum,omitempty"`
	Maximum              *int64             `json:"maximum,omitempty"`
}

func compileSchema(raw json.RawMessage) (*schema, error) {
	var s schema
	dec := json.NewDecoder(bytes.NewReader(raw))
	dec.DisallowUnknownFields()
	err := dec.Decode(&s)
	if err != nil {
		return nil, fmt.Errorf("tool schema: %w", err)
	}
	return &s, nil
}

// validate checks args against s and returns every violation.
func (s *schema) validate(args json.RawMessage) error {
	dec := json.NewDecoder(bytes.NewReader(args))
	dec.UseNumber()
	var v any
	err := dec.Decode(&v)
	if err != nil {
		return fmt.Errorf("arguments are not JSON: %w", err)
	}
	if dec.More() {
		return errors.New("arguments contain trailing data")
	}
	var errs []string
	s.check("", v, &errs)
	if len(errs) > 0 {
		return errors.New(strings.Join(errs, "; "))
	}
	return nil
}

func (s *schema) check(path string, v any, errs *[]string) {
	at := path
	if at == "" {
		at = "arguments"
	}
	fail := func(format string, a ...any) {
		*errs = append(*errs, at+": "+fmt.Sprintf(format, a...))
	}
	switch s.Type {
	case "object":
		obj, ok := v.(map[string]any)
		if !ok {
			fail("must be an object")
			return
		}
		for _, r := range s.Required {
			_, present := obj[r]
			if !present {
				fail("missing required property %q", r)
			}
		}
		keys := make([]string, 0, len(obj))
		for k := range obj {
			keys = append(keys, k)
		}
		sort.Strings(keys)
		for _, k := range keys {
			p := s.Properties[k]
			if p == nil {
				if s.AdditionalProperties != nil && !*s.AdditionalProperties {
					fail("unknown property %q", k)
				}
				continue
			}
			p.check(joinPath(path, k), obj[k], errs)
		}
	case "string":
		str, ok := v.(string)
		if !ok {
			fail("must be a string")
			return
		}
		if s.MinLength != nil && utf8.RuneCountInString(str) < *s.MinLength {
			fail("must be at least %d characters", *s.MinLength)
		}
		if len(s.Enum) > 0 && !contains(s.Enum, str) {
			fail("must be one of %s", strings.Join(s.Enum, ", "))
		}
	case "integer":
		num, ok := v.(json.Number)
		if !ok {
			fail("must be an integer")
			return
		}
		n, err := num.Int64()
		if err != nil {
			fail("must be an integer, got %s", num)
			return
		}
		if s.Minimum != nil && n < *s.Minimum {
			fail("must be >= %d", *s.Minimum)
		}
		if s.Maximum != nil && n > *s.Maximum {
			fail("must be <= %d", *s.Maximum)
		}
	case "boolean":
		_, ok := v.(bool)
		if !ok {
			fail("must be a boolean")
		}
	default:
		fail("schema type %q is not supported", s.Type)
	}
}

func joinPath(path, k string) string {
	if path == "" {
		return k
	}
	return path + "." + k
}

func contains(list []string, s string) bool {
	for _, x := range list {
		if x == s {
			return true
		}
	}
	return false
}
