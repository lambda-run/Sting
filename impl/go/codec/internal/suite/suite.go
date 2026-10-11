// Package suite locates the pinned decoder conformance suites for the codec
// tests.
package suite

import (
	"crypto/sha256"
	"encoding/hex"
	"os"
	"path/filepath"
	"testing"
)

// Dir returns reference/ram-env/repos/<rel> from $STING_RAMENV_REPOS, this
// checkout's reference/ or the main checkout's (when run from a worktree),
// or skips the test when the clone is missing.
func Dir(t testing.TB, rel string) string {
	t.Helper()
	for _, root := range []string{
		os.Getenv("STING_RAMENV_REPOS"),
		"../../../../reference/ram-env/repos",
		"../../../../../../reference/ram-env/repos",
	} {
		if root == "" {
			continue
		}
		d := filepath.Join(root, rel)
		_, err := os.Stat(d)
		if err == nil {
			return d
		}
	}
	t.Skipf("%s not found (run reference/ram-env/fetch.sh or set STING_RAMENV_REPOS)", rel)
	return ""
}

// Sum is the hex SHA-256 of b.
func Sum(b []byte) string {
	s := sha256.Sum256(b)
	return hex.EncodeToString(s[:])
}
