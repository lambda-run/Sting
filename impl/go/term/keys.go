package term

import (
	"bytes"
	"time"
	"unicode/utf8"
)

// KeyCode identifies a decoded key.
type KeyCode uint8

const (
	KeyNone      KeyCode = iota
	KeyRune              // Rune holds the character; Ctrl-letters are Rune 'a'..'z' with ModCtrl
	KeyEnter             // CR or LF
	KeyTab               // HT
	KeyBackTab           // CSI Z (shift-tab)
	KeyBackspace         // DEL or BS
	KeyEsc               // a lone ESC (after the escape timeout)
	KeyUp
	KeyDown
	KeyRight
	KeyLeft
	KeyHome
	KeyEnd
	KeyInsert
	KeyDelete
	KeyPgUp
	KeyPgDn
	KeyF1
	KeyF2
	KeyF3
	KeyF4
	KeyF5
	KeyF6
	KeyF7
	KeyF8
	KeyF9
	KeyF10
	KeyF11
	KeyF12
	KeyPaste // Text holds the bracketed-paste payload
)

// Mod is a modifier set, in xterm's bit order (Keyboard.ts:52 in
// reference/todo/repos/xtermjs__xterm.js/src/common/input: shift 1, alt 2,
// ctrl 4); CSI sequences carry it as the second parameter minus one.
type Mod uint8

const (
	ModShift Mod = 1
	ModAlt   Mod = 2
	ModCtrl  Mod = 4
)

// Key is one decoded keypress or paste.
type Key struct {
	Code KeyCode
	Rune rune
	Mod  Mod
	Text string
}

// EscTimeout is how long a lone ESC (or an unfinished ESC [ / ESC O)
// waits for the rest of a sequence before it counts as typed by itself.
const EscTimeout = 25 * time.Millisecond

const (
	maxSeq   = 64      // longest CSI kept before it is dropped as garbage
	maxPaste = 1 << 20 // pastes beyond 1 MiB are cut (same cap as the C build)
)

var (
	pasteStart = []byte("\x1b[200~")
	pasteEnd   = []byte("\x1b[201~")
)

// Decoder turns terminal input bytes into keys. Sequences split across
// reads are held until complete; EscPending identifies only the ambiguities
// resolved by an EscTimeout timer.
type Decoder struct {
	buf    []byte
	paste  bool
	pasted []byte
}

// Feed decodes p, calling emit for each complete key.
func (d *Decoder) Feed(p []byte, emit func(Key)) {
	d.buf = append(d.buf, p...)
	d.run(emit, false)
}

// EscPending reports whether held input needs the escape-key timeout.
// A partial UTF-8 rune, including an Alt-prefixed rune, must wait for its
// remaining bytes regardless of inter-byte delay.
func (d *Decoder) EscPending() bool {
	if len(d.buf) == 0 || d.paste || d.buf[0] != 0x1b {
		return false
	}
	b := d.buf
	for len(b) > 0 && b[0] == 0x1b {
		b = b[1:]
	}
	return len(b) == 0 || b[0] < utf8.RuneSelf || utf8.FullRune(b)
}

// Timeout resolves held bytes as if no more input will complete them:
// ESC alone is Esc, ESC [ is Alt-[, ESC O is Alt-O, a truncated UTF-8
// sequence is U+FFFD.
func (d *Decoder) Timeout(emit func(Key)) {
	d.run(emit, true)
}

// Take removes and returns all held raw bytes (used when input switches
// to passthrough and must reach the PTY unchanged).
func (d *Decoder) Take() []byte {
	b := d.buf
	if d.paste {
		b = append(append(append([]byte(nil), pasteStart...), d.pasted...), b...)
		d.paste, d.pasted = false, nil
	}
	d.buf = nil
	return b
}

