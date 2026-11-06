package vmwire

import (
	"bytes"
	"context"
	"encoding/hex"
	"io"
	"os"
	"os/exec"
	"strconv"
	"strings"
	"testing"
	"time"
)

func hello2Seed() (Binding, Contract2, Contract2, [32]byte, [32]byte) {
	var b Binding
	var c, s [32]byte
	for i := range b.Session {
		b.Session[i], b.Incarnation[i] = 0x11, 0x22
	}
	for i := range c {
		c[i], s[i] = 0x33, 0x44
	}
	required := Contract2{Contract{RequiredIsolation, 1 << 20, 128}, ChannelBudget{131072, 65536, 3}}
	available := Contract2{Contract{RequiredIsolation, 2 << 20, 256}, ChannelBudget{MaxWindowAggregate, MaxChannelWindow, MaxWindowChannels}}
	return b, required, available, c, s
}

func helloPair2(t *testing.T) (*HelloNegotiator2, *HelloNegotiator2) {
	t.Helper()
	b, required, available, cn, sn := hello2Seed()
	c, err := NewClientHello2(b, required, cn)
	if err != nil {
		t.Fatal(err)
	}
	s, err := NewServerHello2(b, available, sn)
	if err != nil {
		t.Fatal(err)
	}
	return c, s
}

func helloNext2(t *testing.T, h *HelloNegotiator2) Frame {
	t.Helper()
	f, err := h.Next()
	if err != nil || f == nil {
		t.Fatal("missing v2 hello", err)
	}
	return *f
}

func helloOffer2(t *testing.T, c, s *HelloNegotiator2) Frame {
	t.Helper()
	f := helloNext2(t, c)
	if c.Sent() != nil || s.Receive(f) != nil {
		t.Fatal("v2 offer failed")
	}
	return f
}

func helloAck2(t *testing.T, c, s *HelloNegotiator2) Frame {
	t.Helper()
	helloOffer2(t, c, s)
	f := helloNext2(t, s)
	if s.Sent() != nil || c.Receive(f) != nil {
		t.Fatal("v2 acknowledgement failed")
	}
	return f
}

func hello2Vectors(t *testing.T) map[string][]byte {
	t.Helper()
	data, err := os.ReadFile("../../../../spec/vectors/vm-hello2.tsv")
	if err != nil {
		t.Fatal(err)
	}
	previous := make(map[string][]byte)
	var input, expected bytes.Buffer
	record := func(raw []byte, accepted bool) {
		text := hex.EncodeToString(raw)
		if text == "" {
			text = "-"
		}
		input.WriteString(text + "\n")
		if accepted {
			expected.WriteString("accept\t" + text + "\n")
		} else {
			expected.WriteString("reject\n")
		}
	}
	for _, line := range strings.Split(string(data), "\n") {
		if line == "" || line[0] == '#' {
			continue
		}
		fields := strings.Split(line, "\t")
		if len(fields) != 4 {
			t.Fatal("bad hello2 vector")
		}
		var raw []byte
		if strings.HasPrefix(fields[2], "@") {
			base, ok := previous[fields[2][1:]]
			if !ok {
				t.Fatal("unknown hello2 base")
			}
			raw = bytes.Clone(base)
		} else {
			raw, err = hex.DecodeString(fields[2])
			if err != nil {
				t.Fatal(err)
			}
		}
		if fields[3] != "-" {
			for _, edit := range strings.Split(fields[3], ";") {
				key, value, ok := strings.Cut(edit, "=")
				if !ok {
					t.Fatal("bad hello2 edit")
				}
				if key == "size" {
					n, err := strconv.Atoi(value)
					if err != nil || n < 0 || n > HelloSize2+1 {
						t.Fatal("bad hello2 size")
					}
					next := make([]byte, n)
					copy(next, raw)
					raw = next
				} else {
					offset, err := strconv.Atoi(key)
					if err != nil {
						t.Fatal(err)
					}
					replacement, err := hex.DecodeString(value)
					if err != nil || offset < 0 || offset+len(replacement) > len(raw) {
						t.Fatal("bad hello2 replacement")
					}
					copy(raw[offset:], replacement)
				}
			}
		}
		previous[fields[0]] = raw
		accepted := fields[1] == "accept"
		if !accepted && fields[1] != "reject" {
			t.Fatal("bad hello2 expectation")
		}
		record(raw, accepted)
		t.Run(fields[0], func(t *testing.T) {
			m, err := decodeHello2(raw)
			if (err == nil) != accepted {
				t.Fatal("hello2 vector acceptance", err)
			}
			if accepted {
				encoded, err := encodeHello2(m)
				if err != nil || !bytes.Equal(encoded[:], raw) {
					t.Fatal("hello2 canonical encoding changed")
				}
				_, err = decodeHello(raw)
				if err != ErrHello {
					t.Fatal("v1 adopted v2 hello")
				}
			}
		})
		for cut := 0; cut < len(raw); cut++ {
			_, err := decodeHello2(raw[:cut])
			record(raw[:cut], err == nil)
		}
		for i := range raw {
			changed := bytes.Clone(raw)
			for bit := uint(0); bit < 8; bit++ {
				changed[i] ^= byte(1 << bit)
				_, err := decodeHello2(changed)
				record(changed, err == nil)
				changed[i] ^= byte(1 << bit)
			}
		}
	}
	if len(previous) != 49 {
		t.Fatal("missing hello2 vectors")
	}
	peer := os.Getenv("STING_VMHELLO2_TEST_PEER")
	if peer != "" {
		cmd := exec.Command(peer, "--peer")
		cmd.Stdin = &input
		got, err := cmd.CombinedOutput()
		if err != nil || !bytes.Equal(got, expected.Bytes()) {
			t.Fatalf("hello2 C differential: %v; output bytes=%d want=%d", err, len(got), expected.Len())
		}
	}
	return previous
}

