package alpine

import "testing"

func TestParseDep(t *testing.T) {
	db := NewDatabase("x86_64")
	cases := []struct {
		spec     string
		ok       bool
		name     string
		op       int
		version  string
		tag      string
		conflict bool
	}{
		{"a", true, "a", DepMaskAny, "", "", false},
		{"!b", true, "b", DepMaskAny | VersionConflict, "", "", true},
		{"a>=2.1", true, "a", VersionGreater | VersionEqual, "2.1", "", false},
		{"a~2.4", true, "a", VersionEqual | VersionFuzzy, "2.4", "", false},
		{"a@testing", true, "a", DepMaskAny, "", "@testing", false},
		{"c@testing>=3", true, "c", VersionGreater | VersionEqual, "3", "@testing", false},
		{"so:libc.musl-x86_64.so.1", true, "so:libc.musl-x86_64.so.1", DepMaskAny, "", "", false},
		{"foo=", false, "", 0, "", "", false},
		{"foo==", false, "", 0, "", "", false},
		{"foo=invalid", false, "", 0, "", "", false},
		{"a b", false, "", 0, "", "", false},
	}
	for _, c := range cases {
		dep, ok := db.ParseDep(c.spec, true)
		if ok != c.ok {
			t.Errorf("ParseDep(%q) ok = %v, want %v", c.spec, ok, c.ok)
			continue
		}
		if !ok {
			continue
		}
		if dep.Name.Name != c.name || dep.Op != c.op || dep.Version != c.version ||
			db.TagName(dep.RepositoryTag) != c.tag || dep.Conflict() != c.conflict {
			t.Errorf("ParseDep(%q) = %q op %d ver %q tag %q", c.spec, dep.Name.Name, dep.Op, dep.Version, db.TagName(dep.RepositoryTag))
		}
		if PushDep(db, &dep) != c.spec {
			t.Errorf("PushDep(%q) = %q", c.spec, PushDep(db, &dep))
		}
	}
	_, ok := db.ParseDep("samever@testing=10", false)
	if ok {
		t.Error("tag accepted without allowTag")
	}
	if ParseWorldDep("a@tag>1") != nil || ParseWorldDep("a=x") == nil {
		t.Error("ParseWorldDep")
	}
}

func TestParseDeps(t *testing.T) {
	db := NewDatabase("x86_64")
	deps, err := db.ParseDeps("a b>1  !c\nd<=2")
	if err != nil || len(deps) != 4 || PushDeps(nil, deps) != "a b>1 !c d<=2" {
		t.Fatalf("ParseDeps = %v %q", err, PushDeps(nil, deps))
	}
	deps, err = db.ParseDeps("a b=bad")
	if err != ErrPkgVersionFormat || len(deps) != 2 || !deps[1].Broken {
		t.Fatalf("broken version: %v %d", err, len(deps))
	}
}

func TestIndexRecord(t *testing.T) {
	lines := []string{
		"C:Q1EyN5AdpAOBJWKMR89pp/C66o+OE=",
		"P:a",
		"V:1",
		"A:x86_64",
		"S:1",
		"I:2",
		"T:desc",
		"D:b so:c.so",
		"p:cmd:a=1",
		"k:10",
	}
	p := ParseRecord(lines)
	if p == nil {
		t.Fatal("ParseRecord returned nil")
	}
	if p.Name.Name != "a" || p.Version != "1" || len(p.Depends) != 2 || p.ProviderPriority != 10 || len(p.Lines) != len(lines) {
		t.Fatalf("bad package %+v", p)
	}
	want := "C:Q1EyN5AdpAOBJWKMR89pp/C66o+OE=\nP:a\nV:1\nA:x86_64\nS:1\nI:2\nT:desc\nU:\nL:\nk:10\nD:b so:c.so\np:cmd:a=1\n"
	if IndexHeader(p) != want {
		t.Fatalf("IndexHeader = %q", IndexHeader(p))
	}
	if ParseRecord([]string{"P:a", "V:1"}) != nil {
		t.Error("record without identity accepted")
	}
}
