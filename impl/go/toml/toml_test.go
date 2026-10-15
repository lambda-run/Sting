package toml

import (
	"bufio"
	"encoding/json"
	"errors"
	"math"
	"os"
	"path/filepath"
	"reflect"
	"strconv"
	"strings"
	"testing"
	"time"
)

// suiteDirs are where the toml-test clone may live: $TOML_TEST_DIR, this
// checkout's reference/, or the main checkout's when run from a worktree.
var suiteDirs = []string{
	os.Getenv("TOML_TEST_DIR"),
	"../../../reference/shell-config/repos/toml-lang__toml-test/tests",
	"../../../../../reference/shell-config/repos/toml-lang__toml-test/tests",
}

// TestSuite runs every file listed in files-toml-1.1.0: invalid files must
// fail with an *Error, valid files must match their .json under the
// toml-test comparator rules.
func TestSuite(t *testing.T) {
	var list *os.File
	var suiteDir string
	for _, d := range suiteDirs {
		f, err := os.Open(filepath.Join(d, "files-toml-1.1.0"))
		if err == nil && d != "" {
			list, suiteDir = f, d
			break
		}
	}
	if list == nil {
		t.Skip("toml-test clone not found (set TOML_TEST_DIR to its tests/ directory); skipping conformance suite")
	}
	defer list.Close()
	sc := bufio.NewScanner(list)
	n := 0
	for sc.Scan() {
		name := sc.Text()
		if !strings.HasSuffix(name, ".toml") {
			continue
		}
		n++
		data, err := os.ReadFile(filepath.Join(suiteDir, name))
		if err != nil {
			t.Fatal(err)
		}
		doc, perr := Parse(data)
		if strings.HasPrefix(name, "invalid/") {
			var e *Error
			if !errors.As(perr, &e) {
				t.Errorf("%s: want *Error, got %v", name, perr)
			}
			continue
		}
		if perr != nil {
			t.Errorf("%s: %v", name, perr)
			continue
		}
		want, err := os.ReadFile(filepath.Join(suiteDir, strings.TrimSuffix(name, ".toml")+".json"))
		if err != nil {
			t.Fatal(err)
		}
		var got, exp any
		err = json.Unmarshal(doc.TaggedJSON(), &got)
		if err != nil {
			t.Errorf("%s: output is not JSON: %v", name, err)
			continue
		}
		err = json.Unmarshal(want, &exp)
		if err != nil {
			t.Fatal(err)
		}
		if !jsonMatch(exp, got) {
			t.Errorf("%s:\n got %s\nwant %s", name, doc.TaggedJSON(), want)
		}
	}
	if n != 712 {
		t.Errorf("ran %d tests, want 712", n)
	}
}

// jsonMatch ports toml-test's json.go comparison rules.
func jsonMatch(want, got any) bool {
	switch w := want.(type) {
	case []any:
		g, ok := got.([]any)
		if !ok || len(g) != len(w) {
			return false
		}
		for i := range w {
			if !jsonMatch(w[i], g[i]) {
				return false
			}
		}
		return true
	case map[string]any:
		g, ok := got.(map[string]any)
		if !ok || len(g) != len(w) {
			return false
		}
		if len(w) == 2 && w["type"] != nil && w["value"] != nil {
			return scalarMatch(w, g)
		}
		for k, v := range w {
			gv, ok := g[k]
			if !ok || !jsonMatch(v, gv) {
				return false
			}
		}
		return true
	}
	return false
}

func scalarMatch(w, g map[string]any) bool {
	if w["type"] != g["type"] {
		return false
	}
	ws, _ := w["value"].(string)
	gs, ok := g["value"].(string)
	if !ok {
		return false
	}
	switch w["type"] {
	case "float":
		ws, gs = strings.ToLower(ws), strings.ToLower(gs)
		if strings.HasSuffix(ws, "nan") || strings.HasSuffix(gs, "nan") {
			return strings.TrimLeft(ws, "+-") == strings.TrimLeft(gs, "+-")
		}
		wf, err1 := strconv.ParseFloat(ws, 64)
		gf, err2 := strconv.ParseFloat(gs, 64)
		return err1 == nil && err2 == nil && wf == gf
	case "datetime", "datetime-local", "date-local", "time-local":
		layouts := []string{time.RFC3339Nano, "2006-01-02T15:04:05.999999999", "2006-01-02", "15:04:05.999999999"}
		norm := strings.NewReplacer(" ", "T", "t", "T", "z", "Z")
		for _, l := range layouts {
			wt, err1 := time.Parse(l, norm.Replace(ws))
			gt, err2 := time.Parse(l, norm.Replace(gs))
			if err1 == nil && err2 == nil {
				return wt.Equal(gt)
			}
		}
		return false
	case "bool":
		return strings.ToLower(ws) == strings.ToLower(gs)
	}
	return ws == gs
}

func mustParse(t *testing.T, src string) *Table {
	t.Helper()
	doc, err := Parse([]byte(src))
	if err != nil {
		t.Fatalf("Parse(%q): %v", src, err)
	}
	return doc
}

