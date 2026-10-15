// Command bashcorpus generates ../../spec/vectors/bash/: the Bash AST corpus the
// C parser port must reproduce byte for byte (see README.md there).
//
//	go run ./tools/bashcorpus [-ref ../../reference/todo/repos] [-out ../../spec/vectors/bash]
//
// Inputs, in this order, first occurrence wins:
//  1. string literals of mvdan.cc/sh's syntax test tables (go/ast),
//  2. the inputs of ../../spec/vectors/classify.tsv,
//  3. the GNU bash test scripts (whole files).
package main

import (
	"bufio"
	"bytes"
	"flag"
	"fmt"
	"go/ast"
	"go/constant"
	"go/parser"
	"go/token"
	"io/fs"
	"os"
	"path/filepath"
	"reflect"
	"slices"
	"strings"
	"unicode/utf8"

	"github.com/lambda-run/Sting/classify"
	"mvdan.cc/sh/v3/syntax"
)

// maxInput bounds a single extracted input (strings.Repeat tables).
const maxInput = 1 << 20

func main() {
	ref := flag.String("ref", "../../reference/todo/repos", "reference repositories directory")
	out := flag.String("out", "../../spec/vectors/bash", "output directory")
	tsv := flag.String("tsv", "../../spec/vectors/classify.tsv", "classifier vectors")
	coreSize := flag.Int("core", 300, "target number of core inputs")
	flag.Parse()
	err := run(*ref, *out, *tsv, *coreSize)
	if err != nil {
		fmt.Fprintln(os.Stderr, "bashcorpus:", err)
		os.Exit(1)
	}
}

type source struct {
	name   string
	inputs []string
}

func run(ref, out, tsv string, coreSize int) error {
	mv, err := mvdanInputs(filepath.Join(ref, "mvdan__sh", "syntax"))
	if err != nil {
		return err
	}
	cl, err := tsvInputs(tsv)
	if err != nil {
		return err
	}
	gb, skipped, err := bashTestInputs(filepath.Join(ref, "savannah.gnu.org__bash", "tests"))
	if err != nil {
		return err
	}
	sources := []source{{"mvdan", mv}, {"classify.tsv", cl}, {"bash-tests", gb}}

	seen := map[string]bool{}
	var entries []*entry
	for _, s := range sources {
		added := 0
		for _, in := range s.inputs {
			if seen[in] {
				continue
			}
			seen[in] = true
			entries = append(entries, newEntry(in))
			added++
		}
		fmt.Printf("%-13s %6d inputs, %6d new\n", s.name, len(s.inputs), added)
	}
	fmt.Printf("bash-tests skipped (binary or not UTF-8): %s\n", strings.Join(skipped, " "))

	err = os.MkdirAll(out, 0o755)
	if err != nil {
		return err
	}
	ok := 0
	for _, e := range entries {
		if e.ok {
			ok++
		}
	}
	err = writeJSONL(filepath.Join(out, "corpus.jsonl"), entries)
	if err != nil {
		return err
	}
	fmt.Printf("corpus.jsonl  %6d records: %d ok, %d errors\n", len(entries), ok, len(entries)-ok)

	core := selectCore(entries, coreSize)
	err = writeJSONL(filepath.Join(out, "core.jsonl"), core)
	if err != nil {
		return err
	}
	cok := 0
	for _, e := range core {
		if e.ok {
			cok++
		}
	}
	fmt.Printf("core.jsonl    %6d records: %d ok, %d errors\n", len(core), cok, len(core)-cok)
	return writeCoverage(filepath.Join(out, "coverage.tsv"), entries, core)
}

// entry is one corpus input with its record line and coverage features.
type entry struct {
	src      string
	line     []byte
	ok       bool
	features []string
}

func newEntry(src string) *entry {
	line, ok := classify.AppendRecord(nil, src, classify.RecordOptions{Src: true, Recovered: true})
	e := &entry{src: src, line: line, ok: ok}
	set := map[string]bool{}
	add := func(f string) { set[f] = true }
	f, err := classify.Parse(src)
	if err == nil {
		add("result:ok")
		nodeFeatures(f, add)
	} else {
		add(errorFeature(err))
		rf, rerr := classify.ParseRecover(src)
		if rerr == nil {
			add("result:recovered")
		}
		nodeFeatures(rf, add)
	}
	for k := range set {
		e.features = append(e.features, k)
	}
	slices.Sort(e.features)
	return e
}

