package recipe

import (
	"bytes"
	"os"
	"path/filepath"
	"runtime"
	"testing"
)

func TestVersionCompare(t *testing.T) {
	cases := []struct {
		a, b string
		want int
	}{
		{"1.0", "1.0", VersionEqual},
		{"1.0", "1.1", VersionLess},
		{"2.34", "0.1.0_alpha", VersionGreater},
		{"1.1", "1.1_alpha1", VersionGreater},
		{"1.0.4-r3", "1.0.4-r4", VersionLess},
		{"1.0", "1.0bc", VersionLess},
		{"1.01", "1.1", VersionLess},
		{"1.0_rc1", "1.0", VersionLess},
		{"1.0_p1", "1.0", VersionGreater},
		{"1.0~abc", "1.0", VersionGreater},
	}
	for _, c := range cases {
		got := VersionCompare(c.a, c.b)
		if got != c.want {
			t.Errorf("VersionCompare(%q, %q) = %d, want %d", c.a, c.b, got, c.want)
		}
	}
}

func TestVersionValidateAndMatch(t *testing.T) {
	for _, v := range []string{"1", "1.2.3", "1.2a", "1.2_alpha3_p4", "1.0~cafe-r2", "0"} {
		if !VersionValidate(v) {
			t.Errorf("VersionValidate(%q) = false", v)
		}
	}
	for _, v := range []string{"", "a", "1.", "1_foo", "1-r", "1.0~", "1a.2", "1-r1-r2"} {
		if VersionValidate(v) {
			t.Errorf("VersionValidate(%q) = true", v)
		}
	}
	if !VersionMatch("3.8.1", VersionResultMask("~"), "3.8") {
		t.Error("3.8.1 ~ 3.8 should match")
	}
	if VersionMatch("3.6", VersionResultMask("~"), "3.8") {
		t.Error("3.6 ~ 3.8 should not match")
	}
	if !VersionMatch("2", VersionConflict|VersionLess, "1") {
		t.Error("2 !< 1 should match")
	}
	if VersionOpString(VersionGreater|VersionEqual) != ">=" || VersionOpString(DepMaskAny) != "" {
		t.Error("VersionOpString")
	}
}

// The pinned apk-tools clone's version.data, when present, must pass.
func TestVersionData(t *testing.T) {
	_, file, _, _ := runtime.Caller(0)
	p := filepath.Join(filepath.Dir(file), "../../../../../reference/ram-env/repos/alpine__apk-tools/test/unit/version.data")
	explicit := os.Getenv("STING_APK_VERSION_DATA")
	if explicit != "" {
		p = explicit
	}
	data, err := os.ReadFile(p)
	if err != nil {
		if explicit != "" {
			t.Fatal(err)
		}
		t.Skip("apk-tools clone not available")
	}
	var out bytes.Buffer
	ok, err := RunVersionTest(bytes.NewReader(data), &out)
	if err != nil || !ok {
		t.Fatalf("version.data failed: %v\n%s", err, out.String())
	}
}

func TestVersionTestLine(t *testing.T) {
	ok, line := VersionTestLine("1.0 < 1.0bc\t\t# invalid")
	if !ok || line != "1.0 < 1.0bc" {
		t.Errorf("got %v %q", ok, line)
	}
	ok, line = VersionTestLine("1.0 > 2.0")
	if ok || line != "1.0 > 2.0" {
		t.Errorf("got %v %q", ok, line)
	}
	ok, line = VersionTestLine("   # comment")
	if !ok || line != "" {
		t.Errorf("comment line: got %v %q", ok, line)
	}
}
