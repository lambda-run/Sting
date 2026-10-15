package term

import (
	"slices"
	"strings"
	"testing"
)

func decode(chunks ...string) ([]Key, *Decoder) {
	var d Decoder
	var keys []Key
	for _, c := range chunks {
		d.Feed([]byte(c), func(k Key) { keys = append(keys, k) })
	}
	return keys, &d
}

func TestDecodeSingleKeys(t *testing.T) {
	cases := map[string]Key{
		"a":          {Code: KeyRune, Rune: 'a'},
		"é":          {Code: KeyRune, Rune: 'é'},
		"世":          {Code: KeyRune, Rune: '世'},
		"\r":         {Code: KeyEnter},
		"\n":         {Code: KeyEnter},
		"\t":         {Code: KeyTab},
		"\x7f":       {Code: KeyBackspace},
		"\x08":       {Code: KeyBackspace},
		"\x01":       {Code: KeyRune, Rune: 'a', Mod: ModCtrl},
		"\x03":       {Code: KeyRune, Rune: 'c', Mod: ModCtrl},
		"\x12":       {Code: KeyRune, Rune: 'r', Mod: ModCtrl},
		"\x1a":       {Code: KeyRune, Rune: 'z', Mod: ModCtrl},
		"\x00":       {Code: KeyRune, Rune: ' ', Mod: ModCtrl},
		"\x1f":       {Code: KeyRune, Rune: '_', Mod: ModCtrl},
		"\x1b[A":     {Code: KeyUp},
		"\x1b[B":     {Code: KeyDown},
		"\x1b[C":     {Code: KeyRight},
		"\x1b[D":     {Code: KeyLeft},
		"\x1bOA":     {Code: KeyUp},
		"\x1bOD":     {Code: KeyLeft},
		"\x1b[1;5C":  {Code: KeyRight, Mod: ModCtrl},
		"\x1b[1;3D":  {Code: KeyLeft, Mod: ModAlt},
		"\x1b[1;2A":  {Code: KeyUp, Mod: ModShift},
		"\x1b[H":     {Code: KeyHome},
		"\x1b[F":     {Code: KeyEnd},
		"\x1bOH":     {Code: KeyHome},
		"\x1bOF":     {Code: KeyEnd},
		"\x1b[1~":    {Code: KeyHome},
		"\x1b[7~":    {Code: KeyHome},
		"\x1b[4~":    {Code: KeyEnd},
		"\x1b[8~":    {Code: KeyEnd},
		"\x1b[2~":    {Code: KeyInsert},
		"\x1b[3~":    {Code: KeyDelete},
		"\x1b[3;5~":  {Code: KeyDelete, Mod: ModCtrl},
		"\x1b[5~":    {Code: KeyPgUp},
		"\x1b[6~":    {Code: KeyPgDn},
		"\x1b[Z":     {Code: KeyBackTab},
		"\x1bOP":     {Code: KeyF1},
		"\x1bOS":     {Code: KeyF4},
		"\x1b[11~":   {Code: KeyF1},
		"\x1b[14~":   {Code: KeyF4},
		"\x1b[[A":    {Code: KeyF1},
		"\x1b[[E":    {Code: KeyF5},
		"\x1b[1;2P":  {Code: KeyF1, Mod: ModShift},
		"\x1b[15~":   {Code: KeyF5},
		"\x1b[17~":   {Code: KeyF6},
		"\x1b[18~":   {Code: KeyF7},
		"\x1b[19~":   {Code: KeyF8},
		"\x1b[20~":   {Code: KeyF9},
		"\x1b[21~":   {Code: KeyF10},
		"\x1b[23~":   {Code: KeyF11},
		"\x1b[24~":   {Code: KeyF12},
		"\x1b[15;5~": {Code: KeyF5, Mod: ModCtrl},
		"\x1b\r":     {Code: KeyEnter, Mod: ModAlt},
		"\x1bb":      {Code: KeyRune, Rune: 'b', Mod: ModAlt},
		"\x1b1":      {Code: KeyRune, Rune: '1', Mod: ModAlt},
		"\x1b0":      {Code: KeyRune, Rune: '0', Mod: ModAlt},
		"\x1b\x7f":   {Code: KeyBackspace, Mod: ModAlt},
		"\x1bé":      {Code: KeyRune, Rune: 'é', Mod: ModAlt},
		"\x1b\x1b[A": {Code: KeyUp, Mod: ModAlt},
	}
	for in, want := range cases {
		keys, d := decode(in)
		if len(keys) != 1 || keys[0] != want || len(d.buf) != 0 {
			t.Errorf("%q: got %+v held=%q, want %+v", in, keys, d.buf, want)
		}
	}
}

func TestDecodeIgnoresUnknownSequences(t *testing.T) {
	keys, d := decode("\x1b[<0;10;5M", "\x1b[I", "\x1b[?1;2c", "x")
	if len(keys) != 1 || keys[0].Rune != 'x' || len(d.buf) != 0 {
		t.Fatalf("%+v", keys)
	}
}

