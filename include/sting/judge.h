/* judge.h - the completion judge (spec/protocol.md section 10).
 * Implemented in src/judge.c; mirrors the Go package judge.
 *
 * A completion claim is checked in two stages: mechanical placeholder
 * checks over the lines the agent added in its sandbox (Myers line diff
 * against the lower layer), then - only if those pass - one fresh model
 * call whose only possible answer is a forced tool call matching a strict
 * JSON Schema compiled from the rubric. Unknown never counts as pass.
 */
#ifndef STING_JUDGE_H
#define STING_JUDGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sting/base.h"
#include "sting/loop.h"
#include "sting/types.h"

/* Criterion ids of the default rubric and the forced tool's name. */
#define ST_CRIT_TASK_DONE "task-done"
#define ST_CRIT_REQUIREMENTS_COVERED "requirements-covered"
#define ST_CRIT_NO_PLACEHOLDERS "no-placeholders"
#define ST_CRIT_TESTS_RUN "tests-run"
#define ST_CRIT_CLAIMS_SUPPORTED "claims-supported"
#define ST_JUDGE_TOOL "verdict"

/* ---- added lines ---- */

/* One line present in the new version of a file and absent from the old
 * one (line is 1-based in the new file). Strings live in the list's arena. */
typedef struct {
	const char *path;
	int64_t line;
	const char *text;
	size_t text_n;
} st_added_line;

typedef struct {
	st_added_line *v;
	size_t n, cap;
	st_arena *arena;
} st_added_lines;

void st_added_lines_free(st_added_lines *a);

/* Append the lines of new that a minimal line diff from old marks as
 * inserted. old == NULL: every line is added. Binary content (a NUL byte
 * in the first 8 KiB) adds nothing. Edit distance beyond 1000 or files
 * over 8 MiB together count every new line as added. */
void st_judge_added(st_added_lines *out, const char *path, const char *old, size_t old_n,
		    const char *nw, size_t nw_n);

/* old -> new as a unified diff with three lines of context; old NULL is a
 * new file ("--- /dev/null"). */
void st_judge_unified(st_buf *out, const char *path, const char *old, size_t old_n, const char *nw,
		      size_t nw_n);

/* ---- what the judge sees of a change list (Go judge.Collect) ---- */

#define ST_JUDGE_FILE_CAP (32 << 10)   /* one file's numbered content */
#define ST_JUDGE_FILES_CAP (128 << 10) /* all contents */
#define ST_JUDGE_DIFF_CAP (32 << 10)   /* all unified diffs */
#define ST_JUDGE_MAX_FILE (16u << 20)  /* bytes of one file a reader returns */
#define ST_JUDGE_SURFACE_CAP (16 << 10) /* post-change surface shown to the verifier */

typedef struct {
	st_added_lines added; /* every line added in a text file (mechanical scan) */
	st_buf diff;          /* unified diffs of changed text files, bounded */
	st_buf contents;      /* post-change content of changed text files, bounded */
	st_buf pre;           /* pre-change content of modified text files, numbered, bounded */
	st_buf surface;       /* post-change declarations of changed text files, bounded */
	char **new_paths;     /* text files the change added */
	size_t n_new;
} st_judge_files;

/* The declaration and CLI-definition lines of a file with line numbers
 * (Go judge.surface): "=== path\n" then "%6d\t<line>\n" per line, nothing
 * when there are none. */
void st_judge_surface(st_buf *out, const char *path, const char *data, size_t n);

/* Reads path before (old) or after the agent into out: 1 read, 0 not a
 * regular file or absent (skipped), -1 error with errno. */
typedef int (*st_judge_read_fn)(void *ud, const char *path, bool old, st_buf *out);

/* Every add/modify entry, in change-list order, read once: added lines,
 * diff and line-numbered contents; binary files are named, not shown.
 * -1 with st_err on a read error. Free with st_judge_files_free. */
int st_judge_collect(st_judge_files *f, const st_change *ch, size_t n, st_judge_read_fn rd,
		     void *ud);
void st_judge_files_free(st_judge_files *f);

