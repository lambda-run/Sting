// Package classify decides whether a submitted line runs as bash or goes to
// the model, implementing spec/classify.md over mvdan.cc/sh's Bash AST.
package classify

import (
	"slices"
	"strings"
	"sync"

	"github.com/lambda-run/Sting/types"
	"mvdan.cc/sh/v3/syntax"
)

// maxRecoveredErrors is the RecoverErrors budget of spec/classify.md rule 4.2.
const maxRecoveredErrors = 16

var (
	plainParsers = sync.Pool{New: func() any {
		return syntax.NewParser(syntax.Variant(syntax.LangBash), syntax.KeepComments(true))
	}}
	recoverParsers = sync.Pool{New: func() any {
		return syntax.NewParser(syntax.Variant(syntax.LangBash), syntax.KeepComments(true), syntax.RecoverErrors(maxRecoveredErrors))
	}}
)

// Parse parses src with the spec's parser settings: Bash, comments kept.
// The returned file is never nil; after an error it holds what was parsed.
func Parse(src string) (*syntax.File, error) {
	p := plainParsers.Get().(*syntax.Parser)
	defer plainParsers.Put(p)
	return p.Parse(strings.NewReader(src), "")
}

// ParseRecover is Parse with RecoverErrors(16).
func ParseRecover(src string) (*syntax.File, error) {
	p := recoverParsers.Get().(*syntax.Parser)
	defer recoverParsers.Put(p)
	return p.Parse(strings.NewReader(src), "")
}

// Incomplete reports whether err means bash would read more lines: an
// incomplete parse or an unclosed here-document.
func Incomplete(err error) bool {
	pe, ok := err.(syntax.ParseError)
	return ok && (pe.Incomplete || strings.HasPrefix(pe.Text, "unclosed here-document"))
}

var stopwords = toSet(strings.Fields(`a an the this that these those it its me my you your we our us they them their he she him her i is are was were be been being am does did can could should would will shall might must please why how what when where who whom whose which to of for from with about into onto and but or not no also just because`))

// Classify routes one input line (spec/classify.md "Rules").
func Classify(in types.Input, env Env) types.Routed {
	r := types.Routed{Text: in.Text}
	if in.Force == types.RouteShell || in.Force == types.RouteLLM {
		r.Route, r.Reason = in.Force, types.ReasonForced
		return r
	}
	text := in.Text
	if strings.HasPrefix(text, "$ ") {
		_, err := Parse(text[2:])
		r.Route, r.Reason = types.RouteShell, types.ReasonForced
		if Incomplete(err) {
			r.Route, r.Reason = types.RouteMore, types.ReasonIncomplete
		}
		return r
	}
	if strings.Trim(text, " \t\n") == "" {
		r.Route, r.Reason = types.RouteNone, types.ReasonEmpty
		return r
	}
	f, err := Parse(text)
	if err == nil && len(f.Stmts) == 0 && len(f.Last) > 0 {
		r.Route, r.Reason = types.RouteLLM, types.ReasonComment
		return r
	}
	if Incomplete(err) {
		return incomplete(r, err.(syntax.ParseError), env)
	}
	if err != nil {
		r.Route, r.Reason, r.Detail = types.RouteLLM, types.ReasonSyntax, err.Error()
		return r
	}
	c := collect(f, text)
	r.Commands = c.commands()
	bad := c.firstUnresolved(env)
	if bad != nil {
		r.Route, r.Reason, r.Detail = types.RouteLLM, types.ReasonUnresolved, bad.value
		return r
	}
	q := c.question(env)
	if q != "" {
		r.Route, r.Reason, r.Detail = types.RouteLLM, types.ReasonQuestion, q
		return r
	}
	p := c.prose(env)
	if p != "" {
		r.Route, r.Reason, r.Detail = types.RouteLLM, types.ReasonProse, p
		return r
	}
	r.Route, r.Reason = types.RouteShell, types.ReasonResolved
	return r
}