func TestHello2Vectors(t *testing.T) { hello2Vectors(t) }

func TestHello2AgreementAndOwnership(t *testing.T) {
	b, required, available, cn, sn := hello2Seed()
	expected := required
	c, err := NewClientHello2(b, required, cn)
	if err != nil {
		t.Fatal(err)
	}
	s, err := NewServerHello2(b, available, sn)
	if err != nil {
		t.Fatal(err)
	}
	b, required, available, cn, sn = Binding{}, Contract2{}, Contract2{}, [32]byte{}, [32]byte{}
	_, err = c.Agreement()
	if err != ErrHello {
		t.Fatal("premature agreement")
	}
	offer := helloOffer2(t, c, s)
	clear(offer.Payload)
	ack := helloNext2(t, s)
	if c.Ready() || s.Ready() || s.Sent() != nil || c.Receive(ack) != nil {
		t.Fatal("ack readiness/ownership")
	}
	clear(ack.Payload)
	confirm := helloNext2(t, c)
	if c.Ready() || s.Ready() || c.Sent() != nil || !c.Ready() || s.Ready() || s.Receive(confirm) != nil || !s.Ready() {
		t.Fatal("confirmation full-write readiness")
	}
	for _, h := range []*HelloNegotiator2{c, s} {
		got, err := h.Agreement()
		if err != nil || got != expected {
			t.Fatal("v2 grant was not exact/copied", got, err)
		}
	}
	if s.Receive(confirm) != ErrHello || s.Ready() || s.Sent() != ErrHello {
		t.Fatal("replayed confirmation revived negotiation")
	}
}

func TestHello2BudgetsAndChangedGrants(t *testing.T) {
	for _, field := range []string{"memory", "pids", "capability", "aggregate", "channel", "count", "binding"} {
		t.Run("offer-"+field, func(t *testing.T) {
			b, required, available, cn, sn := hello2Seed()
			if field == "memory" {
				available.MemoryBytes = required.MemoryBytes - 1
			}
			if field == "pids" {
				available.Pids = required.Pids - 1
			}
			if field == "capability" {
				required.Capabilities |= HostNoSwap
			}
			if field == "aggregate" {
				available.ChannelBudget = ChannelBudget{65536, 65536, 4}
			}
			if field == "channel" {
				available.ChannelBudget = ChannelBudget{131072, 32768, 4}
			}
			if field == "count" {
				available.ChannelBudget = ChannelBudget{131072, 65536, 2}
			}
			c, err := NewClientHello2(b, required, cn)
			if err != nil {
				t.Fatal(err)
			}
			if field == "binding" {
				b.Session[0] ^= 1
			}
			s, err := NewServerHello2(b, available, sn)
			if err != nil {
				t.Fatal(err)
			}
			offer := helloNext2(t, c)
			if c.Sent() != nil || s.Receive(offer) != ErrHello || s.Ready() || s.Sent() != ErrHello {
				t.Fatal("unsupported offer accepted")
			}
		})
	}
	for _, confirmation := range []bool{false, true} {
		for field := 0; field < 6; field++ {
			c, s := helloPair2(t)
			helloOffer2(t, c, s)
			frame := helloNext2(t, s)
			if s.Sent() != nil {
				t.Fatal("ack commit")
			}
			receiver := c
			if confirmation {
				if c.Receive(frame) != nil {
					t.Fatal("ack receive")
				}
				frame, receiver = helloNext2(t, c), s
			}
			m, err := decodeHello2(frame.Payload)
			if err != nil {
				t.Fatal(err)
			}
			switch field {
			case 0:
				m.windows.AggregateBytes++
			case 1:
				m.windows.AggregateBytes--
			case 2:
				m.windows.PerChannelBytes++
			case 3:
				m.windows.PerChannelBytes--
			case 4:
				m.windows.Channels++
			case 5:
				m.windows.Channels--
			}
			p, err := encodeHello2(m)
			if err != nil {
				t.Fatal("mutation was not independently valid", err)
			}
			frame.Payload = p[:]
			if receiver.Receive(frame) != ErrHello || receiver.Ready() || receiver.Sent() != ErrHello {
				t.Fatal("changed v2 grant accepted", confirmation, field)
			}
		}
	}
}

