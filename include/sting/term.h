/* term.h - the real terminal, driven directly (spec/protocol.md section 4,
 * spec/README.md decision 3). Implemented in src/term.c (raw mode, key
 * decoder, output writer, status line) and src/editor.c (line editor and
 * history). Same behavior as worktrees/go/term.
 */
#ifndef STING_TERM_H
#define STING_TERM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <termios.h>

#include "sting/base.h"
#include "sting/loop.h"

/* ---- raw mode with guaranteed restore ---- */

/* Save fd's modes and switch it to cfmakeraw-style raw mode. The original
 * modes come back on st_term_restore(), at exit(), and on fatal signals
 * (TERM HUP QUIT INT: restore then die by the same signal, i.e. exit status
 * 128+sig; SEGV BUS ILL FPE ABRT: restore then re-raise). Before restoring,
 * the reset sequence (scroll region, bracketed paste and sync off, cursor
 * on) is written to fd. */
int st_term_raw(int fd);
void st_term_restore(void); /* idempotent */
/* Modes from before st_term_raw, or NULL when not raw. */
const struct termios *st_term_saved(void);
int st_term_size(int fd, uint16_t *rows, uint16_t *cols);

/* ---- key decoder ---- */

typedef enum {
	ST_KEY_RUNE,      /* rune */
	ST_KEY_CTRL,      /* rune = 'a'..'z' or '@' '\\' ']' '^' '_' */
	ST_KEY_ENTER,
	ST_KEY_TAB,
	ST_KEY_BACKSPACE,
	ST_KEY_ESCAPE,
	ST_KEY_UP,
	ST_KEY_DOWN,
	ST_KEY_LEFT,
	ST_KEY_RIGHT,
	ST_KEY_HOME,
	ST_KEY_END,
	ST_KEY_INSERT,
	ST_KEY_DELETE,
	ST_KEY_PGUP,
	ST_KEY_PGDN,
	ST_KEY_F,         /* fn = 1..12 */
	ST_KEY_PASTE,     /* bracketed paste: text/n (at most ST_PASTE_MAX bytes) */
	ST_KEY_UNKNOWN    /* unrecognized sequence: text/n = raw bytes */
} st_key_type;

#define ST_PASTE_MAX (1u << 20)
#define ST_ESC_TIMEOUT_NS (25LL * 1000000) /* lone ESC resolves after 25 ms */

typedef struct {
	st_key_type type;
	uint32_t rune;
	int fn;
	bool alt, shift, ctrl; /* modifiers (alt = ESC prefix or CSI modifier) */
	const char *text;      /* PASTE / UNKNOWN */
	size_t n;
} st_key;

typedef void (*st_key_fn)(void *ud, const st_key *k);

typedef struct {
	unsigned char buf[64]; /* undecoded tail (partial sequence / UTF-8) */
	size_t n;
	bool in_paste;
	size_t paste_match; /* bytes of the end marker ESC[201~ matched so far */
	st_buf paste;
} st_keydec;

/* Decode bytes into keys. A partial sequence at the end waits for more
 * bytes; st_keydec_pending() then says whether a timeout must resolve it. */
void st_keydec_feed(st_keydec *d, const void *data, size_t n, st_key_fn fn, void *ud);
bool st_keydec_pending(const st_keydec *d);
/* Resolve a pending partial sequence (lone ESC -> ESCAPE, ESC x -> Alt-x). */
void st_keydec_timeout(st_keydec *d, st_key_fn fn, void *ud);
void st_keydec_free(st_keydec *d);

/* Hotkey slot of k (F1..F10, Alt-1..Alt-0 -> 1..10) or 0. */
int st_key_slot(const st_key *k);

/* ---- output: one write(2) per flush ---- */

#define ST_OUT_MAX_DELAY_NS (8LL * 1000000) /* data waits at most 8 ms */
#define ST_OUT_HIGH_WATER (16u << 10)       /* flush at once at 16 KiB */

/* Buffer for the terminal. Flushes with exactly one write(2) (plus retries
 * for partial writes) when 16 KiB are buffered, 8 ms after the first
 * unflushed byte, or at the end of the loop iteration after st_out_idle()
 * (the producer has nothing more right now). */
