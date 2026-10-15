package alpine

// Literal port of apk-tools v3.0.8 src/version.c (apk_version_compare,
// apk_version_match, apk_version_validate and the operator helpers) and of
// version_test_one in test/unit/version_test.c.

import (
	"bufio"
	"io"
	"strings"
)

// Version comparison results and dependency operator bits (apk_version.h).
const (
	VersionUnknown  = 0
	VersionEqual    = 1
	VersionLess     = 2
	VersionGreater  = 4
	VersionFuzzy    = 8
	VersionConflict = 16

	DepMaskAny      = VersionEqual | VersionLess | VersionGreater
	DepMaskChecksum = VersionLess | VersionGreater
)

const (
	tokenInitialDigit = iota
	tokenDigit
	tokenLetter
	tokenSuffix
	tokenSuffixNo
	tokenCommitHash
	tokenRevisionNo
	tokenEnd
	tokenInvalid
)

const (
	suffixInvalid = iota
	suffixAlpha
	suffixBeta
	suffixPre
	suffixRC
	suffixNone
	suffixCVS
	suffixSVN
	suffixGit
	suffixHg
	suffixP
)

var suffixNames = [...]string{"", "alpha", "beta", "pre", "rc", "", "cvs", "svn", "git", "hg", "p"}

type verToken struct {
	token  int
	suffix int
	number uint64
	value  string
}

func suffixValue(suf string) int {
	if len(suf) == 0 {
		return suffixInvalid
	}
	var val int
	switch suf[0] {
	case 'a':
		val = suffixAlpha
	case 'b':
		val = suffixBeta
	case 'c':
		val = suffixCVS
	case 'g':
		val = suffixGit
	case 'h':
		val = suffixHg
	case 'p':
		if len(suf) > 1 {
			val = suffixPre
		} else {
			val = suffixP
		}
	case 'r':
		val = suffixRC
	case 's':
		val = suffixSVN
	default:
		return suffixInvalid
	}
	if suf != suffixNames[val] {
		return suffixInvalid
	}
	return val
}

// blobSort is apk_blob_sort: memcmp of the common prefix, then length.
func blobSort(a, b string) int {
	return strings.Compare(a, b)
}

func tokenCmp(ta, tb *verToken) int {
	var a, b uint64
	switch ta.token {
	case tokenDigit:
		if ta.value[0] == '0' || tb.value[0] == '0' {
			return tokenStringCmp(ta, tb)
		}
		a, b = ta.number, tb.number
	case tokenInitialDigit, tokenSuffixNo, tokenRevisionNo:
		a, b = ta.number, tb.number
	case tokenLetter:
		a, b = uint64(ta.value[0]), uint64(tb.value[0])
	case tokenSuffix:
		a, b = uint64(ta.suffix), uint64(tb.suffix)
	default:
		return tokenStringCmp(ta, tb)
	}
	if a < b {
		return VersionLess
	}
	if a > b {
		return VersionGreater
	}
	return VersionEqual
}

func tokenStringCmp(ta, tb *verToken) int {
	r := blobSort(ta.value, tb.value)
	if r < 0 {
		return VersionLess
	}
	if r > 0 {
		return VersionGreater
	}
	return VersionEqual
}

func tokenParseDigits(t *verToken, b *string) {
	start := *b
	t.number = blobPullUint(b, 10)
	t.value = start[:len(start)-len(*b)]
	if len(t.value) == 0 {
		t.token = tokenInvalid
	}
}

func tokenFirst(t *verToken, b *string) {
	t.token = tokenInitialDigit
	tokenParseDigits(t, b)
}

func tokenNext(t *verToken, b *string) {
	if len(*b) == 0 {
		t.token = tokenEnd
		return
	}
	c := (*b)[0]
	switch {
	case c >= 'a' && c <= 'z':
		if t.token > tokenDigit {
			t.token = tokenInvalid
			return
		}
		t.value = (*b)[:1]
		t.token = tokenLetter
		*b = (*b)[1:]
	case c == '.' || (c >= '0' && c <= '9'):
		if c == '.' {
			if t.token > tokenDigit {
				t.token = tokenInvalid
				return
			}
			*b = (*b)[1:]
		}
		switch t.token {
		case tokenInitialDigit, tokenDigit:
			t.token = tokenDigit
		case tokenSuffix:
			t.token = tokenSuffixNo
		default:
			t.token = tokenInvalid
			return
		}
		tokenParseDigits(t, b)
	case c == '_':
		if t.token > tokenSuffixNo {
			t.token = tokenInvalid
			return
		}
		*b = (*b)[1:]
		t.value, *b = blobSpn(*b, ctypeVersionSuffix)
		t.suffix = suffixValue(t.value)
		if t.suffix == suffixInvalid {
			t.token = tokenInvalid
			return
		}
		t.token = tokenSuffix
	case c == '~':
		if t.token >= tokenCommitHash {
			t.token = tokenInvalid
			return
		}
		*b = (*b)[1:]
		t.value, *b = blobSpn(*b, ctypeHexDigit)
		if len(t.value) == 0 {
			t.token = tokenInvalid
			return
		}
		t.token = tokenCommitHash
	case c == '-':
		if t.token >= tokenRevisionNo {
			t.token = tokenInvalid
			return
		}
		if !strings.HasPrefix(*b, "-r") {
			t.token = tokenInvalid
			return
		}
		*b = (*b)[2:]
		t.token = tokenRevisionNo
		tokenParseDigits(t, b)
	default:
		t.token = tokenInvalid
	}
}

