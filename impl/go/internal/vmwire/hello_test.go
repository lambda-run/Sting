package vmwire

import (
	"bufio"
	"bytes"
	"encoding/hex"
	"os"
	"strconv"
	"strings"
	"testing"
)

func TestSharedHelloVectors(t *testing.T) {
	f, err := os.Open("../../../../spec/vectors/vm-hello.tsv")
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	scanner := bufio.NewScanner(f)
	previous := make(map[string][]byte)
	count := 0
	for scanner.Scan() {
		if strings.HasPrefix(scanner.Text(), "#") {
			continue
		}
		fields := strings.Split(scanner.Text(), "\t")
		if len(fields) != 4 {
			t.Fatal("malformed hello vector")
		}
		var p []byte
		if strings.HasPrefix(fields[2], "@") {
			base, ok := previous[fields[2][1:]]
			if !ok {
				t.Fatal("unknown vector base")
			}
			p = bytes.Clone(base)
		} else {
			p, err = hex.DecodeString(fields[2])
			if err != nil {
				t.Fatal(err)
			}
		}
		if fields[3] != "-" {
			key, value, ok := strings.Cut(fields[3], "=")
			if !ok {
				t.Fatal("invalid edit")
			}
			if key == "size" {
				n, err := strconv.Atoi(value)
				if err != nil || n < 0 || n > HelloSize+1 {
					t.Fatal("invalid size")
				}
				q := make([]byte, n)
				copy(q, p)
				p = q
			} else {
				offset, err := strconv.Atoi(key)
				if err != nil {
					t.Fatal(err)
				}
				edit, err := hex.DecodeString(value)
				if err != nil || offset < 0 || offset+len(edit) > len(p) {
					t.Fatal("invalid byte edit")
				}
				copy(p[offset:], edit)
			}
		}
		previous[fields[0]] = p
		count++
		t.Run(fields[0], func(t *testing.T) {
			m, err := decodeHello(p)
			if fields[1] == "reject" {
				if err != ErrHello {
					t.Fatalf("invalid hello accepted: %v", err)
				}
				return
			}
			if fields[1] != "accept" || err != nil {
				t.Fatalf("valid hello rejected: %v", err)
			}
			out, err := encodeHello(m)
			if err != nil || !bytes.Equal(p, out[:]) {
				t.Fatal("noncanonical hello round trip")
			}
		})
	}
	if scanner.Err() != nil || count != 26 {
		t.Fatalf("vectors=%d error=%v", count, scanner.Err())
	}
}

func helloPair(t *testing.T) (*HelloNegotiator, *HelloNegotiator) {
	t.Helper()
	var binding Binding
	var c, s [32]byte
	for i := range binding.Session {
		binding.Session[i], binding.Incarnation[i] = 0x11, 0x22
	}
	for i := range c {
		c[i], s[i] = 0x33, 0x44
	}
	contract := Contract{RequiredIsolation, 1 << 20, 128}
	client, err := NewClientHello(binding, contract, c)
	if err != nil {
		t.Fatal(err)
	}
	server, err := NewServerHello(binding, Contract{RequiredIsolation, 2 << 20, 256}, s)
	if err != nil {
		t.Fatal(err)
	}
	return client, server
}

func helloNext(t *testing.T, h *HelloNegotiator) Frame {
	t.Helper()
	f, err := h.Next()
	if err != nil || f == nil {
		t.Fatalf("expected outgoing hello: %v", err)
	}
	return *f
}

func exchangeOffer(t *testing.T, c, s *HelloNegotiator) Frame {
	t.Helper()
	f := helloNext(t, c)
	if c.Sent() != nil || s.Receive(f) != nil {
		t.Fatal("offer failed")
	}
	return f
}

func TestHelloReadinessAndWriteCommit(t *testing.T) {
	c, s := helloPair(t)
	_, err := c.Agreement()
	if err == nil {
		t.Fatal("agreement exposed before ready")
	}
	exchangeOffer(t, c, s)
	ack := helloNext(t, s)
	if c.Ready() || s.Ready() {
		t.Fatal("ready before acknowledgement")
	}
	if s.Sent() != nil || c.Receive(ack) != nil {
		t.Fatal("ack failed")
	}
	confirm := helloNext(t, c)
	if c.Ready() || s.Ready() {
		t.Fatal("ready before confirmation write commit")
	}
	if c.Sent() != nil || !c.Ready() || s.Ready() {
		t.Fatal("client commit incorrect")
	}
	if s.Receive(confirm) != nil || !s.Ready() {
		t.Fatal("server confirmation failed")
	}
	a, ea := c.Agreement()
	b, eb := s.Agreement()
	if ea != nil || eb != nil || a != b || a.MemoryBytes != 1<<20 || a.Pids != 128 {
		t.Fatal("agreement changed")
	}
	if s.Receive(confirm) != ErrHello || s.Ready() {
		t.Fatal("replayed confirmation accepted")
	}
	_, err = s.Next()
	if err != ErrHello {
		t.Fatal("failed hello reused")
	}
	c.Abort()
	if c.Ready() || c.Sent() != ErrHello {
		t.Fatal("cancelled session revived readiness")
	}
}

