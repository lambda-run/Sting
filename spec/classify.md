# Input classification (normative)

`classify(text, env) -> Routed{route, reason, detail, commands}` decides whether a submitted line is run by bash or sent to the model. It is the todo.md formula `if (valid_bash(cmd)) { run(cmd); return } llm(cmd)` with "valid" defined over a real Bash AST plus command resolution. Go and C implement this file exactly; `spec/vectors/classify.tsv` is the conformance suite.

## Parser

Bash dialect, comments kept. Go uses `mvdan.cc/sh/v3/syntax` v3.14.1 (`syntax.Variant(syntax.LangBash)`, `syntax.KeepComments(true)`). C uses its port of the same parser and must produce the same AST, the same `Incomplete` flag and the same error position for every input in the conformance suites.

An input is **incomplete** when the parse fails with `ParseError.Incomplete == true`, or with the error text `unclosed here-document ...` (bash would read more lines in both cases).

## Environment

`env` answers, relative to the interactive shell's current state:

- `command(name)`: `keyword` | `builtin` | `alias` | `function` | `file` | `none`. Keywords and builtins are the fixed lists below. Aliases and functions come from the shell state report (`spec/shell.md`). `file` = an executable regular file found by searching `$PATH` in order.
- `executable(path)`: `path` (relative to cwd unless absolute) is an executable regular file.
- `exists(path)`: anything exists at `path`.
- `glob_matches(pattern)`: the unquoted pattern matches at least one path (bash rules, `nullglob` off, `dotglob` off).

Keywords: `! [[ ]] { } case coproc do done elif else esac fi for function if in select then time until while`

Builtins: `. : [ alias bg bind break builtin caller cd command compgen complete compopt continue declare dirs disown echo enable eval exec exit export false fc fg getopts hash help history jobs kill let local logout mapfile popd printf pushd pwd read readarray readonly return set shift shopt source suspend test times trap true type typeset ulimit umask unalias unset wait`

## Command words

Walk the AST in source order and collect the command word of every:

- `CallExpr` with at least one word: its first word (assignments before it are not words). A `CallExpr` with only assignments has no command word and is valid.
- `DeclClause`: the variant (`declare`, `local`, `export`, `readonly`, `typeset`, `nameref`).
- `LetClause`: `let`.

This includes commands inside pipelines, `&&`/`||`/`;`/`&` lists, subshells, blocks, `if`/`while`/`until`/`for`/`select`/`case` conditions and bodies, `time` and `!` prefixes, `coproc`, command substitutions (`$(...)`, backquotes) and process substitutions. It excludes the bodies of `FuncDecl` (a definition runs nothing); the function's name counts as defined for every later command word in the same input. Nodes whose position is recovered (`Pos.IsRecovered()`) are skipped.

A word is **literal** when it consists of exactly one `Lit` part; its value is that part's text. Any other word (quotes, expansions, substitutions, brace expansion) is **dynamic**.

A command word **resolves** when it is dynamic, or names a function defined earlier in the same input, or contains `/` and `executable(value)`, or has no `/` and `command(value) != none`.

## Rules

First matching rule wins.

1. **Force.** `Input.Force` of `shell` or `llm` returns that route with reason `forced` (no parsing). Text starting with `$ ` (dollar, space): strip those two bytes; if the rest is incomplete (rule 4 applies) return `more`/`incomplete`, otherwise `shell`/`forced`. `Routed.text` keeps the prefix (the continuation buffer needs it); whoever runs a `shell`/`forced` result removes a leading `$ ` before executing.
2. **Blank.** Only spaces, tabs and newlines: `none`/`empty`.
3. **Comment.** Parses with zero statements and at least one comment: `llm`/`comment`.
4. **Incomplete.**
   1. The error text starts with `reached EOF without closing quote`, the byte at the error position is `'` or `"`, and that quote is directly preceded and directly followed by ASCII letters (`it's`, `don't`, `they're`): `llm`/`contraction`, detail = the whitespace-delimited token containing that quote.
   2. Reparse with `RecoverErrors(16)` and collect command words from the returned file, which is used even when the reparse still reports an error. When the parse error is `unclosed here-document`, the reparse reads the input only up to the end of the line containing the error position (the line with the heredoc operator); bash reads the rest as the body. The first command word that does not resolve: `llm`/`unresolved`, detail = its value.
   3. The recovered file has at least one statement: `more`/`incomplete`.
   4. Otherwise `llm`/`syntax_error`, detail = the full error string (`line:col: text`, as mvdan's `ParseError.Error()` prints it).
5. **Syntax error** (any other parse failure): `llm`/`syntax_error`, detail = the full error string as in 4.4.
6. **Unresolved.** The first command word that does not resolve: `llm`/`unresolved`, detail = its value.
7. **Question.** Words are every non-recovered `Word` node the AST walk visits, at any nesting (arguments, assignment values, redirect targets, heredoc bodies, substitutions, function bodies). The last word is the one with the greatest end offset; on a tie the outermost word wins. If the input has at least two words and the last word is literal, ends in `?`, and `glob_matches(word)` is false: `llm`/`question`, detail = the word. (In `ls $(ls why?)` the last word is the dynamic `$(ls why?)`, so no question.)
8. **Prose.** Some `CallExpr` or `DeclClause` (checked in source order) satisfies all of:
   - its command word is literal, resolves, and is not `echo` or `printf`;
   - it has at least one argument (for `DeclClause`: each `Assign` that is naked, i.e. has a name and no value or index; any other assign disqualifies);
   - its statement has no redirections;
   - every argument is literal and matches `^[A-Za-z0-9]+[,.!]?$`;
   - at least one argument, lowercased with the optional trailing `,`/`.`/`!` removed, is a stopword and `exists(argument)` is false.

   Return `llm`/`prose`, detail = the first such stopword argument as written.
9. **Resolved.** `shell`/`resolved`.

`Routed.commands` lists the collected command words in source order: literal value, or the exact source bytes of a dynamic word.

The UI publishes meta-command lines (`/help`, `/diff`, …), which are never classified, as `Routed{text, route: none, reason: meta}` so other session members see them (spec/protocol.md section 3). `classify` itself never returns `meta`.

## Language stages

Routing is a sequence of language stages followed by the agent: the first stage that claims a line decides its route, and a line no stage claims goes to the agent (`llm`). Bash is the first and today the only stage: rules 1–9 above claim a line with `shell`, `more` or `none` and pass it on with every `llm` result. Another language joins as a further stage only through its own full-fidelity parser (decision 1 in spec/README.md), never a generic tree: it claims a line when the line parses completely in that language and passes that language's own resolution rules, it names the runtime that executes the line, and it has its own conformance vectors in `spec/vectors/`. Stages run in a fixed order after Bash, so adding one never changes how a line Bash claims is routed. The route indicator runs the same stages on every keystroke, so each stage must stay within the classify budget (spec/protocol.md section 11).

## Stopwords

`a an the this that these those it its me my you your we our us they them their he she him her i is are was were be been being am does did can could should would will shall might must please why how what when where who whom whose which to of for from with about into onto and but or not no also just because`

## Continuation

`more` means the UI keeps the text, appends `\n` plus the next line, and classifies the whole buffer again. Ctrl-C discards the buffer. The secondary prompt is `> `.

## Overrides in the UI

- `$ ` prefix: run as shell (rule 1).
- Alt-Enter submits the line with `Force: llm`.
- A `/name` line whose first word is a Sting meta-command (`spec/protocol.md`) never reaches the classifier.