/* Go strings.TrimSpace over s[0..n) (unicode.IsSpace; invalid bytes kept):
 * returns the trimmed length and sets *start to its offset. */
size_t st_trim_space(const char *s, size_t n, size_t *start);

/* ---- mechanical checks ---- */

/* The first placeholder marker in line[0..n), or NULL. */
const char *st_judge_match(const char *line, size_t n);

/* ---- rubric, schema, prompt, verdict rules ---- */

/* The `complete` rubric (static storage). */
const st_rubric *st_judge_default_rubric(void);
extern const char st_judge_system[];
/* Strict JSON Schema of the forced tool call. */
void st_judge_schema(const st_rubric *r, st_buf *out);
/* User message: task, criteria, mechanical scan result, evidence. */
void st_judge_prompt(const st_rubric *r, const char *task, size_t task_n, const char *evidence,
		     size_t evidence_n, size_t scanned, st_buf *out);
/* Apply the verdict rules to the model's raw answer (NULL = none): every
 * criterion gets a result; missing, malformed or unrecognized results are
 * unknown; pass only if every mandatory criterion passes. Strings in a. */
void st_judge_decide(const st_rubric *r, const char *raw, size_t raw_n, const char *model,
		     st_arena *a, st_verdict *out);
/* The rubric "mechanical" (only no-placeholders): the verdict when no
 * judge model is configured (sting ask --no-judge). */
void st_judge_mechanical(const st_added_lines *added, st_arena *a, st_verdict *out);
/* Verdict when mechanical checks hit (no model call; model empty). */
void st_judge_mechanical_fail(const st_rubric *r, const st_added_lines *added, st_arena *a,
			      st_verdict *out);
/* Every failed or unknown criterion, one "- id: result — evidence" line. */
void st_judge_failures(const st_verdict *v, st_buf *out);
/* Deep copy of r into a. */
st_rubric st_judge_rubric_copy(st_arena *a, const st_rubric *r);

/* ---- evaluation (async, on the loop) ---- */

/* Exactly once unless cancelled. On success err == NULL and v is the
 * verdict (valid during the callback); done is the judge model call's
 * finish record (NULL when mechanical checks decided). On failure v is NULL
 * and err says why (a judge failure is never a pass). */
typedef void (*st_judge_cb)(void *ud, const st_verdict *v, const st_done *done, const char *err);

typedef struct st_judge_call st_judge_call;

/* req->rubric with no criteria = default rubric. added is only read during
 * this call. NULL with st_err when the model call cannot start. */
st_judge_call *st_judge_evaluate(st_loop *loop, const char *model, const st_judge_request *req,
				 const st_added_lines *added, st_judge_cb cb, void *ud);
/* Stop an evaluation; the callback is not called. Safe inside callbacks. */
void st_judge_cancel(st_judge_call *c);

/* ---- specification checks (Go judge/verify.go) ----
 *
 * Before the rubric call, a separate verifier call writes executable
 * checks from the task and the pre-change documentation alone (it sees the
 * public surface after the change, never the new bodies). The harness runs
 * every check twice, on the project before the change and after it, and
 * classifies the pair; the classes go into the rubric evidence and back to
 * the agent. The judge, not the code, decides what a failing check means:
 * a check can be defective. */

#define ST_JUDGE_VERIFIER_TOOL "spec_checks"
#define ST_JUDGE_MAX_CHECKS 24
#define ST_JUDGE_MAX_CHECK_COMMAND 2000
#define ST_JUDGE_MAX_CHECK_EXPECT 2000

/* One executable specification check; heap strings, never NULL except
 * expect_stdout. */
typedef struct {
	char *id;
	char *requirement;
	char *command;
	char *derivation; /* how the expected result follows from the specification */
	int64_t expect_exit;
	char *expect_stdout; /* NULL: stdout not compared */
	size_t expect_n;
} st_check;

/* The outcome of one run of a check. */
typedef enum {
	ST_CHECK_PASS,
	ST_CHECK_FAIL,
	ST_CHECK_INVALID, /* the check itself was unusable (too long, wrote project files) */
	ST_CHECK_NOT_RUN, /* no time or no sandbox to run it */
} st_check_status;