// incomplete applies rule 4 to an input whose parse is incomplete.
func incomplete(r types.Routed, pe syntax.ParseError, env Env) types.Routed {
	text := r.Text
	tok := contraction(text, pe)
	if tok != "" {
		r.Route, r.Reason, r.Detail = types.RouteLLM, types.ReasonContraction, tok
		return r
	}
	// The recovered file is used even if the reparse still fails. An
	// unclosed here-document is never recovered and, once a body line
	// follows, leaves an empty file; bash reads everything after the
	// operator's line as the body, so only the text up to the end of that
	// line is reparsed.
	src := text
	if strings.HasPrefix(pe.Text, "unclosed here-document") {
		off := min(int(pe.Pos.Offset()), len(text))
		nl := strings.IndexByte(text[off:], '\n')
		if nl >= 0 {
			src = text[:off+nl]
		}
	}
	f, _ := ParseRecover(src)
	c := collect(f, src)
	r.Commands = c.commands()
	bad := c.firstUnresolved(env)
	switch {
	case bad != nil:
		r.Route, r.Reason, r.Detail = types.RouteLLM, types.ReasonUnresolved, bad.value
	case len(f.Stmts) > 0:
		r.Route, r.Reason = types.RouteMore, types.ReasonIncomplete
	default:
		r.Route, r.Reason, r.Detail = types.RouteLLM, types.ReasonSyntax, pe.Error()
	}
	return r
}

// contraction returns the whitespace-delimited token around an unclosed
// quote that sits between two ASCII letters (it's, don't), or "".
func contraction(text string, pe syntax.ParseError) string {
	if !strings.HasPrefix(pe.Text, "reached EOF without closing quote") {
		return ""
	}
	off := int(pe.Pos.Offset())
	if off <= 0 || off+1 >= len(text) || (text[off] != '\'' && text[off] != '"') {
		return ""
	}
	if !isASCIILetter(text[off-1]) || !isASCIILetter(text[off+1]) {
		return ""
	}
	start := strings.LastIndexAny(text[:off], " \t\n") + 1
	end := strings.IndexAny(text[off:], " \t\n")
	if end < 0 {
		return text[start:]
	}
	return text[start : off+end]
}

func isASCIILetter(b byte) bool {
	return ('a' <= b && b <= 'z') || ('A' <= b && b <= 'Z')
}

// cmdWord is one collected command word.
type cmdWord struct {
	off     int
	value   string // literal value or the word's source bytes
	literal bool
	stmt    *syntax.Stmt       // statement that holds the command
	call    *syntax.CallExpr   // set for CallExpr words
	decl    *syntax.DeclClause // set for DeclClause words
}

type collection struct {
	cmds  []cmdWord
	funcs map[string]int // function name -> offset of its first definition

	words   int          // non-recovered words anywhere in the input
	last    *syntax.Word // word that ends last (outermost on ties)
	lastEnd uint
}

// collect walks f in source order (spec/classify.md "Command words").
func collect(f *syntax.File, src string) *collection {
	c := &collection{}
	var stack []syntax.Node
	inFunc := 0
	syntax.Walk(f, func(n syntax.Node) bool {
		if n == nil {
			_, fn := stack[len(stack)-1].(*syntax.FuncDecl)
			if fn {
				inFunc--
			}
			stack = stack[:len(stack)-1]
			return true
		}
		if skipNode(n) {
			return false
		}
		switch n := n.(type) {
		case *syntax.FuncDecl:
			if n.Name != nil && !n.Name.Pos().IsRecovered() {
				c.defineFunc(n.Name.Value, int(n.Pos().Offset()))
			}
			inFunc++
		case *syntax.CallExpr:
			if inFunc == 0 && len(n.Args) > 0 {
				w := wordOf(n.Args[0], src)
				w.stmt, w.call = parentStmt(stack), n
				c.cmds = append(c.cmds, w)
			}
		case *syntax.DeclClause:
			if inFunc == 0 {
				c.cmds = append(c.cmds, cmdWord{
					off: int(n.Variant.Pos().Offset()), value: n.Variant.Value, literal: true,
					stmt: parentStmt(stack), decl: n,
				})
			}
		case *syntax.LetClause:
			if inFunc == 0 {
				c.cmds = append(c.cmds, cmdWord{off: int(n.Let.Offset()), value: "let", literal: true, stmt: parentStmt(stack)})
			}
		case *syntax.Word:
			c.words++
			end := n.End()
			if end.IsValid() && (c.last == nil || end.Offset() > c.lastEnd) {
				c.last, c.lastEnd = n, end.Offset()
			}
		}
		stack = append(stack, n)
		return true
	})
	// Walk visits a statement's redirections after its command; source
	// order puts `< <(a) b` as a before b.
	slices.SortStableFunc(c.cmds, func(a, b cmdWord) int { return a.off - b.off })
	return c
}

// skipNode reports nodes the walk must not enter: recovered positions and
// partial nodes left behind by a failed parse.
func skipNode(n syntax.Node) bool {
	switch n := n.(type) {
	case *syntax.CallExpr:
		if len(n.Assigns) == 0 && len(n.Args) == 0 {
			return true
		}
	case *syntax.Word:
		if len(n.Parts) == 0 {
			return true
		}
	case *syntax.DeclClause:
		if n.Variant == nil {
			return true
		}
	}
	return n.Pos().IsRecovered()
}

