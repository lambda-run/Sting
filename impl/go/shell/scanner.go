package shell

// scanner strips barriers (ESC ] 6973 ; <nonce> ; <status> BEL, spec/shell.md
// "Records") from a byte stream. A barrier may be split across reads: a
// possible barrier prefix at the end of a read is held back until the next
// read decides it, so no partial barrier is ever forwarded.
type scanner struct {
	prefix []byte // ESC ] 6973 ; nonce ;
	tail   []byte // undecided bytes carried to the next feed
	join   []byte // reused buffer for tail+next read
}

// maxStatusDigits bounds the status field ($? is 0..255).
const maxStatusDigits = 3

func newScanner(nonce string) *scanner {
	return &scanner{prefix: []byte("\x1b]6973;" + nonce + ";")}
}

// feed scans p. out receives forwarded bytes (only valid during the call)
// and barrier each barrier's status, in stream order.
func (s *scanner) feed(p []byte, out func([]byte), barrier func(int)) {
	data := p
	if len(s.tail) > 0 {
		s.join = append(append(s.join[:0], s.tail...), p...)
		data = s.join
		s.tail = s.tail[:0]
	}
	start := 0
	for i := 0; i < len(data); i++ {
		if data[i] != 0x1b {
			continue
		}
		n, status, state := s.match(data[i:])
		switch state {
		case matchNo:
			continue
		case matchPartial:
			out(data[start:i])
			s.tail = append(s.tail, data[i:]...)
			return
		}
		out(data[start:i])
		barrier(status)
		i += n - 1
		start = i + 1
	}
	out(data[start:])
}

const (
	matchNo = iota
	matchPartial
	matchFull
)

// match tests whether b (starting at ESC) begins with a barrier.
func (s *scanner) match(b []byte) (n, status, state int) {
	k := min(len(b), len(s.prefix))
	for j := range k {
		if b[j] != s.prefix[j] {
			return 0, 0, matchNo
		}
	}
	if len(b) < len(s.prefix) {
		return 0, 0, matchPartial
	}
	j := len(s.prefix)
	digits := 0
	for ; j < len(b); j++ {
		c := b[j]
		if c == 0x07 {
			if digits == 0 {
				return 0, 0, matchNo
			}
			return j + 1, status, matchFull
		}
		if c < '0' || c > '9' || digits == maxStatusDigits {
			return 0, 0, matchNo
		}
		status = status*10 + int(c-'0')
		digits++
	}
	return 0, 0, matchPartial
}