func TestHelloRejectsMutationBeforeReadiness(t *testing.T) {
	for _, phase := range []string{"offer", "ack", "confirm"} {
		for _, offset := range []int{0, 1, 2, 8, 24, 40, 72, 104, 112, 120, 127} {
			t.Run(phase+"/"+strconv.Itoa(offset), func(t *testing.T) {
				c, s := helloPair(t)
				var f Frame
				receiver := s
				switch phase {
				case "offer":
					f = helloNext(t, c)
					c.Sent()
				case "ack":
					exchangeOffer(t, c, s)
					f = helloNext(t, s)
					s.Sent()
					receiver = c
				case "confirm":
					exchangeOffer(t, c, s)
					ack := helloNext(t, s)
					s.Sent()
					c.Receive(ack)
					f = helloNext(t, c)
					c.Sent()
				}
				if phase == "offer" && offset == 40 {
					clear(f.Payload[40:72])
				} else if phase == "ack" && offset == 72 {
					clear(f.Payload[72:104])
				} else {
					f.Payload[offset] ^= 1
				}
				if receiver.Receive(f) != ErrHello || receiver.Ready() {
					t.Fatal("mutated handshake accepted")
				}
				if receiver.Sent() != ErrHello {
					t.Fatal("terminal state revived")
				}
			})
		}
	}
}

func TestHelloRejectsUnsupportedContractAndOrdering(t *testing.T) {
	for _, mutate := range []func(*HelloNegotiator){
		func(h *HelloNegotiator) { h.budget.Capabilities &^= NoGuestNIC },
		func(h *HelloNegotiator) { h.budget.MemoryBytes = 1 },
		func(h *HelloNegotiator) { h.budget.Pids = 1 },
	} {
		c, s := helloPair(t)
		mutate(s)
		if s.Receive(helloNext(t, c)) != ErrHello || s.Ready() {
			t.Fatal("unsupported guarantees accepted")
		}
	}
	c, s := helloPair(t)
	c.msg.Capabilities |= HostNoSwap
	if s.Receive(helloNext(t, c)) != ErrHello {
		t.Fatal("guest no-swap substituted for host no-swap")
	}
	c, s = helloPair(t)
	f := helloNext(t, c)
	f.Kind = Request
	if s.Receive(f) != ErrHello {
		t.Fatal("operation accepted before negotiation")
	}
	c, _ = helloPair(t)
	helloNext(t, c)
	_, err := c.Next()
	if err != ErrHello || c.Ready() {
		t.Fatal("uncommitted frame silently resent")
	}
	c, s = helloPair(t)
	offer := exchangeOffer(t, c, s)
	if s.Receive(offer) != ErrHello {
		t.Fatal("repeated offer accepted")
	}
}

func TestHelloConstructorsFailClosed(t *testing.T) {
	c, _ := helloPair(t)
	for _, contract := range []Contract{
		{RequiredIsolation, 0, 128}, {RequiredIsolation, 1 << 63, 128},
		{RequiredIsolation, 1 << 20, 0}, {RequiredIsolation, 1 << 20, 4097},
		{RequiredIsolation &^ NoGuestNIC, 1 << 20, 128}, {KnownCapabilities | 1<<63, 1 << 20, 128},
	} {
		client, err := NewClientHello(c.msg.Binding, contract, c.msg.client)
		if client != nil || err != ErrHello {
			t.Fatal("invalid client contract accepted")
		}
		server, err := NewServerHello(c.msg.Binding, contract, c.msg.client)
		if server != nil || err != ErrHello {
			t.Fatal("invalid server profile accepted")
		}
	}
	for _, binding := range []Binding{{}, {Session: [16]byte{1}}, {Incarnation: [16]byte{2}}} {
		client, err := NewClientHello(binding, c.msg.Contract, c.msg.client)
		if client != nil || err != ErrHello {
			t.Fatal("invalid client binding accepted")
		}
		server, err := NewServerHello(binding, c.msg.Contract, c.msg.client)
		if server != nil || err != ErrHello {
			t.Fatal("invalid server binding accepted")
		}
	}
	client, err := NewClientHello(c.msg.Binding, c.msg.Contract, [32]byte{})
	if client != nil || err != ErrHello {
		t.Fatal("zero client nonce accepted")
	}
	server, err := NewServerHello(c.msg.Binding, c.msg.Contract, [32]byte{})
	if server != nil || err != ErrHello {
		t.Fatal("zero server nonce accepted")
	}
	for _, change := range []func(*Frame){
		func(f *Frame) { f.Sequence = 2 }, func(f *Frame) { f.Request = 1 },
		func(f *Frame) { f.Channel = 1 }, func(f *Frame) { f.Length-- },
		func(f *Frame) { f.Payload = f.Payload[:len(f.Payload)-1] },
	} {
		c, s := helloPair(t)
		frame := helloNext(t, c)
		change(&frame)
		if s.Receive(frame) != ErrHello || s.Ready() {
			t.Fatal("invalid hello frame accepted")
		}
	}
}

