package vmwire

import (
	"bytes"
	"encoding/binary"
	"math"
	"math/rand"
	"os"
	"os/exec"
	"testing"
)

func plan2Seed(t *testing.T, count int, capacity uint32) (ChannelPlan2, []byte) {
	t.Helper()
	lanes := make([]WindowChannel, count)
	for i := range lanes {
		lanes[i] = WindowChannel{uint32(i + 1), capacity, WindowDirection(1 + i%2)}
	}
	p, err := NewChannelPlan2(admissionKey(math.MaxUint64, 0x33), lanes)
	if err != nil {
		t.Fatal(err)
	}
	b, err := p.Encode()
	if err != nil {
		t.Fatal(err)
	}
	return p, b
}

func TestChannelPlan2PolicyAndOwnership(t *testing.T) {
	budget := ChannelBudget{MaxWindowAggregate, MaxChannelWindow, MaxWindowChannels}
	for count := 1; count <= MaxWindowChannels; count++ {
		p, b := plan2Seed(t, count, 1)
		decoded, err := DecodeChannelPlan2(b)
		if err != nil || decoded != p {
			t.Fatal("round trip", count, err)
		}
		b[8] ^= 1
		if decoded != p {
			t.Fatal("borrowed input")
		}
		client, err := p.LocalChannels(p.key, budget, false)
		if err != nil {
			t.Fatal(err)
		}
		server, err := p.LocalChannels(p.key, budget, true)
		if err != nil {
			t.Fatal(err)
		}
		for i := range client {
			if client[i].ID != server[i].ID || client[i].Capacity != server[i].Capacity || client[i].Direction == server[i].Direction {
				t.Fatal("noncomplementary lanes")
			}
		}
		client[0].Capacity++
		if decoded != p {
			t.Fatal("mutable snapshot changed plan")
		}
		for field := 0; field < 4; field++ {
			wrong := p.key
			switch field {
			case 0:
				wrong.Binding.Session[0] ^= 1
			case 1:
				wrong.Binding.Incarnation[0] ^= 1
			case 2:
				wrong.Target[0] ^= 1
			case 3:
				wrong.Request--
			}
			out, err := p.LocalChannels(wrong, budget, false)
			if out != nil || err != ErrWindow {
				t.Fatal("association bypass", field)
			}
		}
		if count > 1 {
			_, err := p.LocalChannels(p.key, ChannelBudget{uint64(count - 1), 1, uint16(count - 1)}, false)
			if err != ErrWindow {
				t.Fatal("count cap bypass")
			}
		}
	}
	p, _ := plan2Seed(t, 2, 8)
	for _, budget := range []ChannelBudget{{}, {8, 8, 2}, {16, 7, 3}, {16, 16, 1}} {
		_, err := p.LocalChannels(p.key, budget, false)
		if err != ErrWindow {
			t.Fatal("budget bypass", budget)
		}
	}
	lanes := []WindowChannel{{1, 1, WindowSend}}
	p, err := NewChannelPlan2(admissionKey(1, 0x33), lanes)
	if err != nil {
		t.Fatal(err)
	}
	lanes[0].Capacity++
	if p.lanes[0].Capacity != 1 {
		t.Fatal("constructor borrowed metadata")
	}
	_, err = (ChannelPlan2{}).Encode()
	if err != ErrWindow {
		t.Fatal("zero plan valid")
	}
}

func plan2Corpus(t *testing.T) [][]byte {
	t.Helper()
	var corpus [][]byte
	for _, count := range []int{1, 2, 16, 17, 64} {
		_, b := plan2Seed(t, count, 1)
		corpus = append(corpus, b)
		for n := 0; n < len(b); n++ {
			corpus = append(corpus, append([]byte{}, b[:n]...))
		}
		corpus = append(corpus, append(append([]byte{}, b...), 0))
		for i := range b {
			for bit := byte(1); bit != 0; bit <<= 1 {
				v := append([]byte{}, b...)
				v[i] ^= bit
				corpus = append(corpus, v)
			}
		}
	}
	_, b := plan2Seed(t, 16, MaxChannelWindow)
	corpus = append(corpus, b)
	_, b = plan2Seed(t, 17, 1)
	for i := 0; i < 17; i++ {
		binary.BigEndian.PutUint32(b[64+i*12+4:], MaxChannelWindow)
	}
	corpus = append(corpus, b)
	_, b = plan2Seed(t, 2, 1)
	binary.BigEndian.PutUint32(b[76:], 1)
	corpus = append(corpus, b) // duplicate ID
	_, b = plan2Seed(t, 2, 1)
	binary.BigEndian.PutUint32(b[64:], math.MaxUint32)
	corpus = append(corpus, b) // unordered
	_, b = plan2Seed(t, 1, 1)
	binary.BigEndian.PutUint32(b[64:], math.MaxUint32)
	corpus = append(corpus, b) // maximum ID
	rng := rand.New(rand.NewSource(219))
	for i := 0; i < 500; i++ {
		b := make([]byte, rng.Intn(MaxPlanSize2+2))
		rng.Read(b)
		corpus = append(corpus, b)
	}
	return corpus
}

