package term

import (
	"io"
	"strconv"
	"time"
)

// Flush policy (spec/protocol.md §2 "Straight-pipe rendering").
const (
	FlushDelay = 8 * time.Millisecond
	FlushSize  = 16 << 10
)

// Writer is the one output buffer in front of the terminal. Every Flush is
// a single Write on the underlying writer (one write(2) on a TTY). Bytes
// wait at most FlushDelay (the timer is armed by the first buffered byte),
// a buffer of FlushSize or more is flushed at once, and the owner calls
// Flush whenever its producer goes idle. Not safe for concurrent use: the
// UI loop owns it.
type Writer struct {
	w     io.Writer
	buf   []byte
	timer *time.Timer
	armed bool
	err   error
}

// NewWriter wraps w.
func NewWriter(w io.Writer) *Writer {
	t := time.NewTimer(time.Hour)
	t.Stop()
	return &Writer{w: w, buf: make([]byte, 0, FlushSize*2), timer: t}
}

// Due fires FlushDelay after the first byte written since the last Flush.
func (w *Writer) Due() <-chan time.Time { return w.timer.C }

// Buffered is the number of bytes waiting.
func (w *Writer) Buffered() int { return len(w.buf) }

func (w *Writer) arm() {
	if !w.armed {
		w.armed = true
		w.timer.Reset(FlushDelay)
	}
}

func (w *Writer) Write(p []byte) (int, error) {
	if len(p) == 0 {
		return 0, w.err
	}
	w.buf = append(w.buf, p...)
	w.arm()
	if len(w.buf) >= FlushSize {
		w.Flush()
	}
	return len(p), w.err
}

// WriteString appends s.
func (w *Writer) WriteString(s string) (int, error) {
	if len(s) == 0 {
		return 0, w.err
	}
	w.buf = append(w.buf, s...)
	w.arm()
	if len(w.buf) >= FlushSize {
		w.Flush()
	}
	return len(s), w.err
}

// Bytes returns the buffer for appenders: w.Set(appendX(w.Bytes())).
func (w *Writer) Bytes() []byte { return w.buf }

// Set replaces the buffer with b (which must extend Bytes()).
func (w *Writer) Set(b []byte) {
	grew := len(b) > len(w.buf)
	w.buf = b
	if grew {
		w.arm()
		if len(w.buf) >= FlushSize {
			w.Flush()
		}
	}
}

// Flush writes everything buffered with one Write call.
func (w *Writer) Flush() error {
	if w.armed {
		w.timer.Stop()
		w.armed = false
	}
	if len(w.buf) == 0 {
		return w.err
	}
	_, err := w.w.Write(w.buf)
	if err != nil && w.err == nil {
		w.err = err
	}
	if cap(w.buf) > 4*FlushSize {
		w.buf = make([]byte, 0, FlushSize*2)
	} else {
		w.buf = w.buf[:0]
	}
	return w.err
}

// Synchronized output (DEC mode 2026): the terminal shows the frame
// between these atomically (spec/protocol.md §4 "Status line").
const (
	SyncBegin = "\x1b[?2026h"
	SyncEnd   = "\x1b[?2026l"
)

// SetScrollRegion confines scrolling to rows 1..rows-1 so the last row is
// free for the status line. DECSTBM homes the cursor, so it is saved and
// restored around it; a line feed first makes sure the cursor is not on
// the last row (scrolling the screen once if it was).
func SetScrollRegion(out []byte, rows int) []byte {
	if rows < 3 {
		return out
	}
	out = append(out, "\n\x1b[A\x1b7\x1b[1;"...)
	out = strconv.AppendInt(out, int64(rows-1), 10)
	return append(out, "r\x1b8"...)
}

// ResetScrollRegion gives the full screen back (before passthrough) and
// blanks the status row.
func ResetScrollRegion(out []byte, rows int) []byte {
	out = append(out, "\x1b7\x1b[r\x1b["...)
	out = strconv.AppendInt(out, int64(rows), 10)
	return append(out, ";1H\x1b[2K\x1b8"...)
}

// DrawStatus paints text (cut to cols display columns) on the last row in
// reverse video, without moving the visible cursor, inside a synchronized
// update.
func DrawStatus(out []byte, rows, cols int, text string) []byte {
	if rows < 3 {
		return out
	}
	out = append(out, SyncBegin+"\x1b7\x1b["...)
	out = strconv.AppendInt(out, int64(rows), 10)
	out = append(out, ";1H\x1b[2K\x1b[7m"...)
	// The last column stays unwritten: no pending wrap on the bottom row,
	// and a terminal that draws something wider than counted still never
	// wraps (which would scroll the whole screen).
	w := 0
	var prev rune
	for _, r := range text {
		rw := Width(prev, r)
		if r < 0x20 || w+rw > cols-1 {
			break
		}
		out = appendRune(out, r)
		w += rw
		prev = r
	}
	for ; w < cols-1; w++ {
		out = append(out, ' ')
	}
	return append(out, "\x1b[0m\x1b8"+SyncEnd...)
}
