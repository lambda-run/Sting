package recipe

import (
	"errors"
	"reflect"
	"testing"
)

func TestRepositories(t *testing.T) {
	const mirror = "https://mirror.invalid/alpine"
	repos, elems, key := ExpandRepositories([]string{
		"main", "set -default rel=edge", "set rel=v3.24",
		"@test https://repo.invalid/${rel}/${APK_ARCH} testing community",
		"ndx @local file:///srv/repo/APKINDEX.tar.gz", "v2 /local/repo/",
	}, mirror, "3.24", "aarch64")
	want := []Repo{
		{"", TypeV2, mirror + "/v3.24/main"},
		{"@test", TypeV2, "https://repo.invalid/v3.24/aarch64/testing"},
		{"@test", TypeV2, "https://repo.invalid/v3.24/aarch64/community"},
		{"@local", TypeNDX, "file:///srv/repo/APKINDEX.tar.gz"},
		{"", TypeV2, "/local/repo"},
	}
	if key != nil || len(elems) != 0 || !reflect.DeepEqual(repos, want) {
		t.Fatalf("got %+v, %+v, %v", repos, elems, key)
	}
	if repos[0].IndexURL("aarch64") != mirror+"/v3.24/main/aarch64/APKINDEX.tar.gz" ||
		repos[3].PackageURL("aarch64", "a", "1-r0") != "file:///srv/repo/a-1-r0.apk" || !repos[3].Local() {
		t.Fatal("architecture, index, or local-package URL changed")
	}
	_, elems, _ = ExpandRepositories([]string{"main", "main", "v3 https://repo.invalid/x", "https://repo.invalid/${missing}"}, mirror, "edge", "x86_64")
	if len(elems) != 3 || elems[0].Index != 1 || elems[1].Index != 2 || elems[2].Index != 3 {
		t.Fatalf("element errors: %+v", elems)
	}
	_, _, key = ExpandRepositories(nil, mirror, "edge", "x86_64")
	if key == nil || key.Error() != "must have between 1 and 32 repositories, got 0" {
		t.Fatal(key)
	}
	got := RepositoriesFile([]string{"main", "@test https://repo.invalid/x"}, mirror, "edge")
	if got != mirror+"/edge/main\n@test https://repo.invalid/x\n" {
		t.Fatal(got)
	}
}

func TestWorldDependency(t *testing.T) {
	for _, s := range []string{"busybox", "!busybox", "a@edge>=1-r2", "a~1.2", "a=1.2_alpha3", "a==1", "a><checksum", "a \n"} {
		err := ParseWorldDep(s)
		if err != nil {
			t.Errorf("%q: %v", s, err)
		}
	}
	for _, s := range []string{"", "a b", "a>=", "a=not-a-version", "a~", "a=1-r"} {
		err := ParseWorldDep(s)
		if !errors.Is(err, ErrDependencyFormat) {
			t.Errorf("%q: %v", s, err)
		}
	}
}

func TestArchitectureIsExplicit(t *testing.T) {
	for _, arch := range []string{"aarch64", "x86_64"} {
		got, err := Arch(arch)
		if err != nil || got != arch {
			t.Fatalf("%q: %q, %v", arch, got, err)
		}
	}
	// A Darwin host machine string is not silently adopted as a verified
	// Linux execution target. Backend target selection remains separate.
	for _, arch := range []string{"", "arm64", "amd64", "riscv64"} {
		_, err := Arch(arch)
		if err == nil {
			t.Fatalf("accepted unselected target %q", arch)
		}
	}
}