func TestChannelPlan2MalformedAndInterop(t *testing.T) {
	corpus := plan2Corpus(t)
	var input, expected bytes.Buffer
	for _, b := range corpus {
		binary.Write(&input, binary.BigEndian, uint16(len(b)))
		input.Write(b)
		p, err := DecodeChannelPlan2(b)
		if err != nil {
			if p != (ChannelPlan2{}) {
				t.Fatal("error returned partial metadata")
			}
			expected.WriteByte(0)
			continue
		}
		raw, err := p.Encode()
		if err != nil || !bytes.Equal(raw, b) {
			t.Fatal("noncanonical round trip", err)
		}
		expected.WriteByte(1)
		expected.Write(raw)
	}
	peer := os.Getenv("STING_VMPLAN2_TEST_PEER")
	if peer == "" {
		t.Log("C differential peer not configured; Go corpus checked")
		return
	}
	cmd := exec.Command(peer)
	cmd.Stdin = &input
	var diagnostics bytes.Buffer
	cmd.Stderr = &diagnostics
	out, err := cmd.Output()
	if err != nil {
		t.Fatalf("C peer: %v %s", err, &diagnostics)
	}
	if !bytes.Equal(out, expected.Bytes()) {
		t.Fatal("Go/C proposal validation disagreement")
	}
	t.Logf("Go/C agree on %d proposal records", len(corpus))
}

func TestChannelPlan2StrictSchema(t *testing.T) {
	_, good := plan2Seed(t, 2, 1)
	var bad [][]byte
	for _, version := range []byte{0, 1, 3, 255} {
		b := bytes.Clone(good)
		b[0] = version
		bad = append(bad, b)
	}
	for _, offset := range []int{1, 2, 3, 4, 5, 73, 74, 75, 85, 86, 87} {
		b := bytes.Clone(good)
		b[offset] = 1
		bad = append(bad, b)
	}
	for _, span := range [][2]int{{6, 8}, {8, 24}, {24, 40}, {40, 56}, {56, 64}, {64, 68}, {68, 72}, {76, 80}, {80, 84}} {
		b := bytes.Clone(good)
		clear(b[span[0]:span[1]])
		bad = append(bad, b)
	}
	for _, dir := range []byte{0, 3, 255} {
		b := bytes.Clone(good)
		b[72] = dir
		bad = append(bad, b)
	}
	for _, count := range []uint16{1, 3, 65, 65535} {
		b := bytes.Clone(good)
		binary.BigEndian.PutUint16(b[6:8], count)
		bad = append(bad, b)
	}
	for _, capacity := range []uint32{MaxChannelWindow + 1, math.MaxUint32} {
		b := bytes.Clone(good)
		binary.BigEndian.PutUint32(b[68:72], capacity)
		bad = append(bad, b)
	}
	for _, id := range []uint32{1, math.MaxUint32} {
		b := bytes.Clone(good)
		if id == 1 {
			binary.BigEndian.PutUint32(b[76:80], id)
		} else {
			binary.BigEndian.PutUint32(b[64:68], id)
		}
		bad = append(bad, b)
	}
	_, large := plan2Seed(t, 17, 1)
	for i := 0; i < 17; i++ {
		binary.BigEndian.PutUint32(large[68+i*12:], MaxChannelWindow)
	}
	bad = append(bad, large)
	for n := 0; n < len(good); n++ {
		bad = append(bad, good[:n])
	}
	bad = append(bad, append(bytes.Clone(good), 0))
	for i, b := range bad {
		p, err := DecodeChannelPlan2(b)
		if err != ErrWindow || p != (ChannelPlan2{}) {
			t.Fatalf("accepted malformed case %d", i)
		}
	}
	// Canonical layout is asserted independently of the encoder/decoder pair.
	p, _ := plan2Seed(t, 2, 1)
	if len(good) != 88 || good[0] != 2 || good[7] != 2 || !bytes.Equal(good[8:24], bytes.Repeat([]byte{0x11}, 16)) ||
		!bytes.Equal(good[24:40], bytes.Repeat([]byte{0x22}, 16)) || !bytes.Equal(good[40:56], bytes.Repeat([]byte{0x33}, 16)) ||
		binary.BigEndian.Uint64(good[56:64]) != math.MaxUint64 || good[67] != 1 || good[71] != 1 || good[72] != 1 || good[79] != 2 || good[83] != 1 || good[84] != 2 {
		t.Fatal("wire layout changed")
	}
	for _, lanes := range [][]WindowChannel{nil, {{0, 1, WindowSend}}, {{1, 0, WindowSend}}, {{1, MaxChannelWindow + 1, WindowSend}}, {{1, 1, 0}}, {{2, 1, WindowSend}, {1, 1, WindowReceive}}, {{1, 1, WindowSend}, {1, 1, WindowReceive}}, make([]WindowChannel, 65)} {
		_, err := NewChannelPlan2(p.key, lanes)
		if err != ErrWindow {
			t.Fatal("invalid constructor input accepted")
		}
	}
}

func FuzzChannelPlan2(f *testing.F) {
	f.Add([]byte{})
	b := make([]byte, 76)
	b[0] = 2
	b[7] = 1
	b[8] = 1
	b[24] = 1
	b[40] = 1
	b[63] = 1
	b[67] = 1
	b[71] = 1
	b[72] = 1
	f.Add(b)
	f.Fuzz(func(t *testing.T, b []byte) {
		p, err := DecodeChannelPlan2(b)
		if err != nil {
			if p != (ChannelPlan2{}) {
				t.Fatal("partial failure output")
			}
			return
		}
		raw, err := p.Encode()
		if err != nil || !bytes.Equal(raw, b) {
			t.Fatal("noncanonical plan")
		}
	})
}