// errorFeature classifies a parse error: the message with every `quoted`
// token and number replaced, plus the error type and Incomplete flag.
func errorFeature(err error) string {
	kind := "parse"
	msg := err.Error()
	switch e := err.(type) {
	case syntax.ParseError:
		msg = e.Text
		if e.Incomplete {
			kind = "incomplete"
		}
	case syntax.LangError:
		kind = "lang"
		msg = e.Feature
	}
	var b strings.Builder
	quoted := false
	for _, r := range msg {
		switch {
		case r == '`':
			if !quoted {
				b.WriteString("`X`")
			}
			quoted = !quoted
		case quoted:
		case r >= '0' && r <= '9':
			if !strings.HasSuffix(b.String(), "N") {
				b.WriteByte('N')
			}
		default:
			b.WriteRune(r)
		}
	}
	return "error:" + kind + ":" + b.String()
}

var nodeType = reflect.TypeFor[syntax.Node]()

// nodeFeatures records every node type, set bool field, non-zero operator
// and present optional field in f.
func nodeFeatures(f *syntax.File, add func(string)) {
	syntax.Walk(f, func(n syntax.Node) bool {
		if n == nil {
			return true
		}
		v := reflect.ValueOf(n).Elem()
		add("node:" + v.Type().Name())
		structFeatures(v, add)
		return true
	})
}

func structFeatures(v reflect.Value, add func(string)) {
	t := v.Type()
	for i := range t.NumField() {
		fv, ft := v.Field(i), t.Field(i)
		name := t.Name() + "." + ft.Name
		switch fv.Kind() {
		case reflect.Bool:
			if fv.Bool() {
				add("flag:" + name)
			}
		case reflect.Uint8, reflect.Uint32:
			s, ok := fv.Interface().(fmt.Stringer)
			if ok && fv.Uint() != 0 {
				add("op:" + name + ":" + s.String())
			}
		case reflect.Pointer:
			if fv.IsNil() || ft.Type.Implements(nodeType) {
				continue
			}
			// Non-node helper structs (Slice, Replace, Expansion).
			add("field:" + name)
			structFeatures(fv.Elem(), add)
		case reflect.Interface:
			if !fv.IsNil() && ft.Name != "Cmd" {
				add("field:" + name)
			}
		}
	}
}

func writeJSONL(path string, entries []*entry) error {
	var b bytes.Buffer
	for _, e := range entries {
		b.Write(e.line)
		b.WriteByte('\n')
	}
	return os.WriteFile(path, b.Bytes(), 0o644)
}

// selectCore picks about n inputs so that every feature seen in the corpus
// is covered: greedy set cover, then a second cover so each feature
// appears twice where possible, preferring short inputs; output keeps
// corpus order.
func selectCore(entries []*entry, n int) []*entry {
	target := map[string]int{} // min(occurrences, 2)
	for _, e := range entries {
		for _, f := range e.features {
			target[f] = min(target[f]+1, 2)
		}
	}
	covered := map[string]int{}
	picked := map[*entry]bool{}
	pick := func(pass int) {
		for {
			var best *entry
			bestGain, bestLen := 0, 0
			for _, e := range entries {
				if picked[e] {
					continue
				}
				gain := 0
				for _, f := range e.features {
					if covered[f] < min(pass, target[f]) {
						gain++
					}
				}
				if gain == 0 {
					continue
				}
				// Score: features per 256 bytes, so short inputs win.
				if best == nil || gain*(bestLen+256) > bestGain*(len(e.src)+256) {
					best, bestGain, bestLen = e, gain, len(e.src)
				}
			}
			if best == nil {
				return
			}
			picked[best] = true
			for _, f := range best.features {
				covered[f]++
			}
		}
	}
	pick(1)
	pick(2)
	// Fill up to n with unpicked inputs of at most 200 bytes, richest
	// feature sets first.
	if len(picked) < n {
		rest := make([]*entry, 0, len(entries))
		for _, e := range entries {
			if !picked[e] && len(e.src) <= 200 {
				rest = append(rest, e)
			}
		}
		slices.SortStableFunc(rest, func(a, b *entry) int { return len(b.features) - len(a.features) })
		for _, e := range rest {
			if len(picked) >= n {
				break
			}
			picked[e] = true
		}
	}
	var core []*entry
	for _, e := range entries {
		if picked[e] {
			core = append(core, e)
		}
	}
	return core
}