typedef struct st_out st_out;
st_out *st_out_new(st_loop *l, int fd);
void st_out_write(st_out *o, const void *p, size_t n);
void st_out_puts(st_out *o, const char *s);
void st_out_idle(st_out *o);
void st_out_flush(st_out *o);
size_t st_out_pending(const st_out *o);
uint64_t st_out_flushes(const st_out *o); /* number of flushes so far */
void st_out_free(st_out *o);              /* flushes first */

/* ---- screen helpers (append escape sequences to b) ---- */

#define ST_SYNC_BEGIN "\033[?2026h"
#define ST_SYNC_END "\033[?2026l"
#define ST_PASTE_ON "\033[?2004h"
#define ST_PASTE_OFF "\033[?2004l"

/* Reserve the last row: scroll region 1..rows-1, cursor kept in it. */
void st_term_region(st_buf *b, uint16_t rows);
/* Release the last row: clear it and reset the scroll region; cursor kept. */
void st_term_region_reset(st_buf *b, uint16_t rows);
/* Draw text (truncated to cols cells) on the last row with synchronized
 * output, cursor kept. */
void st_term_status(st_buf *b, uint16_t rows, uint16_t cols, const char *text);

/* Display width of one code point (0 combining, 2 wide, 1 otherwise). */
int st_rune_width(uint32_t r);
/* Decode one UTF-8 code point at p (n bytes): returns its length (>=1);
 * invalid bytes decode as U+FFFD of length 1; 0 when incomplete. */
size_t st_utf8_decode(const unsigned char *p, size_t n, uint32_t *r);
size_t st_utf8_encode(uint32_t r, char out[4]);

/* ---- line editor (src/editor.c) ---- */

#define ST_HISTORY_MAX 1000
#define ST_KILL_RING 8

typedef enum {
	ST_ED_NONE,      /* buffer or mode changed: redraw */
	ST_ED_SUBMIT,    /* line ready: st_editor_text(), st_editor_force() */
	ST_ED_CANCEL,    /* Ctrl-C: buffer discarded */
	ST_ED_EOF,       /* Ctrl-D on an empty line */
	ST_ED_CLEAR,     /* Ctrl-L: clear the screen, then redraw */
	ST_ED_HOTKEY,    /* st_editor_slot() */
	ST_ED_IGNORED    /* key had no effect */
} st_ed_result;

/* Route of the buffer as typed: "shell" "llm" "more" "none" (classify.md),
 * or "meta" for a Sting meta-command. Enter on "more" inserts a newline
 * (continuation, prompt "> "); anything else submits. */
typedef const char *(*st_ed_route_fn)(void *ud, const char *text, size_t n);

typedef struct st_editor st_editor;

/* history_path NULL = no persistent history. */
st_editor *st_editor_new(const char *history_path, st_ed_route_fn route, void *ud);
void st_editor_free(st_editor *e);
/* Prompt text (e.g. "proj $ ") drawn in style (an SGR sequence or ""). */
void st_editor_set_prompt(st_editor *e, const char *style, const char *text);
/* The buffer being edited (NUL-terminated). */
const char *st_editor_buffer(const st_editor *e, size_t *n);
/* Replace the buffer (cursor at the end), e.g. to continue a line. */
void st_editor_load(st_editor *e, const char *text, size_t n);
st_ed_result st_editor_key(st_editor *e, const st_key *k);

/* After SUBMIT: the text and force ("" or "llm"); valid until the next key.
 * The submitted text is added to history. */
const char *st_editor_text(const st_editor *e, size_t *n);
const char *st_editor_force(const st_editor *e);
int st_editor_slot(const st_editor *e);

/* Render the edit area into b, replacing the previous rendering (cursor
 * starts wherever the last render left it). */
void st_editor_render(st_editor *e, st_buf *b, uint16_t cols);
/* Erase the edit area and leave the cursor at its first column so output
 * can be printed in its place; the next render starts fresh there. */
void st_editor_erase(st_editor *e, st_buf *b);
/* Forget the on-screen area (after the screen was cleared or the area was
 * finalized with a newline). */
void st_editor_detach(st_editor *e);
/* Leave the rendered area as scrollback: cursor to the line after it. */
void st_editor_commit(st_editor *e, st_buf *b);

/* History (also used by tests). */
void st_editor_history_add(st_editor *e, const char *text, size_t n);
size_t st_editor_history_len(const st_editor *e);
const char *st_editor_history_at(const st_editor *e, size_t i); /* 0 = oldest */
/* $XDG_STATE_HOME/sting/history or ~/.local/state/sting/history, malloc'd. */
char *st_history_default_path(void);

#endif
