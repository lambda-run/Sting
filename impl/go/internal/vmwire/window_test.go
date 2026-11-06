package vmwire

import (
	"bytes"
	"math/rand"
	"os"
	"os/exec"
	"strconv"
	"strings"
	"testing"
)

func windowTrace(t *testing.T, limit uint32, actions string) string {
	t.Helper()
	w, err := NewReceiveWindow(limit)
	var out strings.Builder
	bit := func(ok bool) {
		if ok {
			out.WriteByte('1')
		} else {
			out.WriteByte('0')
		}
	}
	bit(err == nil)
	for _, action := range strings.Split(actions, ",") {
		var n uint64
		if len(action) > 1 {
			n, err = strconv.ParseUint(action[1:], 10, 32)
			if err != nil {
				t.Fatal(err)
			}
		}
		switch action[0] {
		case 'p':
			bit(w.Prepare(uint32(n)) == nil)
		case 'c':
			bit(w.Commit() == nil)
		case 'a':
			bit(w.Accept(uint32(n)) == nil)
		case 'r':
			bit(w.Release(uint32(n)) == nil)
		case 'e':
			bit(w.End() == nil)
		case 'k':
			bit(w.PrepareDrained() == nil)
		case 'j':
			bit(w.CommitDrained() == nil)
		case 'v':
			bit(w.DrainedWritten())
		case 'x':
			w.Abort()
			bit(true)
		case 's':
			bit(w.Settled())
		default:
			t.Fatal("unknown window action")
		}
	}
	return out.String()
}

func TestWindowVectors(t *testing.T) {
	testWindowFile(t, "vm-window.tsv", 50, false, windowTrace)
}

func TestWindowSendVectors(t *testing.T) {
	testWindowFile(t, "vm-send-window.tsv", 47, true, sendWindowTrace)
}

func testWindowFile(t *testing.T, file string, minimum int, sender bool, trace func(*testing.T, uint32, string) string) {
	t.Helper()
	data, err := os.ReadFile("../../../../spec/vectors/" + file)
	if err != nil {
		t.Fatal(err)
	}
	var input, expected bytes.Buffer
	count := 0
	for _, line := range strings.Split(string(data), "\n") {
		if line == "" || strings.HasPrefix(line, "#") {
			continue
		}
		fields := strings.Split(line, "\t")
		if len(fields) != 4 {
			t.Fatal("invalid vector", line)
		}
		limit, err := strconv.ParseUint(fields[1], 10, 32)
		if err != nil {
			t.Fatal(err)
		}
		t.Run(fields[0], func(t *testing.T) {
			got := trace(t, uint32(limit), fields[2])
			if got != fields[3] {
				t.Fatalf("got %s want %s", got, fields[3])
			}
		})
		input.WriteString(fields[1] + "\t" + fields[2] + "\n")
		expected.WriteString(fields[3] + "\n")
		count++
	}
	if count < minimum {
		t.Fatal("missing window vectors")
	}
	// Cross-language adversarial traces supplement independently expected vectors.
	rng := rand.New(rand.NewSource(119))
	for i := 0; i < 1000; i++ {
		limit := uint32(rng.Intn(MaxData) + 1)
		var actions strings.Builder
		kinds := "ppaaarrrecsxkjv"
		prefix, suffix := "p", ",c"
		if sender {
			prefix, suffix, kinds = "g", "", "ggpppecsxkv"
		}
		actions.WriteString(prefix + strconv.FormatUint(uint64(limit), 10) + suffix)
		for step := 0; step < 30; step++ {
			kind := kinds[rng.Intn(len(kinds))]
			actions.WriteByte(',')
			actions.WriteByte(kind)
			if kind == 'p' || kind == 'a' || kind == 'r' || kind == 'g' {
				n := []uint32{0, 1, limit, limit + 1, MaxData, MaxData + 1, ^uint32(0)}[rng.Intn(7)]
				actions.WriteString(strconv.FormatUint(uint64(n), 10))
			}
		}
		text := actions.String()
		input.WriteString(strconv.FormatUint(uint64(limit), 10) + "\t" + text + "\n")
		expected.WriteString(trace(t, limit, text) + "\n")
	}
	peer := os.Getenv("STING_VMWINDOW_TEST_PEER")
	if peer == "" {
		t.Log("C differential requires test-platform-vmwindow")
		return
	}
	arg := "--peer"
	if sender {
		arg = "--send-peer"
	}
	cmd := exec.Command(peer, arg)
	cmd.Stdin = &input
	got, err := cmd.CombinedOutput()
	if err != nil || !bytes.Equal(got, expected.Bytes()) {
		t.Fatalf("C window differential: %v\n%s", err, got)
	}
}