func TestHelloKeepsApplicationSequence(t *testing.T) {
	c, s := helloPair(t)
	var clientInput, serverInput bytes.Buffer
	clientDecoder, serverDecoder := NewDecoder(&clientInput), NewDecoder(&serverInput)
	write := func(dst *bytes.Buffer, frame Frame) {
		t.Helper()
		header, err := EncodeHeader(frame.Header)
		if err != nil {
			t.Fatal(err)
		}
		dst.Write(header[:])
		dst.Write(frame.Payload)
	}
	for _, step := range []struct {
		sender, receiver *HelloNegotiator
		input            *bytes.Buffer
		decoder          *Decoder
	}{{c, s, &serverInput, serverDecoder}, {s, c, &clientInput, clientDecoder}, {c, s, &serverInput, serverDecoder}} {
		write(step.input, helloNext(t, step.sender))
		frame, err := step.decoder.ReadFrame()
		if err != nil || step.sender.Sent() != nil || step.receiver.Receive(frame) != nil {
			t.Fatal("framed hello failed:", err)
		}
	}
	if !c.Ready() || !s.Ready() {
		t.Fatal("hello not ready")
	}
	for _, step := range []struct {
		input    *bytes.Buffer
		decoder  *Decoder
		kind     Kind
		sequence uint64
	}{{&serverInput, serverDecoder, Request, 3}, {&clientInput, clientDecoder, Reply, 2}} {
		frame := Frame{Header: Header{Kind: step.kind, Length: 1, Request: 1, Sequence: step.sequence}, Payload: []byte{'x'}}
		write(step.input, frame)
		got, err := step.decoder.ReadFrame()
		if err != nil || got.Sequence != frame.Sequence {
			t.Fatal("application sequence lost:", err)
		}
		write(step.input, frame)
		_, err = step.decoder.ReadFrame()
		if err == nil {
			t.Fatal("application replay accepted after hello")
		}
	}
}

func TestHelloAbortFencesEveryPhase(t *testing.T) {
	for stage := 0; stage < 7; stage++ {
		c, s := helloPair(t)
		var offer, ack, confirm Frame
		if stage > 0 {
			offer = helloNext(t, c)
		}
		if stage > 1 {
			if c.Sent() != nil || s.Receive(offer) != nil {
				t.Fatal("offer failed")
			}
		}
		if stage > 2 {
			ack = helloNext(t, s)
		}
		if stage > 3 {
			if s.Sent() != nil || c.Receive(ack) != nil {
				t.Fatal("ack failed")
			}
		}
		if stage > 4 {
			confirm = helloNext(t, c)
		}
		if stage > 5 {
			if c.Sent() != nil || s.Receive(confirm) != nil {
				t.Fatal("confirmation failed")
			}
		}
		for _, h := range []*HelloNegotiator{c, s} {
			h.Abort()
			h.Abort()
			if h.Ready() || h.Sent() != ErrHello {
				t.Fatalf("stage %d: late write revived aborted negotiation", stage)
			}
			_, err := h.Agreement()
			if err != ErrHello {
				t.Fatal("aborted agreement exposed")
			}
			_, err = h.Next()
			if err != ErrHello {
				t.Fatal("aborted negotiation emitted a frame")
			}
		}
	}
}

func FuzzHello(f *testing.F) {
	f.Add(make([]byte, HelloSize))
	m := helloMessage{phase: 1, Binding: Binding{Session: [16]byte{1}, Incarnation: [16]byte{2}},
		client: [32]byte{3}, Contract: Contract{RequiredIsolation, 1 << 20, 128}}
	seed, err := encodeHello(m)
	if err != nil {
		f.Fatal(err)
	}
	f.Add(seed[:])
	f.Fuzz(func(t *testing.T, p []byte) {
		m, err := decodeHello(p)
		if err != nil {
			return
		}
		encoded, err := encodeHello(m)
		if err != nil || !bytes.Equal(encoded[:], p) {
			t.Fatal("noncanonical hello accepted")
		}
	})
}