// VersionOpString is apk_version_op_string.
func VersionOpString(op int) string {
	switch op &^ VersionConflict {
	case VersionLess:
		return "<"
	case VersionLess | VersionEqual:
		return "<="
	case VersionLess | VersionEqual | VersionFuzzy:
		return "<~"
	case VersionEqual | VersionFuzzy, VersionFuzzy:
		return "~"
	case VersionEqual:
		return "="
	case VersionGreater | VersionEqual:
		return ">="
	case VersionGreater | VersionEqual | VersionFuzzy:
		return ">~"
	case VersionGreater:
		return ">"
	case DepMaskChecksum:
		return "><"
	case DepMaskAny:
		return ""
	}
	return "?"
}

// VersionResultMask is apk_version_result_mask_blob.
func VersionResultMask(op string) int {
	r := 0
	for i := range len(op) {
		switch op[i] {
		case '<':
			r |= VersionLess
		case '>':
			r |= VersionGreater
		case '=':
			r |= VersionEqual
		case '~':
			r |= VersionFuzzy | VersionEqual
		default:
			return 0
		}
	}
	return r
}

// VersionValidate is apk_version_validate.
func VersionValidate(ver string) bool {
	var t verToken
	tokenFirst(&t, &ver)
	for t.token < tokenEnd {
		tokenNext(&t, &ver)
	}
	return t.token == tokenEnd
}

func versionCompareFuzzy(a, b string, fuzzy bool) int {
	var ta, tb verToken
	tokenFirst(&ta, &a)
	tokenFirst(&tb, &b)
	for ta.token == tb.token && ta.token < tokenEnd {
		r := tokenCmp(&ta, &tb)
		if r != VersionEqual {
			return r
		}
		tokenNext(&ta, &a)
		tokenNext(&tb, &b)
	}
	if ta.token == tb.token {
		return VersionEqual
	}
	if tb.token == tokenEnd && fuzzy {
		return VersionEqual
	}
	if ta.token == tokenSuffix && ta.suffix < suffixNone {
		return VersionLess
	}
	if tb.token == tokenSuffix && tb.suffix < suffixNone {
		return VersionGreater
	}
	if ta.token > tb.token {
		return VersionLess
	}
	if tb.token > ta.token {
		return VersionGreater
	}
	return VersionEqual
}

// VersionCompare is apk_version_compare: VersionLess, VersionEqual or
// VersionGreater.
func VersionCompare(a, b string) int {
	return versionCompareFuzzy(a, b, false)
}

// VersionMatch is apk_version_match: whether "a op b" holds.
func VersionMatch(a string, op int, b string) bool {
	ok := false
	if op&DepMaskAny == DepMaskAny || versionCompareFuzzy(a, b, op&VersionFuzzy != 0)&op != 0 {
		ok = true
	}
	if op&VersionConflict != 0 {
		ok = !ok
	}
	return ok
}

// blobTrim is apk_blob_trim: trailing isspace characters removed.
func blobTrim(s string) string {
	for len(s) > 0 && isSpace(s[len(s)-1]) {
		s = s[:len(s)-1]
	}
	return s
}

func isSpace(c byte) bool {
	return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r'
}

// VersionTestLine is version_test_one of test/unit/version_test.c. It
// returns whether the line passed and the trimmed line it reports.
func VersionTestLine(arg string) (bool, string) {
	i := strings.Index(arg, "#")
	if i >= 0 {
		arg = arg[:i]
	}
	arg = blobTrim(arg)
	if len(arg) == 0 {
		return true, arg
	}
	var ok, invert bool
	ver1, op, found := strings.Cut(arg, " ")
	var ver2 string
	found2 := false
	if found {
		op, ver2, found2 = strings.Cut(op, " ")
	}
	if found && found2 {
		op, invert = strings.CutPrefix(op, "!")
		ok = VersionMatch(ver1, VersionResultMask(op), ver2)
	} else {
		ver1, invert = strings.CutPrefix(arg, "!")
		ok = VersionValidate(ver1)
	}
	if invert {
		ok = !ok
	}
	return ok, arg
}

// RunVersionTest applies VersionTestLine to every line of r, writing
// `FAIL: <line>` for each failure. It reports whether nothing failed.
func RunVersionTest(r io.Reader, w io.Writer) (bool, error) {
	data, err := io.ReadAll(bufio.NewReader(r))
	if err != nil {
		return false, err
	}
	allOK := true
	bw := bufio.NewWriter(w)
	for _, line := range strings.Split(string(data), "\n") {
		ok, trimmed := VersionTestLine(line)
		if !ok {
			allOK = false
			bw.WriteString("FAIL: " + trimmed + "\n")
		}
	}
	return allOK, bw.Flush()
}
