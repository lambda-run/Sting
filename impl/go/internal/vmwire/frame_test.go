package vmwire

import (
	"bufio"
	"bytes"
	"encoding/hex"
	"errors"
	"io"
	"math"
	"net"
	"os"
	"strings"
	"testing"
	"testing/iotest"
	"time"
)

func TestSharedHeaders(t *testing.T) {
	f, err := os.Open("../../../../spec/vectors/vm-wire.tsv")
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	sc := bufio.NewScanner(f)
	count := 0
	for sc.Scan() {
		line := sc.Text()
		if strings.HasPrefix(line, "#") || line == "" {
			continue
		}
		fields := strings.Split(line, "\t")
		if len(fields) != 3 {
			t.Fatal("invalid vector", line)
		}
		count++
		t.Run(fields[0], func(t *testing.T) {
			raw, err := hex.DecodeString(fields[2])
			if err != nil {
				t.Fatal(err)
			}
			h, err := DecodeHeader(raw)
			if fields[1] == "reject" {
				if !errors.Is(err, ErrHeader) {
					t.Fatalf("accepted invalid header: %v", err)
				}
				return
			}
			if fields[1] != "accept" || err != nil {
				t.Fatalf("%s: %v", fields[1], err)
			}
			encoded, err := EncodeHeader(h)
			if err != nil || !bytes.Equal(encoded[:], raw) {
				t.Fatalf("round trip changed header: %x (%v)", encoded, err)
			}
		})
	}
	if sc.Err() != nil || count != 31 {
		t.Fatalf("vectors=%d: %v", count, sc.Err())
	}
}

func wire(t *testing.T, seq uint64, payload string) []byte {
	t.Helper()
	h, err := EncodeHeader(Header{Kind: Data, Length: uint32(len(payload)), Channel: 1, Request: 1, Sequence: seq})
	if err != nil {
		t.Fatal(err)
	}
	return append(h[:], payload...)
}

func TestFragmentationCoalescingAndTruncation(t *testing.T) {
	one := wire(t, 1, "a\x00ü")
	two := wire(t, 2, "second")
	all := append(append([]byte{}, one...), two...)
	for _, input := range []io.Reader{bytes.NewReader(all), iotest.OneByteReader(bytes.NewReader(all))} {
		d := NewDecoder(input)
		for _, want := range []string{"a\x00ü", "second"} {
			f, err := d.ReadFrame()
			if err != nil || string(f.Payload) != want {
				t.Fatalf("payload=%q, error=%v", f.Payload, err)
			}
		}
		_, err := d.ReadFrame()
		if err != io.EOF {
			t.Fatal("boundary EOF:", err)
		}
		_, err = d.ReadFrame()
		if err != ErrFailed {
			t.Fatal("EOF must be terminal:", err)
		}
	}
	for n := 1; n < len(one); n++ {
		d := NewDecoder(bytes.NewReader(one[:n]))
		_, err := d.ReadFrame()
		if err != io.ErrUnexpectedEOF {
			t.Fatalf("truncated at %d: %v", n, err)
		}
		_, err = d.ReadFrame()
		if err != ErrFailed {
			t.Fatal("reused failed decoder:", err)
		}
	}
}

func TestSequenceIsTerminal(t *testing.T) {
	for _, ns := range [][]uint64{{0}, {2}, {1, 1}, {1, 3}} {
		var s Sequence
		for i, n := range ns {
			err := s.Accept(n)
			if (err != nil) != (i == len(ns)-1) {
				t.Fatalf("sequence %v at %d: %v", ns, i, err)
			}
		}
		if s.Accept(s.last+1) != ErrSequence {
			t.Fatal("failure did not fence stream")
		}
	}
	s := Sequence{last: math.MaxUint64 - 1}
	if s.Accept(math.MaxUint64) != nil || s.Accept(0) != ErrSequence || s.Accept(1) != ErrSequence {
		t.Fatal("sequence wrapped")
	}
	d := NewDecoder(bytes.NewReader(append(wire(t, 1, "x"), wire(t, 1, "replay")...)))
	_, err := d.ReadFrame()
	if err != nil {
		t.Fatal(err)
	}
	_, err = d.ReadFrame()
	if err != ErrSequence {
		t.Fatal("replay accepted:", err)
	}
}

func TestRejectBeforeReadingPayload(t *testing.T) {
	b := wire(t, 1, "x")[:HeaderSize]
	b[8], b[9], b[10], b[11] = 255, 255, 255, 255
	r := bytes.NewReader(b)
	d := NewDecoder(r)
	_, err := d.ReadFrame()
	if err != ErrHeader || r.Len() != 0 {
		t.Fatalf("invalid length not rejected at header: %v", err)
	}
	_, err = d.ReadFrame()
	if err != ErrFailed {
		t.Fatal(err)
	}
}

func TestMaximumPayloadAndCallerCancellation(t *testing.T) {
	h := Header{Kind: Request, Length: MaxPayload, Request: 1, Sequence: 1}
	raw, err := EncodeHeader(h)
	if err != nil {
		t.Fatal(err)
	}
	body := bytes.Repeat([]byte{0x5a}, MaxPayload)
	d := NewDecoder(io.MultiReader(bytes.NewReader(raw[:]), bytes.NewReader(body)))
	f, err := d.ReadFrame()
	if err != nil || !bytes.Equal(body, f.Payload) {
		t.Fatal("maximum frame:", err)
	}
	input, output := net.Pipe()
	defer input.Close()
	defer output.Close()
	deadline := time.Now().Add(2 * time.Second)
	input.SetDeadline(deadline)
	output.SetDeadline(deadline)
	d = NewDecoder(input)
	done := make(chan error, 1)
	go func() {
		_, err := d.ReadFrame()
		done <- err
	}()
	// Synchronous pipe write completes only once the decoder consumes it;
	// the decoder is then waiting for the rest of this bounded payload.
	_, err = output.Write(append(raw[:], 1))
	if err != nil {
		t.Fatal(err)
	}
	input.Close() // caller cancellation must interrupt the blocked read
	select {
	case err := <-done:
		if err == nil {
			t.Fatal("partial payload completed after close")
		}
	case <-time.After(time.Second):
		t.Fatal("caller close did not interrupt decoder")
	}
	_, err = d.ReadFrame()
	if err != ErrFailed {
		t.Fatal("canceled decoder reused:", err)
	}
}

func FuzzHeader(f *testing.F) {
	h, _ := EncodeHeader(Header{Kind: Hello, Length: 1, Sequence: 1})
	f.Add(h[:])
	f.Add([]byte{})
	f.Fuzz(func(t *testing.T, p []byte) {
		h, err := DecodeHeader(p)
		if err != nil {
			return
		}
		b, err := EncodeHeader(h)
		if err != nil || !bytes.Equal(p, b[:]) {
			t.Fatal("noncanonical accepted header")
		}
	})
}