func TestHello2MisuseAndDefaults(t *testing.T) {
	for _, h := range []*HelloNegotiator2{nil, {}} {
		if h.Ready() || h.Sent() != ErrHello || h.Receive(Frame{}) != ErrHello {
			t.Fatal("default hello2 active")
		}
		f, err := h.Next()
		if f != nil || err != ErrHello {
			t.Fatal("default hello2 emitted frame")
		}
		h.Abort()
	}
	for stage := 0; stage < 3; stage++ {
		c, s := helloPair2(t)
		active := c
		if stage > 0 {
			helloOffer2(t, c, s)
			active = s
		}
		if stage == 2 {
			ack := helloNext2(t, s)
			if s.Sent() != nil || c.Receive(ack) != nil {
				t.Fatal("ack failed")
			}
			active = c
		}
		_ = helloNext2(t, active)
		f, err := active.Next()
		if f != nil || err != ErrHello {
			t.Fatal("overlapping write staged")
		}
		if active.Sent() != ErrHello || active.Ready() {
			t.Fatal("late write revived failed negotiation")
		}
	}
	c, s := helloPair2(t)
	offer := helloNext2(t, c)
	if s.Receive(offer) != nil {
		t.Fatal("offer receive")
	}
	ack := helloNext2(t, s)
	if c.Receive(ack) != ErrHello || c.Ready() {
		t.Fatal("ack accepted before offer commit")
	}
	c, s = helloPair2(t)
	helloAck2(t, c, s)
	_ = helloNext2(t, c)
	c.Abort()
	if c.Sent() != ErrHello || c.Ready() {
		t.Fatal("abort revived")
	}
}

func TestHello2ConstructorsAndWaiting(t *testing.T) {
	for field := 0; field < 8; field++ {
		b, r, _, cn, sn := hello2Seed()
		switch field {
		case 0:
			b = Binding{}
		case 1:
			r.Contract = Contract{}
		case 2:
			r.ChannelBudget = ChannelBudget{}
		case 3:
			r.PerChannelBytes = 0
		case 4:
			r.AggregateBytes = MaxWindowAggregate + 1
		case 5:
			r.Channels = MaxWindowChannels + 1
		case 6:
			cn, sn = [32]byte{}, [32]byte{}
		case 7:
			r.Capabilities = 0
		}
		c, ec := NewClientHello2(b, r, cn)
		s, es := NewServerHello2(b, r, sn)
		if c != nil || s != nil || ec != ErrHello || es != ErrHello {
			t.Fatal("invalid constructor profile/nonce/binding admitted", field)
		}
	}
	c, s := helloPair2(t)
	f, err := s.Next()
	if f != nil || err != nil {
		t.Fatal("server did not wait for offer")
	}
	helloOffer2(t, c, s)
	f, err = c.Next()
	if f != nil || err != nil {
		t.Fatal("client did not wait for acknowledgement")
	}
	ack := helloNext2(t, s)
	if s.Sent() != nil || c.Receive(ack) != nil {
		t.Fatal("ack failed")
	}
	f, err = s.Next()
	if f != nil || err != nil {
		t.Fatal("server did not wait for confirmation")
	}
	c, _ = helloPair2(t)
	if c.Sent() != ErrHello || c.Ready() {
		t.Fatal("premature Sent activated client")
	}
}

