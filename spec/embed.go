// Package spec exposes the shared contract files that Go code embeds, so
// spec/ stays the single source of truth for both implementations.
package spec

import _ "embed"

// StingBash is spec/sting.bash, the persistent shell bootstrap.
//
//go:embed sting.bash
var StingBash string

// DefaultConfig is spec/default-config.toml: the configuration defaults and
// the template `sting config init` writes.
//
//go:embed default-config.toml
var DefaultConfig string