func (d *Decoder) run(emit func(Key), final bool) {
	i := 0
	for i < len(d.buf) {
		if d.paste {
			n, done := d.scanPaste(d.buf[i:])
			i += n
			if !done {
				break
			}
			emit(Key{Code: KeyPaste, Text: string(d.pasted)})
			d.paste, d.pasted = false, nil
			continue
		}
		k, n := decodeOne(d.buf[i:], final)
		if n == 0 {
			break
		}
		i += n
		if k.Code == KeyPaste {
			d.paste = true
			continue
		}
		if k.Code != KeyNone {
			emit(k)
		}
	}
	d.buf = append(d.buf[:0], d.buf[i:]...)
}

// scanPaste consumes paste payload up to and including the end marker. A
// possible partial end marker at the end of b is left unconsumed.
func (d *Decoder) scanPaste(b []byte) (int, bool) {
	j := bytes.Index(b, pasteEnd)
	if j >= 0 {
		d.addPaste(b[:j])
		return j + len(pasteEnd), true
	}
	keep := 0
	for k := min(len(pasteEnd)-1, len(b)); k > 0; k-- {
		if bytes.HasPrefix(pasteEnd, b[len(b)-k:]) {
			keep = k
			break
		}
	}
	d.addPaste(b[:len(b)-keep])
	return len(b) - keep, false
}

func (d *Decoder) addPaste(b []byte) {
	room := maxPaste - len(d.pasted)
	if room > 0 {
		d.pasted = append(d.pasted, b[:min(room, len(b))]...)
	}
}

// decodeOne decodes the key at the start of b. n == 0 means b holds an
// incomplete sequence (never returned when final is set).
func decodeOne(b []byte, final bool) (Key, int) {
	c := b[0]
	switch {
	case c == 0x1b:
		return decodeEsc(b, final)
	case c == '\r' || c == '\n':
		return Key{Code: KeyEnter}, 1
	case c == '\t':
		return Key{Code: KeyTab}, 1
	case c == 0x7f || c == 0x08:
		return Key{Code: KeyBackspace}, 1
	case c == 0:
		return Key{Code: KeyRune, Rune: ' ', Mod: ModCtrl}, 1
	case c < 0x1b:
		return Key{Code: KeyRune, Rune: rune('a' + c - 1), Mod: ModCtrl}, 1
	case c < 0x20:
		return Key{Code: KeyRune, Rune: rune("\\]^_"[c-0x1c]), Mod: ModCtrl}, 1
	case c < utf8.RuneSelf:
		return Key{Code: KeyRune, Rune: rune(c)}, 1
	}
	if !utf8.FullRune(b) && !final {
		return Key{}, 0
	}
	r, n := utf8.DecodeRune(b)
	return Key{Code: KeyRune, Rune: r}, n
}

func decodeEsc(b []byte, final bool) (Key, int) {
	if len(b) == 1 {
		if final {
			return Key{Code: KeyEsc}, 1
		}
		return Key{}, 0
	}
	switch b[1] {
	case '[':
		k, n := decodeCSI(b)
		if n != 0 || !final {
			return k, n
		}
		return Key{Code: KeyRune, Rune: '[', Mod: ModAlt}, 2
	case 'O':
		if len(b) == 2 {
			if final {
				return Key{Code: KeyRune, Rune: 'O', Mod: ModAlt}, 2
			}
			return Key{}, 0
		}
		return ss3(b[2]), 3
	}
	// ESC prefix = Alt (xterm metaSendsEscape; Keyboard.ts:107 sends
	// Alt-Enter as ESC CR). ESC ESC [ A etc. is Alt plus that sequence.
	k, n := decodeOne(b[1:], final)
	if n == 0 {
		return Key{}, 0
	}
	if k.Code == KeyPaste {
		return Key{Code: KeyEsc}, 1
	}
	k.Mod |= ModAlt
	return k, n + 1
}

