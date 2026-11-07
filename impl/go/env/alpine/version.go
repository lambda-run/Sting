package alpine

import (
	"io"
	"strings"

	"github.com/lambda-run/Sting/env/alpine/recipe"
)

const (
	VersionUnknown  = recipe.VersionUnknown
	VersionEqual    = recipe.VersionEqual
	VersionLess     = recipe.VersionLess
	VersionGreater  = recipe.VersionGreater
	VersionFuzzy    = recipe.VersionFuzzy
	VersionConflict = recipe.VersionConflict
	DepMaskAny      = recipe.DepMaskAny
	DepMaskChecksum = recipe.DepMaskChecksum
)

func VersionOpString(op int) string                         { return recipe.VersionOpString(op) }
func VersionResultMask(op string) int                       { return recipe.VersionResultMask(op) }
func VersionValidate(ver string) bool                       { return recipe.VersionValidate(ver) }
func VersionCompare(a, b string) int                        { return recipe.VersionCompare(a, b) }
func VersionMatch(a string, op int, b string) bool          { return recipe.VersionMatch(a, op, b) }
func VersionTestLine(arg string) (bool, string)             { return recipe.VersionTestLine(arg) }
func RunVersionTest(r io.Reader, w io.Writer) (bool, error) { return recipe.RunVersionTest(r, w) }

func blobTrim(s string) string { return strings.TrimRight(s, " \t\n\r\v\f") }