func writeCoverage(path string, corpus, core []*entry) error {
	count := func(es []*entry) map[string]int {
		m := map[string]int{}
		for _, e := range es {
			for _, f := range e.features {
				m[f]++
			}
		}
		return m
	}
	all, c := count(corpus), count(core)
	keys := make([]string, 0, len(all))
	for k := range all {
		keys = append(keys, k)
	}
	slices.Sort(keys)
	var b bytes.Buffer
	b.WriteString("# feature\tcore\tcorpus\n")
	missing := 0
	for _, k := range keys {
		fmt.Fprintf(&b, "%s\t%d\t%d\n", k, c[k], all[k])
		if c[k] == 0 {
			missing++
		}
	}
	// Node types the encoder knows that no input produces.
	for _, name := range allNodeTypes {
		if all["node:"+name] == 0 {
			fmt.Fprintf(&b, "node:%s\t0\t0\n", name)
		}
	}
	fmt.Printf("coverage.tsv  %6d features, %d missing from core\n", len(keys), missing)
	return os.WriteFile(path, b.Bytes(), 0o644)
}

// allNodeTypes lists every syntax.Node type of mvdan.cc/sh v3.14.1
// (syntax/typedjson/json.go:295-344).
var allNodeTypes = []string{
	"File", "Comment", "Stmt", "Assign", "Redirect", "Word",
	"Lit", "SglQuoted", "DblQuoted", "ParamExp", "CmdSubst", "CallExpr", "ArithmExp", "ProcSubst", "ExtGlob", "BraceExp",
	"ArithmCmd", "BinaryCmd", "IfClause", "ForClause", "WhileClause", "CaseClause", "Block", "Subshell", "FuncDecl",
	"TestClause", "DeclClause", "LetClause", "TimeClause", "CoprocClause", "TestDecl",
	"UnaryArithm", "BinaryArithm", "ParenArithm", "FlagsArithm",
	"UnaryTest", "BinaryTest", "ParenTest",
	"WordIter", "CStyleLoop", "CaseItem", "ArrayExpr", "ArrayElem",
}