func TestHello2CTranscript(t *testing.T) {
	peer := os.Getenv("STING_VMHELLO2_TEST_PEER")
	if peer == "" {
		t.Skip("run test-platform-vmhello2 for real C state interoperability")
	}
	for _, role := range []string{"--server", "--client"} {
		t.Run(role, func(t *testing.T) {
			ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
			defer cancel()
			cmd := exec.CommandContext(ctx, peer, role)
			in, err := cmd.StdinPipe()
			if err != nil {
				t.Fatal(err)
			}
			t.Cleanup(func() { in.Close() })
			out, err := cmd.StdoutPipe()
			if err != nil {
				t.Fatal(err)
			}
			t.Cleanup(func() { out.Close() })
			var stderr bytes.Buffer
			cmd.Stderr = &stderr
			err = cmd.Start()
			if err != nil {
				t.Fatal(err)
			}
			waited := false
			t.Cleanup(func() {
				in.Close()
				if !waited {
					cmd.Process.Kill()
					cmd.Wait()
				}
			})
			c, s := helloPair2(t)
			local := c
			if role == "--client" {
				local = s
			}
			decoder := NewDecoder2(out)
			for !local.Ready() {
				f, err := local.Next()
				if err != nil {
					t.Fatal(err)
				}
				if f != nil {
					h, err := EncodeHeader2(f.Header)
					if err != nil {
						t.Fatal(err)
					}
					data := append(h[:], f.Payload...)
					n, err := in.Write(data)
					if err != nil || n != len(data) || local.Sent() != nil {
						t.Fatal("C transcript write", err)
					}
					if local.Ready() {
						break
					}
				}
				frame, err := decoder.ReadFrame()
				if err != nil || local.Receive(frame) != nil {
					t.Fatal("C transcript read", err, stderr.String())
				}
			}
			in.Close()
			_, err = decoder.ReadFrame()
			if err != io.EOF {
				t.Fatal("C transcript trailing bytes", err)
			}
			err = cmd.Wait()
			waited = true
			if err != nil {
				t.Fatal(err, stderr.String())
			}
			_, required, _, _, _ := hello2Seed()
			agreement, err := local.Agreement()
			if err != nil || agreement != required {
				t.Fatal("C transcript changed grant")
			}
		})
	}
}

func FuzzHello2(f *testing.F) {
	b, required, _, cn, _ := hello2Seed()
	p, _ := encodeHello2(helloMessage2{helloMessage{phase: 1, Binding: b, Contract: required.Contract, client: cn}, required.ChannelBudget})
	f.Add(p[:])
	f.Fuzz(func(t *testing.T, raw []byte) {
		m, err := decodeHello2(raw)
		if err == nil {
			encoded, err := encodeHello2(m)
			if err != nil || !bytes.Equal(encoded[:], raw) {
				t.Fatal("hello2 round trip changed")
			}
			if !m.windows.valid() || !m.base.valid() {
				t.Fatal("hello2 admitted invalid fields")
			}
		}
	})
}

func FuzzHello2Transcript(f *testing.F) {
	b, required, _, cn, sn := hello2Seed()
	for phase := uint8(1); phase <= 3; phase++ {
		m := helloMessage2{helloMessage{phase: phase, Binding: b, Contract: required.Contract, client: cn}, required.ChannelBudget}
		if phase != 1 {
			m.base.server = sn
		}
		p, _ := encodeHello2(m)
		seq := uint64(1)
		if phase == 3 {
			seq = 2
		}
		f.Add(phase-1, uint8(Hello), seq, p[:])
	}
	f.Fuzz(func(t *testing.T, stage, kind uint8, seq uint64, raw []byte) {
		stage %= 3
		if len(raw) > HelloSize2+1 {
			raw = raw[:HelloSize2+1]
		}
		c, s := helloPair2(t)
		receiver := s
		if stage == 1 {
			helloOffer2(t, c, s)
			_ = helloNext2(t, s)
			if s.Sent() != nil {
				t.Fatal("ack commit")
			}
			receiver = c
		} else if stage == 2 {
			helloAck2(t, c, s)
		}
		err := receiver.Receive(Frame{Header: Header{Kind: Kind(kind), Length: HelloSize2, Sequence: seq}, Payload: raw})
		if err != nil {
			if receiver.Ready() || receiver.Sent() != ErrHello {
				t.Fatal("bad receive revived hello2")
			}
			out, err := receiver.Next()
			if out != nil || err != ErrHello {
				t.Fatal("bad receive emitted hello2")
			}
			return
		}
		m, err := decodeHello2(raw)
		if err != nil || m.base.Binding != b || kind != uint8(Hello) || m.base.phase != stage+1 || seq != 1+uint64(stage/2) {
			t.Fatal("accepted malformed/misassociated transcript")
		}
		if stage == 0 {
			_, _, available, _, _ := hello2Seed()
			if receiver.Ready() || m.base.Capabilities&^available.Capabilities != 0 || m.base.MemoryBytes > available.MemoryBytes || m.base.Pids > available.Pids ||
				m.windows.AggregateBytes > available.AggregateBytes || m.windows.PerChannelBytes > available.PerChannelBytes || m.windows.Channels > available.Channels {
				t.Fatal("offer escaped available profile")
			}
		} else {
			if m.windows != required.ChannelBudget || m.base.Contract != required.Contract || m.base.client != cn || (stage == 2 && m.base.server != sn) {
				t.Fatal("changed agreement accepted")
			}
			if receiver.Ready() != (stage == 2) {
				t.Fatal("premature/missing readiness")
			}
		}
	})
}