/* One execution of a check on one tree (Go judge.Run); heap strings. */
typedef struct {
	st_check_status status;
	int exit;  /* -1 when the command did not complete */
	char *out; /* stdout, capped by the runner (NULL = "") */
	size_t out_n;
	char *err; /* stderr excerpt (NULL = "") */
	size_t err_n;
	char *note; /* why it failed, is invalid or did not run (NULL or "" = none) */
} st_check_outcome;

/* A check's pre-change run against its post-change run, in the order the
 * classes are counted and detailed. */
typedef enum {
	ST_CLASS_REGRESSED,     /* pass before, fail after */
	ST_CLASS_STILL_FAILING, /* fail before and after */
	ST_CLASS_INVALID,       /* unusable in either run */
	ST_CLASS_NOT_RUN,       /* a run did not happen */
	ST_CLASS_FIXED,         /* fail before, pass after */
	ST_CLASS_STABLE,        /* pass before and after */
} st_check_class;

/* A check with its two runs and their class. */
typedef struct {
	st_check check;
	st_check_outcome pre, post;
	st_check_class cls;
} st_check_result;

extern const char st_judge_verifier_system[];
const char *st_judge_check_status_name(st_check_status s); /* "pass" ... "not-run" */
const char *st_judge_check_class_name(st_check_class c);   /* "regressed" ... "stable" */
st_check_class st_judge_classify(const st_check_outcome *pre, const st_check_outcome *post);
void st_judge_verifier_schema(st_buf *out);
void st_judge_verifier_prompt(const char *task, size_t task_n, const char *root,
			      const st_judge_files *f, st_buf *out);
/* Deep copy / free. */
void st_check_copy(st_check *dst, const st_check *src);
void st_checks_free(st_check *c, size_t n);
void st_check_outcome_copy(st_check_outcome *dst, const st_check_outcome *src);
void st_check_outcome_free(st_check_outcome *o);
void st_check_result_copy(st_check_result *dst, const st_check_result *src);
void st_check_results_free(st_check_result *r, size_t n);
/* Parse the verifier's answer {"checks":[...]} (missing strings are "",
 * expect_stdout null = not compared): 0, or -1 with st_err. */
int st_judge_parse_checks(const char *raw, size_t n, st_check **out, size_t *n_out);
/* Renumber c1.. and enforce the bounds: empty or oversized checks and
 * checks past ST_JUDGE_MAX_CHECKS become invalid results (both runs
 * invalid, never executed). Takes ownership of in. */
void st_judge_bound_checks(st_check *in, size_t n, st_check **ok, size_t *n_ok,
			   st_check_result **bad, size_t *n_bad);
/* Decide a completed run into note (cap bytes, "" on pass). */
st_check_status st_judge_compare(const st_check *c, int exit_status, const char *out, size_t out_n,
				 bool truncated, char *note, size_t note_cap);
/* The rubric evidence section (unavailable != NULL: "Not run: ..."). */
void st_judge_render_checks(const st_check_result *r, size_t n, const char *unavailable,
			    st_buf *out);
/* The regressed and still-failing checks for the agent's done result
 * (nothing when none). */
void st_judge_check_failures(const st_check_result *r, size_t n, st_buf *out);

/* The verifier call: exactly once unless cancelled. ok/bad are owned by
 * the callee (valid during the callback); done is the call's finish
 * record (for usage, may be NULL). err set on failure. */
typedef void (*st_checks_cb)(void *ud, const st_check *ok, size_t n_ok, const st_check_result *bad,
			     size_t n_bad, const st_done *done, const char *err);
typedef struct st_verifier_call st_verifier_call;
st_verifier_call *st_judge_spec_checks(st_loop *loop, const char *model, const char *task,
				       size_t task_n, const char *root, const st_judge_files *f,
				       st_checks_cb cb, void *ud);
void st_verifier_cancel(st_verifier_call *c);

#endif
