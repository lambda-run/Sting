package classify

import (
	"bufio"
	"bytes"
	"encoding/base64"
	"encoding/json"
	"os"
	"testing"

	"github.com/lambda-run/Sting/types"
)

type corpusRecord struct {
	Src        *string `json:"src"`
	SrcBase64  string  `json:"src_base64"`
	OK         bool    `json:"ok"`
	Incomplete bool    `json:"incomplete"`
}

// readCorpus calls fn with the source and raw line of every record.
func readCorpus(t *testing.T, path string, fn func(src string, line []byte, rec corpusRecord)) int {
	t.Helper()
	f, err := os.Open(path)
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	sc := bufio.NewScanner(f)
	sc.Buffer(make([]byte, 1<<20), 64<<20)
	n := 0
	for sc.Scan() {
		n++
		var rec corpusRecord
		err = json.Unmarshal(sc.Bytes(), &rec)
		if err != nil {
			t.Fatalf("%s:%d: %v", path, n, err)
		}
		src := ""
		if rec.Src != nil {
			src = *rec.Src
		} else {
			b, derr := base64.StdEncoding.DecodeString(rec.SrcBase64)
			if derr != nil {
				t.Fatalf("%s:%d: %v", path, n, derr)
			}
			src = string(b)
		}
		fn(src, sc.Bytes(), rec)
	}
	if sc.Err() != nil {
		t.Fatal(sc.Err())
	}
	return n
}

// TestCoreRecords proves the checked-in core vectors are exactly what the
// encoder produces today (the C port compares against the same bytes).
func TestCoreRecords(t *testing.T) {
	n := readCorpus(t, "../../../spec/vectors/bash/core.jsonl", func(src string, line []byte, rec corpusRecord) {
		got, ok := AppendRecord(nil, src, RecordOptions{Src: true, Recovered: true})
		if ok != rec.OK || !bytes.Equal(got, line) {
			t.Errorf("record mismatch for %q:\n got %.300s\nwant %.300s", src, got, line)
		}
	})
	if n < 250 {
		t.Fatalf("core.jsonl has only %d records", n)
	}
}

// TestCorpusClassify runs the classifier over every vector input, which
// includes hundreds of parse errors whose recovered files hold partial
// nodes: it must never panic, and parse success or failure must agree
// with the route. core.jsonl is committed; corpus.jsonl is a generated
// artifact (go run ./tools/bashcorpus) and is used when present.
func TestCorpusClassify(t *testing.T) {
	env, _ := loadVectors(t)
	paths := []string{"../../../spec/vectors/bash/core.jsonl"}
	_, err := os.Stat("../../../spec/vectors/bash/corpus.jsonl")
	switch {
	case err == nil && !testing.Short():
		paths = append(paths, "../../../spec/vectors/bash/corpus.jsonl")
	case err != nil:
		t.Log("corpus.jsonl not generated; checking core.jsonl only")
	}
	for _, p := range paths {
		readCorpus(t, p, func(src string, _ []byte, rec corpusRecord) {
			r := Classify(types.Input{Text: src}, env)
			if rec.OK && (r.Reason == types.ReasonSyntax || r.Reason == types.ReasonIncomplete || r.Reason == types.ReasonContraction) {
				t.Errorf("%.80q parsed but classified %s/%s", src, r.Route, r.Reason)
			}
			if !rec.OK && (r.Reason == types.ReasonResolved || r.Reason == types.ReasonProse || r.Reason == types.ReasonQuestion) {
				t.Errorf("%.80q failed to parse but classified %s/%s", src, r.Route, r.Reason)
			}
		})
	}
}

func TestRecordShapes(t *testing.T) {
	tests := []struct {
		src  string
		opt  RecordOptions
		want string
		ok   bool
	}{
		{"", RecordOptions{Src: true}, `{"src":"","ok":true,"ast":{"Type":"File"}}`, true},
		{"fi", RecordOptions{}, "{\"ok\":false,\"incomplete\":false,\"line\":1,\"col\":1,\"msg\":\"`fi` can only be used to end an `if`\"}", false},
		{"fi", RecordOptions{Recovered: true}, "{\"ok\":false,\"incomplete\":false,\"line\":1,\"col\":1,\"msg\":\"`fi` can only be used to end an `if`\",\"recovered\":{\"Type\":\"File\"},\"recovered_error\":{\"incomplete\":false,\"line\":1,\"col\":1,\"msg\":\"`fi` can only be used to end an `if`\"}}", false},
		{"echo \x80", RecordOptions{Src: true}, `{"src_base64":"ZWNobyCA","ok":false,"incomplete":false,"line":1,"col":6,"msg":"invalid UTF-8 encoding"}`, false},
		{"a=(b) <&-", RecordOptions{}, "", true},
	}
	for _, tc := range tests {
		got, ok := AppendRecord(nil, tc.src, tc.opt)
		if ok != tc.ok || (tc.want != "" && string(got) != tc.want) {
			t.Errorf("AppendRecord(%q) = %s %v, want %s %v", tc.src, got, ok, tc.want, tc.ok)
		}
		if !json.Valid(got) {
			t.Errorf("AppendRecord(%q) is not valid JSON: %s", tc.src, got)
		}
	}
	// HTML-significant bytes stay literal.
	got, _ := AppendRecord(nil, "a <b && c >d", RecordOptions{Src: true})
	if !bytes.Contains(got, []byte(`"src":"a <b && c >d"`)) || bytes.Contains(got, []byte(`\u003c`)) {
		t.Errorf("HTML escaping is on: %s", got)
	}
}