// ss3 maps ESC O <c> (application cursor keys, xterm F1-F4: Keyboard.ts
// :126-232).
func ss3(c byte) Key {
	switch c {
	case 'A':
		return Key{Code: KeyUp}
	case 'B':
		return Key{Code: KeyDown}
	case 'C':
		return Key{Code: KeyRight}
	case 'D':
		return Key{Code: KeyLeft}
	case 'H':
		return Key{Code: KeyHome}
	case 'F':
		return Key{Code: KeyEnd}
	case 'P', 'Q', 'R', 'S':
		return Key{Code: KeyF1 + KeyCode(c-'P')}
	case 'M':
		return Key{Code: KeyEnter}
	}
	return Key{}
}

// decodeCSI parses ESC [ params intermediates final. Unknown sequences
// (mouse, focus, replies) decode to KeyNone and are dropped.
func decodeCSI(b []byte) (Key, int) {
	// Linux console F1-F5: ESC [ [ A..E (pi-mono packages/tui/src/keys.ts:380-384).
	if len(b) >= 3 && b[2] == '[' {
		if len(b) == 3 {
			return Key{}, 0
		}
		c := b[3]
		if c >= 'A' && c <= 'E' {
			return Key{Code: KeyF1 + KeyCode(c-'A')}, 4
		}
		return Key{}, 4
	}
	var params [4]int
	np := 0
	private := false
	for i := 2; i < len(b); i++ {
		c := b[i]
		switch {
		case c >= '0' && c <= '9':
			if np < len(params) {
				params[np] = min(params[np]*10+int(c-'0'), 1<<16)
			}
		case c == ';':
			np++
		case c >= 0x3c && c <= 0x3f, c >= 0x20 && c <= 0x2f:
			// private markers (mouse, replies) and intermediates
			private = true
		case c >= 0x40 && c <= 0x7e:
			if private {
				return Key{}, i + 1
			}
			return csiKey(c, params[:min(np+1, len(params))]), i + 1
		default:
			return Key{}, i // malformed: drop what we saw
		}
		if i >= maxSeq {
			return Key{}, i + 1
		}
	}
	return Key{}, 0
}

func csiMod(params []int) Mod {
	if len(params) >= 2 && params[1] > 1 {
		return Mod(params[1] - 1)
	}
	return 0
}

// csiKey maps a CSI final byte and parameters (xterm forms from
// Keyboard.ts:119-311, VT/rxvt Home/End 1~ 7~ 4~ 8~ and F1-F4 11~-14~
// from pi-mono keys.ts:373-384).
func csiKey(f byte, params []int) Key {
	m := csiMod(params)
	switch f {
	case 'A':
		return Key{Code: KeyUp, Mod: m}
	case 'B':
		return Key{Code: KeyDown, Mod: m}
	case 'C':
		return Key{Code: KeyRight, Mod: m}
	case 'D':
		return Key{Code: KeyLeft, Mod: m}
	case 'H':
		return Key{Code: KeyHome, Mod: m}
	case 'F':
		return Key{Code: KeyEnd, Mod: m}
	case 'P', 'Q', 'R', 'S':
		return Key{Code: KeyF1 + KeyCode(f-'P'), Mod: m}
	case 'Z':
		return Key{Code: KeyBackTab}
	case '~':
		return tildeKey(params[0], m)
	}
	return Key{}
}

func tildeKey(n int, m Mod) Key {
	var code KeyCode
	switch n {
	case 1, 7:
		code = KeyHome
	case 2:
		code = KeyInsert
	case 3:
		code = KeyDelete
	case 4, 8:
		code = KeyEnd
	case 5:
		code = KeyPgUp
	case 6:
		code = KeyPgDn
	case 11, 12, 13, 14, 15:
		code = KeyF1 + KeyCode(n-11)
	case 17, 18, 19, 20, 21:
		code = KeyF6 + KeyCode(n-17)
	case 23, 24:
		code = KeyF11 + KeyCode(n-23)
	case 200:
		code = KeyPaste
	}
	return Key{Code: code, Mod: m}
}
