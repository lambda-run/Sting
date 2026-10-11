package sse

import (
	"errors"
	"io"
	"strings"
	"testing"
	"testing/iotest"
)

func collect(t *testing.T, r io.Reader) ([]Event, error) {
	t.Helper()
	rd := NewReader(r)
	var out []Event
	for {
		e, err := rd.Next()
		if err != nil {
			if err == io.EOF {
				return out, nil
			}
			return out, err
		}
		out = append(out, Event{Type: e.Type, Data: append([]byte(nil), e.Data...), ID: e.ID, Retry: e.Retry})
	}
}

func TestParseFieldsAndLineEndings(t *testing.T) {
	stream := "\xEF\xBB\xBFevent: a\r\ndata: one\r\ndata:two\r\n\r\n" + // CRLF, BOM, no-space value
		": comment\n\nid: 7\nretry: 1500\ndata:  lead\n\n" + // comment-only block dispatches nothing; one leading space stripped
		"event: b\rdata: cr\r\r" + // bare CR
		"data\n\n" + // field with no colon: empty data -> not dispatched
		"data:\ndata:\n\n" + // two empty data lines -> "\n"
		"bogus: x\ndata: last\n\n" +
		"data: unterminated" // discarded at EOF
	for _, name := range []string{"whole", "onebyte", "half"} {
		var r io.Reader = strings.NewReader(stream)
		switch name {
		case "onebyte":
			r = iotest.OneByteReader(r)
		case "half":
			r = iotest.HalfReader(r)
		}
		evs, err := collect(t, r)
		if err != nil {
			t.Fatalf("%s: %v", name, err)
		}
		want := []Event{
			{Type: "a", Data: []byte("one\ntwo")},
			{Data: []byte(" lead"), ID: "7", Retry: 1500},
			{Type: "b", Data: []byte("cr"), ID: "7"},
			{Data: []byte("\n"), ID: "7"},
			{Data: []byte("last"), ID: "7"},
		}
		if len(evs) != len(want) {
			t.Fatalf("%s: got %d events %+v", name, len(evs), evs)
		}
		for i := range want {
			g, w := evs[i], want[i]
			if g.Type != w.Type || string(g.Data) != string(w.Data) || g.ID != w.ID || g.Retry != w.Retry {
				t.Errorf("%s: event %d = %+v (data %q), want %+v (data %q)", name, i, g, g.Data, w, w.Data)
			}
		}
	}
}

func TestBounds(t *testing.T) {
	rd := NewReader(strings.NewReader("data: " + strings.Repeat("x", 100) + "\n\n"))
	rd.MaxLine = 50
	_, err := rd.Next()
	if !errors.Is(err, ErrTooLarge) {
		t.Fatalf("long line: %v", err)
	}
	rd = NewReader(strings.NewReader(strings.Repeat("data: 0123456789\n", 10) + "\n"))
	rd.MaxEvent = 64
	_, err = rd.Next()
	if !errors.Is(err, ErrTooLarge) {
		t.Fatalf("large event: %v", err)
	}
}

func TestReadErrorPropagates(t *testing.T) {
	boom := errors.New("boom")
	rd := NewReader(io.MultiReader(strings.NewReader("data: x\n"), iotest.ErrReader(boom)))
	_, err := rd.Next()
	if !errors.Is(err, boom) {
		t.Fatalf("got %v", err)
	}
}