func TestPositionsAndAPI(t *testing.T) {
	src := "\ufeff# c\nname = \"x\"\n[srv.\"ünï\"]\n  a.b = [1,\n    2.5]\n[[t]]\nk = 1979-05-27 07:32:00.1234567891Z\n[[t]]\n"
	doc := mustParse(t, src)
	kv := doc.Get("name")
	if kv == nil || kv.Line != 2 || kv.Col != 1 || kv.Value.Line != 2 || kv.Value.Col != 8 || kv.Value.Str != "x" {
		t.Fatalf("name: %+v %+v", kv, kv.Value)
	}
	srv := doc.Get("srv").Value.Table
	u := srv.Get("ünï")
	if u.Line != 3 || u.Col != 6 {
		t.Errorf("ünï at %d:%d, want 3:6", u.Line, u.Col)
	}
	a := u.Value.Table.Get("a").Value.Table.Get("b")
	if a.Line != 4 || a.Col != 5 || a.Value.Kind != KindArray {
		t.Errorf("a.b at %d:%d", a.Line, a.Col)
	}
	el := a.Value.Array.Values
	if len(el) != 2 || el[1].Line != 5 || el[1].Col != 5 || el[1].Float != 2.5 || el[0].Int != 1 {
		t.Errorf("elements: %+v %+v", el[0], el[1])
	}
	arr := doc.Get("t").Value
	if !arr.Array.IsTables() || len(arr.Array.Values) != 2 || arr.Array.Values[1].Line != 8 || arr.Array.Values[1].Col != 3 {
		t.Errorf("array of tables: %+v", arr.Array)
	}
	dt := arr.Array.Values[0].Table.Get("k").Value
	want := DateTime{Year: 1979, Month: 5, Day: 27, Hour: 7, Minute: 32, Frac: "123456789", Zone: 'Z'}
	if dt.Kind != KindDatetime || dt.Time != want {
		t.Errorf("datetime: %+v", dt.Time)
	}
	var names []string
	for _, e := range doc.Entries {
		names = append(names, e.Key)
	}
	if !reflect.DeepEqual(names, []string{"name", "srv", "t"}) {
		t.Errorf("order: %v", names)
	}
}

func TestErrors(t *testing.T) {
	cases := []struct{ src, want string }{
		{"a = 1\nb = \"x\\q\"", `2:7: invalid escape sequence \q`},
		{"a = 1\na = 2", `2:1: duplicate key "a"`},
		{"x = 'é' é", `1:9: expected newline or end of file, found 'é'`},
		{"a = \"\x80\"", "1:6: invalid UTF-8"},
		{"a = 1\r", "1:6: carriage return not followed by line feed"},
		{"a = \x7f", "1:5: control character U+007F is not allowed"},
		{"a = 1\ufeff", "1:6: byte order mark is only allowed at the start of the document"},
		{"\ufeffa = ", "1:5: expected value, found end of file"},
		{"a = 1e400", `1:5: float "1e400" out of range`},
		{"a = 9223372036854775808", `1:5: integer "9223372036854775808" out of range`},
		{"[a]\n[a]", `2:2: table "a" is already defined`},
		{"a = {b = 1}\na.c = 2", `2:1: cannot extend inline table "a"`},
		{"a = 2100-02-29", `1:5: invalid date-time "2100-02-29"`},
		{"a = \"\"\"x\"\"\"\"\"\"", "1:9: too many quotes at end of multi-line string"},
		{strings.Repeat("[", 128) + strings.Repeat("]", 128), "1:3: expected key, found '['"},
		{"a = " + strings.Repeat("[", 129) + strings.Repeat("]", 129), "1:133: maximum nesting depth of 128 exceeded"},
	}
	for _, c := range cases {
		_, err := Parse([]byte(c.src))
		if err == nil || err.Error() != c.want {
			t.Errorf("Parse(%q) = %v, want %s", c.src, err, c.want)
		}
	}
	mustParse(t, "a = "+strings.Repeat("[", 64)+strings.Repeat("{b=", 64)+"1"+strings.Repeat("}", 64)+strings.Repeat("]", 64))
}

func TestTaggedJSON(t *testing.T) {
	doc := mustParse(t, "b = [1.0e6, -0.0, -inf, nan, 0x10]\na = \"<&>\\u2028\\u0000\\u007f\"\nt = 07:32\n")
	got := string(doc.TaggedJSON())
	want := `{"a":{"type":"string","value":"<&>` + "\u2028" + `\u0000\u007f"},"b":[{"type":"float","value":"1e+06"},{"type":"float","value":"-0"},{"type":"float","value":"-inf"},{"type":"float","value":"nan"},{"type":"integer","value":"16"}],"t":{"type":"time-local","value":"07:32:00"}}`
	if got != want {
		t.Errorf("got  %s\nwant %s", got, want)
	}
	if FormatFloat(math.Inf(1)) != "inf" {
		t.Error("inf")
	}
}

// FuzzParse checks that Parse never panics and that errors are *Error.
func FuzzParse(f *testing.F) {
	f.Add([]byte("a = [1, {b = \"\\x41\"}]\n[[t]]\nd = 1979-05-27 07:32Z"))
	f.Fuzz(func(t *testing.T, data []byte) {
		doc, err := Parse(data)
		var e *Error
		if err != nil && !errors.As(err, &e) {
			t.Fatalf("non-*Error: %v", err)
		}
		if err == nil && !json.Valid(doc.TaggedJSON()) {
			t.Fatalf("invalid JSON for %q", data)
		}
	})
}