func TestDecodeSplitSequences(t *testing.T) {
	stream := "a\x1b[1;5Cé\x1bOP\x1b[21~\x1b\r世\x1b[200~p\x1b[asted\x1b[201~z"
	whole, _ := decode(stream)
	if len(whole) != 9 {
		t.Fatalf("whole stream: %+v", whole)
	}
	b := []byte(stream)
	for split := range len(b) + 1 {
		got, d := decode(string(b[:split]), string(b[split:]))
		if !slices.Equal(got, whole) || len(d.buf) != 0 {
			t.Fatalf("split at %d: %+v", split, got)
		}
	}
	var chunks []string
	for _, c := range b {
		chunks = append(chunks, string([]byte{c}))
	}
	got, _ := decode(chunks...)
	if !slices.Equal(got, whole) {
		t.Fatalf("bytewise: %+v", got)
	}
}

func TestDecodeEscTimeout(t *testing.T) {
	for in, want := range map[string]Key{
		"\x1b":     {Code: KeyEsc},
		"\x1b[":    {Code: KeyRune, Rune: '[', Mod: ModAlt},
		"\x1bO":    {Code: KeyRune, Rune: 'O', Mod: ModAlt},
		"\xe4\xb8": {Code: KeyRune, Rune: '\uFFFD'},
	} {
		keys, d := decode(in)
		if len(keys) != 0 || len(d.buf) == 0 {
			t.Fatalf("%q decoded before timeout: %+v", in, keys)
		}
		d.Timeout(func(k Key) { keys = append(keys, k) })
		if len(keys) == 0 || keys[0] != want || len(d.buf) != 0 {
			t.Fatalf("%q after timeout: %+v", in, keys)
		}
	}
	// ESC ESC then timeout = Alt-Esc.
	keys, d := decode("\x1b\x1b")
	d.Timeout(func(k Key) { keys = append(keys, k) })
	if len(keys) != 1 || keys[0] != (Key{Code: KeyEsc, Mod: ModAlt}) {
		t.Fatalf("esc esc: %+v", keys)
	}
}

func TestEscapeTimerDoesNotSplitUTF8(t *testing.T) {
	for _, prefix := range []string{"", "\x1b", "\x1b\x1b"} {
		for _, r := range "世界e\u0301❤️👨\u200d👩" {
			var d Decoder
			var keys []Key
			emit := func(k Key) { keys = append(keys, k) }
			b := []byte(string(r))
			// Alt's ESC and the leading rune byte arrive together; every
			// later byte may arrive after an escape-timer deadline.
			d.Feed(append([]byte(prefix), b[0]), emit)
			for _, c := range b[1:] {
				if d.EscPending() {
					d.Timeout(emit)
				}
				d.Feed([]byte{c}, emit)
			}
			mod := Mod(0)
			if prefix != "" {
				mod = ModAlt
			}
			want := []Key{{Code: KeyRune, Rune: r, Mod: mod}}
			if !slices.Equal(keys, want) || len(d.buf) != 0 {
				t.Fatalf("delayed %q prefix %q: got %+v held=%q", r, prefix, keys, d.buf)
			}
		}
	}
}

func TestEscapeTimerAfterUTF8Transition(t *testing.T) {
	var d Decoder
	var keys []Key
	emit := func(k Key) { keys = append(keys, k) }
	d.Feed([]byte("\x1b"), emit)
	if !d.EscPending() {
		t.Fatal("lone escape did not request a timeout")
	}
	// A timer armed for ESC must not truncate the non-ESC UTF-8 prefix
	// left behind when the next read completes the Alt key.
	d.Feed([]byte("x\xe4"), emit)
	if len(d.buf) == 0 || d.EscPending() {
		t.Fatal("UTF-8 continuation incorrectly requested an escape timeout")
	}
	if d.EscPending() {
		d.Timeout(emit)
	}
	d.Feed([]byte("\xb8"), emit)
	if d.EscPending() {
		d.Timeout(emit)
	}
	d.Feed([]byte("\x96"), emit)
	want := []Key{{Code: KeyRune, Rune: 'x', Mod: ModAlt}, {Code: KeyRune, Rune: '世'}}
	if !slices.Equal(keys, want) || len(d.buf) != 0 {
		t.Fatalf("timer transition: got %+v held=%q", keys, d.buf)
	}
}

func TestDecodePaste(t *testing.T) {
	keys, _ := decode("x\x1b[200~line1\r\nline2\x1b[A\x03\x1b[201~y")
	if len(keys) != 3 || keys[1].Code != KeyPaste || keys[1].Text != "line1\r\nline2\x1b[A\x03" || keys[2].Rune != 'y' {
		t.Fatalf("%+v", keys)
	}
	// End marker split across reads, with a lookalike prefix inside.
	keys, d := decode("\x1b[200~a\x1b[20", "1x\x1b[2", "01~")
	if len(keys) != 1 || keys[0].Text != "a\x1b[201x" || len(d.buf) != 0 {
		t.Fatalf("split end: %+v", keys)
	}
	big := strings.Repeat("z", maxPaste+100)
	keys, _ = decode("\x1b[200~" + big + "\x1b[201~")
	if len(keys) != 1 || len(keys[0].Text) != maxPaste {
		t.Fatalf("paste cap: %d", len(keys[0].Text))
	}
}

func TestDecoderTake(t *testing.T) {
	_, d := decode("\x1b[1;")
	if string(d.Take()) != "\x1b[1;" || d.EscPending() {
		t.Fatal("take")
	}
	_, d = decode("\x1b[200~abc")
	if string(d.Take()) != "\x1b[200~abc" {
		t.Fatal("take in paste")
	}
}