func (c *collection) defineFunc(name string, off int) {
	if c.funcs == nil {
		c.funcs = make(map[string]int)
	}
	_, seen := c.funcs[name]
	if !seen {
		c.funcs[name] = off
	}
}

func parentStmt(stack []syntax.Node) *syntax.Stmt {
	for i := len(stack) - 1; i >= 0; i-- {
		st, ok := stack[i].(*syntax.Stmt)
		if ok {
			return st
		}
	}
	return nil
}

// wordOf returns the literal value of w, or its source bytes if dynamic.
func wordOf(w *syntax.Word, src string) cmdWord {
	off := int(w.Pos().Offset())
	lit, ok := literal(w)
	if ok {
		return cmdWord{off: off, value: lit, literal: true}
	}
	end := len(src)
	e := w.End()
	if e.IsValid() && int(e.Offset()) >= off && int(e.Offset()) <= len(src) {
		end = int(e.Offset())
	}
	return cmdWord{off: off, value: src[off:end]}
}

// literal reports whether w is exactly one Lit part, and its value.
func literal(w *syntax.Word) (string, bool) {
	if len(w.Parts) != 1 {
		return "", false
	}
	l, ok := w.Parts[0].(*syntax.Lit)
	if !ok {
		return "", false
	}
	return l.Value, true
}

func (c *collection) commands() []string {
	if len(c.cmds) == 0 {
		return nil
	}
	out := make([]string, len(c.cmds))
	for i, w := range c.cmds {
		out[i] = w.value
	}
	return out
}

func (c *collection) resolves(w *cmdWord, env Env) bool {
	if !w.literal {
		return true
	}
	def, ok := c.funcs[w.value]
	if ok && def < w.off {
		return true
	}
	if strings.IndexByte(w.value, '/') >= 0 {
		return env.Executable(w.value)
	}
	return env.Command(w.value) != CmdNone
}

func (c *collection) firstUnresolved(env Env) *cmdWord {
	for i := range c.cmds {
		if !c.resolves(&c.cmds[i], env) {
			return &c.cmds[i]
		}
	}
	return nil
}

// question applies rule 7: the word that ends last is a literal ending in
// '?' that matches no path, and the input has at least two words.
func (c *collection) question(env Env) string {
	if c.words < 2 || c.last == nil {
		return ""
	}
	v, ok := literal(c.last)
	if !ok || !strings.HasSuffix(v, "?") || env.GlobMatches(v) {
		return ""
	}
	return v
}

// prose applies rule 8 and returns the first stopword argument, or "".
// It runs only after firstUnresolved found nothing, so every command word
// already resolves.
func (c *collection) prose(env Env) string {
	var args []string
	for i := range c.cmds {
		w := &c.cmds[i]
		if (w.call == nil && w.decl == nil) || !w.literal || w.value == "echo" || w.value == "printf" {
			continue
		}
		if w.stmt == nil || len(w.stmt.Redirs) > 0 {
			continue
		}
		args = proseArgs(args[:0], w)
		for _, a := range args {
			if isStopword(a) && !env.Exists(a) {
				return a
			}
		}
	}
	return ""
}

// proseArgs appends the arguments of w if every one is a literal matching
// ^[A-Za-z0-9]+[,.!]?$; otherwise it returns dst empty.
func proseArgs(dst []string, w *cmdWord) []string {
	if w.call != nil {
		for _, a := range w.call.Args[1:] {
			v, ok := literal(a)
			if !ok || !proseWord(v) {
				return dst[:0]
			}
			dst = append(dst, v)
		}
		return dst
	}
	for _, a := range w.decl.Args {
		if !a.Naked || a.Name == nil || a.Value != nil || a.Index != nil || a.Array != nil || !proseWord(a.Name.Value) {
			return dst[:0]
		}
		dst = append(dst, a.Name.Value)
	}
	return dst
}

func proseWord(s string) bool {
	if s == "" {
		return false
	}
	switch s[len(s)-1] {
	case ',', '.', '!':
		s = s[:len(s)-1]
	}
	if s == "" {
		return false
	}
	for i := range len(s) {
		b := s[i]
		if !isASCIILetter(b) && (b < '0' || b > '9') {
			return false
		}
	}
	return true
}

func isStopword(arg string) bool {
	switch arg[len(arg)-1] {
	case ',', '.', '!':
		arg = arg[:len(arg)-1]
	}
	_, ok := stopwords[strings.ToLower(arg)]
	return ok
}
