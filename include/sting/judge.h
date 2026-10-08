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

typedef struct {
	st_added_lines added; /* every line added in a text file (mechanical scan) */
	st_buf diff;          /* unified diffs of changed text files, bounded */
	st_buf contents;      /* post-change content of changed text files, bounded */
} st_judge_files;

/* Reads path before (old) or after the agent into out: 1 read, 0 not a
 * regular file or absent (skipped), -1 error with errno. */
typedef int (*st_judge_read_fn)(void *ud, const char *path, bool old, st_buf *out);

/* Every add/modify entry, in change-list order, read once: added lines,
 * diff and line-numbered contents; binary files are named, not shown.
 * -1 with st_err on a read error. Free with st_judge_files_free. */
int st_judge_collect(st_judge_files *f, const st_change *ch, size_t n, st_judge_read_fn rd,
		     void *ud);
void st_judge_files_free(st_judge_files *f);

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

#endif