func tsvInputs(path string) ([]string, error) {
	f, err := os.Open(path)
	if err != nil {
		return nil, err
	}
	defer f.Close()
	unesc := strings.NewReplacer(`\\`, `\`, `\n`, "\n", `\t`, "\t")
	var ins []string
	sc := bufio.NewScanner(f)
	for sc.Scan() {
		line := sc.Text()
		if line == "" || strings.HasPrefix(line, "#") {
			continue
		}
		in, _, _ := strings.Cut(line, "\t")
		ins = append(ins, unesc.Replace(in))
	}
	return ins, sc.Err()
}

// bashTestInputs reads every GNU bash test script, sorted by path. Expected
// outputs and data files are not scripts and are left out.
func bashTestInputs(dir string) (ins, skipped []string, err error) {
	var paths []string
	err = filepath.WalkDir(dir, func(p string, d fs.DirEntry, err error) error {
		if err != nil || d.IsDir() {
			return err
		}
		name := d.Name()
		switch filepath.Ext(name) {
		case ".right", ".in", ".in1", ".in2", ".data", ".list":
			return nil
		}
		if name == "README" || name == "COPYRIGHT" {
			return nil
		}
		paths = append(paths, p)
		return nil
	})
	if err != nil {
		return nil, nil, err
	}
	slices.Sort(paths)
	for _, p := range paths {
		b, rerr := os.ReadFile(p)
		if rerr != nil {
			return nil, nil, rerr
		}
		if !utf8.Valid(b) || bytes.IndexByte(b, 0) >= 0 {
			rel, _ := filepath.Rel(dir, p)
			skipped = append(skipped, rel)
			continue
		}
		ins = append(ins, string(b))
	}
	return ins, skipped, nil
}

// mvdanInputs extracts the bash inputs of mvdan.cc/sh's syntax test tables:
// the first argument of fileTest/errCase/samePrint/printsAs, the in/src/want
// fields of table rows, and the positional strings of unkeyed table rows.
// Constant expressions (concatenation, package constants, strings.Repeat)
// are evaluated.
func mvdanInputs(dir string) ([]string, error) {
	fset := token.NewFileSet()
	names, err := filepath.Glob(filepath.Join(dir, "*.go"))
	if err != nil {
		return nil, err
	}
	slices.Sort(names)
	ev := &evaluator{decls: map[string]ast.Expr{}, vals: map[string]constant.Value{}}
	var tests []*ast.File
	for _, name := range names {
		f, perr := parser.ParseFile(fset, name, nil, 0)
		if perr != nil {
			return nil, perr
		}
		ev.collect(f)
		if strings.HasSuffix(name, "_test.go") {
			tests = append(tests, f)
		}
	}
	if len(tests) == 0 {
		return nil, fmt.Errorf("no test files in %s", dir)
	}
	var ins []string
	addExpr := func(x ast.Expr) {
		cl, ok := x.(*ast.CompositeLit)
		if ok {
			for _, el := range cl.Elts {
				ins = ev.appendString(ins, el)
			}
			return
		}
		ins = ev.appendString(ins, x)
	}
	for _, f := range tests {
		ast.Inspect(f, func(n ast.Node) bool {
			switch n := n.(type) {
			case *ast.CallExpr:
				id, ok := n.Fun.(*ast.Ident)
				if ok && len(n.Args) > 0 {
					switch id.Name {
					case "fileTest", "errCase", "samePrint", "printsAs":
						addExpr(n.Args[0])
					}
				}
			case *ast.KeyValueExpr:
				id, ok := n.Key.(*ast.Ident)
				if ok {
					switch id.Name {
					case "in", "src", "want", "input", "inputs":
						addExpr(n.Value)
					}
				}
			case *ast.CompositeLit:
				_, table := n.Type.(*ast.ArrayType)
				if !table {
					return true
				}
				for _, el := range n.Elts {
					row, ok := el.(*ast.CompositeLit)
					if !ok || row.Type != nil {
						continue
					}
					for _, x := range row.Elts {
						_, keyed := x.(*ast.KeyValueExpr)
						if !keyed {
							ins = ev.appendString(ins, x)
						}
					}
				}
			}
			return true
		})
	}
	return ins, nil
}

// evaluator folds Go constant expressions over the package's constants.
type evaluator struct {
	decls map[string]ast.Expr
	vals  map[string]constant.Value
}

func (ev *evaluator) collect(f *ast.File) {
	for _, d := range f.Decls {
		gd, ok := d.(*ast.GenDecl)
		if !ok || gd.Tok != token.CONST {
			continue
		}
		for _, s := range gd.Specs {
			vs := s.(*ast.ValueSpec)
			if len(vs.Names) == len(vs.Values) {
				for i, n := range vs.Names {
					ev.decls[n.Name] = vs.Values[i]
				}
			}
		}
	}
}

func (ev *evaluator) appendString(dst []string, x ast.Expr) []string {
	v := ev.eval(x, 0)
	if v == nil || v.Kind() != constant.String {
		return dst
	}
	s := constant.StringVal(v)
	if len(s) > maxInput {
		return dst
	}
	return append(dst, s)
}

func (ev *evaluator) eval(x ast.Expr, depth int) constant.Value {
	if depth > 32 {
		return nil
	}
	switch x := x.(type) {
	case *ast.BasicLit:
		v := constant.MakeFromLiteral(x.Value, x.Kind, 0)
		if v.Kind() == constant.Unknown {
			return nil
		}
		return v
	case *ast.ParenExpr:
		return ev.eval(x.X, depth+1)
	case *ast.Ident:
		v, ok := ev.vals[x.Name]
		if ok {
			return v
		}
		d, ok := ev.decls[x.Name]
		if !ok {
			return nil
		}
		v = ev.eval(d, depth+1)
		ev.vals[x.Name] = v
		return v
	case *ast.UnaryExpr:
		v := ev.eval(x.X, depth+1)
		if v == nil || (x.Op != token.SUB && x.Op != token.ADD) {
			return nil
		}
		return constant.UnaryOp(x.Op, v, 0)
	case *ast.BinaryExpr:
		a, b := ev.eval(x.X, depth+1), ev.eval(x.Y, depth+1)
		if a == nil || b == nil {
			return nil
		}
		switch x.Op {
		case token.SHL, token.SHR:
			s, ok := constant.Uint64Val(b)
			if !ok || s > 62 {
				return nil
			}
			return constant.Shift(a, x.Op, uint(s))
		case token.ADD, token.SUB, token.MUL:
			if a.Kind() != b.Kind() {
				return nil
			}
			return constant.BinaryOp(a, x.Op, b)
		}
	case *ast.CallExpr:
		sel, ok := x.Fun.(*ast.SelectorExpr)
		if !ok || len(x.Args) != 2 {
			return nil
		}
		pkg, ok := sel.X.(*ast.Ident)
		if !ok || pkg.Name != "strings" || sel.Sel.Name != "Repeat" {
			return nil
		}
		s, n := ev.eval(x.Args[0], depth+1), ev.eval(x.Args[1], depth+1)
		if s == nil || n == nil || s.Kind() != constant.String || n.Kind() != constant.Int {
			return nil
		}
		count, ok := constant.Int64Val(n)
		str := constant.StringVal(s)
		if !ok || count < 0 || int64(len(str))*count > maxInput {
			return nil
		}
		return constant.MakeString(strings.Repeat(str, int(count)))
	}
	return nil
}