func sendWindowTrace(t *testing.T, limit uint32, actions string) string {
	t.Helper()
	w, err := NewSendWindow(limit)
	var out strings.Builder
	bit := func(ok bool) {
		if ok {
			out.WriteByte('1')
		} else {
			out.WriteByte('0')
		}
	}
	bit(err == nil)
	for _, action := range strings.Split(actions, ",") {
		var n uint64
		if len(action) > 1 {
			n, err = strconv.ParseUint(action[1:], 10, 32)
			if err != nil {
				t.Fatal(err)
			}
		}
		switch action[0] {
		case 'g':
			bit(w.Grant(uint32(n)) == nil)
		case 'p':
			bit(w.Prepare(uint32(n)) == nil)
		case 'c':
			bit(w.Commit() == nil)
		case 'e':
			bit(w.PrepareEnd() == nil)
		case 'k':
			bit(w.AcceptDrained() == nil)
		case 'v':
			bit(w.PeerDrained())
		case 'x':
			w.Abort()
			bit(true)
		case 's':
			bit(w.EndWritten())
		default:
			t.Fatal("unknown send window action")
		}
	}
	return out.String()
}

func TestWindowInvariants(t *testing.T) {
	// Exercise long valid streams independently from the fixed trace expectations.
	rng := rand.New(rand.NewSource(71))
	for round := 0; round < 100; round++ {
		limit := uint32(rng.Intn(MaxChannelWindow) + 1)
		w, _ := NewReceiveWindow(limit)
		var published, accepted, delivered uint64
		for step := 0; step < 1000; step++ {
			if w.pending != 0 {
				published += uint64(w.pending)
				if w.Commit() != nil {
					t.Fatal("valid commit rejected")
				}
			} else {
				switch rng.Intn(3) {
				case 0:
					room := w.limit - w.credit - w.buffered
					if room > 0 && w.Prepare(room) != nil {
						t.Fatal("valid grant rejected")
					}
				case 1:
					n := min(w.credit, uint32(MaxData))
					if n > 0 {
						if w.Accept(n) != nil {
							t.Fatal("valid data rejected")
						}
						accepted += uint64(n)
					}
				case 2:
					n := w.buffered
					if n > 0 {
						if w.Release(n) != nil {
							t.Fatal("valid release rejected")
						}
						delivered += uint64(n)
					}
				}
			}
			if uint64(w.credit)+uint64(w.buffered)+uint64(w.pending) > uint64(limit) ||
				published-accepted != uint64(w.credit) || accepted-delivered != uint64(w.buffered) {
				t.Fatal("window conservation failed")
			}
		}
		if w.End() != nil {
			t.Fatal("EOF rejected")
		}
		if w.pending > 0 {
			if w.Commit() != nil || w.credit != 0 {
				t.Fatal("crossing EOF published credit")
			}
		}
		if w.buffered > 0 {
			if w.Release(w.buffered) != nil {
				t.Fatal("EOF drain rejected")
			}
		}
		if !w.Settled() {
			t.Fatal("drained window not settled")
		}
		w.Abort()
		if w.Settled() || w.Commit() == nil || w.End() == nil {
			t.Fatal("abort revived")
		}
	}
}

func TestWindowDefault(t *testing.T) {
	var missingReceive *ReceiveWindow
	var missingSend *SendWindow
	if missingReceive.PrepareDrained() == nil || missingReceive.CommitDrained() == nil || missingReceive.DrainedWritten() ||
		missingSend.AcceptDrained() == nil || missingSend.PeerDrained() {
		t.Fatal("missing window acknowledged")
	}
	var w ReceiveWindow
	if w.Settled() || w.Prepare(1) == nil || w.Commit() == nil || w.Accept(1) == nil || w.Release(1) == nil || w.End() == nil {
		t.Fatal("default window accepted")
	}
	var s SendWindow
	if s.EndWritten() || s.Grant(1) == nil || s.Prepare(1) == nil || s.Commit() == nil || s.PrepareEnd() == nil {
		t.Fatal("default send window accepted")
	}
	if w.PrepareDrained() == nil || w.CommitDrained() == nil || w.DrainedWritten() || s.AcceptDrained() == nil || s.PeerDrained() {
		t.Fatal("default window acknowledged")
	}
}

func TestWindowSendInvariants(t *testing.T) {
	rng := rand.New(rand.NewSource(83))
	for round := 0; round < 100; round++ {
		limit := uint32(rng.Intn(MaxChannelWindow) + 1)
		w, _ := NewSendWindow(limit)
		var granted, written uint64
		for step := 0; step < 1000; step++ {
			switch rng.Intn(3) {
			case 0:
				n := limit - w.credit - w.pending
				if n > 0 {
					if w.Grant(n) != nil {
						t.Fatal("valid credit rejected")
					}
					granted += uint64(n)
				}
			case 1:
				n := min(w.credit, uint32(MaxData))
				if n > 0 && w.pending == 0 && w.Prepare(n) != nil {
					t.Fatal("valid data reservation rejected")
				}
			case 2:
				if w.pending > 0 {
					written += uint64(w.pending)
					if w.Commit() != nil {
						t.Fatal("valid write commit rejected")
					}
				}
			}
			if uint64(w.credit)+uint64(w.pending) > uint64(limit) || granted-written != uint64(w.credit)+uint64(w.pending) {
				t.Fatal("sender credit conservation failed")
			}
		}
		if w.pending > 0 {
			if w.Commit() != nil {
				t.Fatal("final data commit failed")
			}
		}
		if w.PrepareEnd() != nil || w.EndWritten() || w.Commit() != nil || !w.EndWritten() {
			t.Fatal("EOF committed without full write")
		}
		w.Abort()
		if w.EndWritten() || w.Grant(1) == nil || w.Commit() == nil {
			t.Fatal("aborted sender revived")
		}
	}
}

func FuzzWindowSend(f *testing.F) {
	f.Add(uint32(65536), []byte{0, 10, 1, 5, 2, 0, 3, 0, 2, 0})
	f.Fuzz(func(t *testing.T, limit uint32, program []byte) {
		w, _ := NewSendWindow(limit)
		if w == nil {
			return
		}
		if len(program) > 1024 {
			program = program[:1024]
		}
		for i := 0; i+1 < len(program); i += 2 {
			before := *w
			n := uint32(program[i+1]) * 1024
			var err error
			switch program[i] % 6 {
			case 0:
				err = w.Grant(n)
			case 1:
				err = w.Prepare(n)
			case 2:
				err = w.Commit()
			case 3:
				err = w.PrepareEnd()
			case 4:
				w.Abort()
			case 5:
				err = w.AcceptDrained()
			}
			if uint64(w.credit)+uint64(w.pending) > uint64(limit) || w.ending && w.pending != 0 || w.ended && (w.pending != 0 || w.ending) || w.drained && !w.ended {
				t.Fatal("sender capacity or EOF invariant failed")
			}
			if err != nil {
				before.failed = true
				if *w != before {
					t.Fatal("failed operation changed sender accounting")
				}
			}
			if before.failed && !w.failed || w.failed && w.EndWritten() || before.ended && !w.ended {
				t.Fatal("sender terminal state revived")
			}
		}
	})
}

func FuzzWindow(f *testing.F) {
	f.Add(uint32(65536), []byte{0, 10, 1, 0, 2, 5, 3, 2, 4, 0})
	f.Add(uint32(1), []byte{0, 1, 1, 0, 4, 0, 1, 0})
	f.Fuzz(func(t *testing.T, limit uint32, program []byte) {
		w, _ := NewReceiveWindow(limit)
		if w == nil {
			return
		}
		if len(program) > 1024 {
			program = program[:1024]
		}
		for i := 0; i+1 < len(program); i += 2 {
			before := *w
			n := uint32(program[i+1]) * 1024
			var err error
			switch program[i] % 8 {
			case 0:
				err = w.Prepare(n)
			case 1:
				err = w.Commit()
			case 2:
				err = w.Accept(n)
			case 3:
				err = w.Release(n)
			case 4:
				err = w.End()
			case 5:
				w.Abort()
			case 6:
				err = w.PrepareDrained()
			case 7:
				err = w.CommitDrained()
			}
			if uint64(w.credit)+uint64(w.buffered)+uint64(w.pending) > uint64(w.limit) {
				t.Fatal("capacity exceeded")
			}
			if err != nil {
				before.failed = true
				if *w != before {
					t.Fatal("failed operation changed accounting")
				}
			}
			if before.failed && !w.failed || w.failed && w.Settled() || w.ended && w.credit != 0 {
				t.Fatal("terminal or EOF state revived")
			}
			if (w.drained || w.draining) && (!w.ended || w.pending != 0 || w.buffered != 0) || w.drained && w.draining {
				t.Fatal("receive acknowledgement bypassed settlement")
			}
		}
	})
}
