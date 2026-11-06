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

func planNumber(t *testing.T, text string, bits int) uint64 {
	t.Helper()
	n, err := strconv.ParseUint(text, 10, bits)
	if err != nil {
		t.Fatal(err)
	}
	return n
}

func planTrace(t *testing.T, fields []string) string {
	t.Helper()
	var binding Binding
	var target [16]byte
	for i := range target {
		binding.Session[i], binding.Incarnation[i], target[i] = 0x11, 0x22, 0x33
	}
	switch fields[1] {
	case "session", "nil":
		binding.Session = [16]byte{}
	case "incarnation":
		binding.Incarnation = [16]byte{}
	case "target":
		target = [16]byte{}
	case "ok":
	default:
		t.Fatal("invalid key mode")
	}
	request := planNumber(t, fields[2], 64)
	aggregate := planNumber(t, fields[3], 64)
	var plan []WindowChannel
	if strings.HasPrefix(fields[4], "@") {
		text, capacityText, hasCapacity := strings.Cut(fields[4][1:], "/")
		count, capacity := planNumber(t, text, 8), uint64(1)
		if hasCapacity {
			capacity = planNumber(t, capacityText, 32)
		}
		for i := uint64(0); i < count; i++ {
			plan = append(plan, WindowChannel{uint32(i + 1), uint32(capacity), WindowDirection(i%2 + 1)})
		}
	} else if fields[4] != "-" {
		for _, entry := range strings.Split(fields[4], ",") {
			parts := strings.Split(entry, "/")
			if len(parts) != 3 {
				t.Fatal("invalid plan entry")
			}
			plan = append(plan, WindowChannel{uint32(planNumber(t, parts[0], 32)), uint32(planNumber(t, parts[2], 32)), WindowDirection(planNumber(t, parts[1], 8))})
		}
	}
	w, err := NewChannelWindows(binding, target, request, aggregate, plan)
	var out strings.Builder
	bit := func(ok bool) {
		if ok {
			out.WriteByte('1')
		} else {
			out.WriteByte('0')
		}
	}
	bit(err == nil)
	for _, action := range strings.Split(fields[5], ",") {
		switch action {
		case "s":
			bit(w.LocallyEnded())
			continue
		case "v":
			bit(w.ChannelsSettled())
			continue
		case "x":
			w.Abort()
			bit(true)
			continue
		case "o":
			for i := range plan {
				plan[i] = WindowChannel{}
			}
			bit(true)
			continue
		}
		parts := strings.Split(action, ":")
		if len(parts) < 3 || len(parts) > 4 {
			t.Fatal("invalid plan action")
		}
		b, targetKey, req := binding, target, request
		if len(parts) == 4 {
			switch parts[3] {
			case "b", "n":
				b.Session[0] ^= 1
			case "i":
				b.Incarnation[0] ^= 1
			case "t":
				targetKey[0] ^= 1
			case "q":
				req ^= 1
			default:
				t.Fatal("invalid action key")
			}
		}
		kinds := map[string]WindowAction{"p": WindowPrepareCredit, "c": WindowCommitCredit, "a": WindowAcceptData, "r": WindowReleaseData,
			"e": WindowReceiveEnd, "g": WindowGrantCredit, "d": WindowPrepareData, "f": WindowPrepareEnd, "w": WindowCommitWrite,
			"h": WindowPrepareDrained, "j": WindowCommitDrained, "k": WindowAcceptDrained}
		bit(w.Step(b, targetKey, req, uint32(planNumber(t, parts[0], 32)), kinds[parts[1]], uint32(planNumber(t, parts[2], 32))) == nil)
	}
	return out.String()
}

func TestWindowPlans(t *testing.T) {
	data, err := os.ReadFile("../../../../spec/vectors/vm-windows.tsv")
	if err != nil {
		t.Fatal(err)
	}
	var input, expected bytes.Buffer
	count := 0
	for _, line := range strings.Split(string(data), "\n") {
		if line == "" || line[0] == '#' {
			continue
		}
		fields := strings.Split(line, "\t")
		if len(fields) != 7 {
			t.Fatal("invalid plan vector")
		}
		t.Run(fields[0], func(t *testing.T) {
			got := planTrace(t, fields)
			if got != fields[6] {
				t.Fatalf("got %s want %s", got, fields[6])
			}
		})
		input.WriteString(line + "\n")
		expected.WriteString(fields[6] + "\n")
		count++
	}
	if count < 58 {
		t.Fatal("missing plan vectors")
	}
	rng := rand.New(rand.NewSource(197))
	commands := []string{"1:p:4", "1:c:0", "1:a:4", "1:r:4", "1:e:0", "2:g:4", "2:d:4", "2:w:0", "2:f:0", "s", "x", "1:e:0:b", "2:p:1", "3:e:0", "1:e:1", "1:h:0", "1:j:0", "2:k:0", "v"}
	for i := 0; i < 1000; i++ {
		fields := []string{"random", "ok", "1", strconv.Itoa(rng.Intn(12)), "1/1/4,2/2/4", "", ""}
		var actions []string
		for j := 0; j < 30; j++ {
			actions = append(actions, commands[rng.Intn(len(commands))])
		}
		fields[5] = strings.Join(actions, ",")
		fields[6] = planTrace(t, fields)
		input.WriteString(strings.Join(fields, "\t") + "\n")
		expected.WriteString(fields[6] + "\n")
	}
	peer := os.Getenv("STING_VMWINDOWS_TEST_PEER")
	if peer == "" {
		t.Log("C plan differential requires test-platform-vmwindows")
		return
	}
	cmd := exec.Command(peer, "--peer")
	cmd.Stdin = &input
	got, err := cmd.CombinedOutput()
	if err != nil || !bytes.Equal(got, expected.Bytes()) {
		t.Fatalf("C plan differential: %v\n%s", err, got)
	}
}

func TestWindowPlanAllLanes(t *testing.T) {
	for count := 1; count <= MaxWindowChannels; count++ {
		var binding Binding
		binding.Session[0], binding.Incarnation[0] = 1, 2
		target := [16]byte{3}
		channels := make([]WindowChannel, count)
		for i := range channels {
			channels[i] = WindowChannel{uint32(i + 1), 65536, WindowDirection(i%2 + 1)}
		}
		w, err := NewChannelWindows(binding, target, 1, uint64(count)*65536, channels)
		if err != nil || w.bytes != uint64(count)*65536 || w.count != count {
			t.Fatal("valid aggregate rejected", err)
		}
		for i := range channels {
			id := uint32(i + 1)
			var actions []WindowAction
			if i%2 == 0 {
				actions = []WindowAction{WindowPrepareCredit, WindowCommitCredit, WindowAcceptData, WindowReceiveEnd, WindowReleaseData}
			} else {
				actions = []WindowAction{WindowGrantCredit, WindowPrepareData, WindowCommitWrite, WindowPrepareEnd, WindowCommitWrite}
			}
			for j, action := range actions {
				if w.LocallyEnded() {
					t.Fatal("plan ended before every lane settled")
				}
				n := uint32(0)
				if action == WindowPrepareCredit || action == WindowAcceptData || action == WindowReleaseData || action == WindowGrantCredit || action == WindowPrepareData {
					n = 65536
				}
				if w.Step(binding, target, 1, id, action, n) != nil {
					t.Fatal("valid lane action rejected", i, j)
				}
			}
		}
		if !w.LocallyEnded() || w.ChannelsSettled() {
			t.Fatal("finished plan not locally ended")
		}
		for i := range channels {
			actions := []WindowAction{WindowAcceptDrained}
			if i%2 == 0 {
				actions = []WindowAction{WindowPrepareDrained, WindowCommitDrained}
			}
			for _, action := range actions {
				if w.ChannelsSettled() || w.Step(binding, target, 1, uint32(i+1), action, 0) != nil {
					t.Fatal("acknowledgement sequencing/all-lane ownership failed")
				}
			}
		}
		if !w.ChannelsSettled() {
			t.Fatal("all acknowledgements did not settle plan")
		}
		w.Abort()
		if w.LocallyEnded() || w.ChannelsSettled() || w.Step(binding, target, 1, 1, WindowReceiveEnd, 0) == nil {
			t.Fatal("aborted plan revived")
		}
	}
}

func FuzzWindowPlan(f *testing.F) {
	f.Add(uint8(2), uint32(65536), []byte{1, 1, 0, 1, 1, 2, 0, 0, 1, 3, 0, 1})
	f.Add(uint8(1), uint32(1), []byte{1, 5, 0, 0, 1, 10, 0, 0, 1, 11, 0, 0})
	f.Fuzz(func(t *testing.T, count uint8, capacity uint32, program []byte) {
		count %= MaxWindowChannels + 2
		capacity %= MaxChannelWindow + 1
		var binding Binding
		binding.Session[0], binding.Incarnation[0] = 1, 2
		target := [16]byte{3}
		channels := make([]WindowChannel, count)
		for i := range channels {
			channels[i] = WindowChannel{uint32(i + 1), capacity, WindowDirection(i%2 + 1)}
		}
		total := uint64(count) * uint64(capacity)
		w, err := NewChannelWindows(binding, target, 1, total, channels)
		if count == 0 || count > MaxWindowChannels || capacity == 0 || total > MaxWindowAggregate {
			if err == nil || w != nil {
				t.Fatal("invalid plan admitted")
			}
			return
		}
		if err != nil || w == nil {
			t.Fatal("valid plan rejected")
		}
		if len(program) > 1024 {
			program = program[:1024]
		}
		for i := 0; i+3 < len(program); i += 4 {
			failed := w.failed
			id, action := uint32(program[i]), WindowAction(program[i+1])
			n := uint32(program[i+2])<<8 | uint32(program[i+3])
			err := w.Step(binding, target, 1, id, action, n)
			if err != nil && !w.failed || failed && err == nil || w.failed && (w.LocallyEnded() || w.ChannelsSettled()) {
				t.Fatal("plan terminal state revived")
			}
			if w.bytes != total || w.count != int(count) || w.binding != binding || w.target != target || w.request != 1 {
				t.Fatal("immutable plan metadata changed")
			}
			for j := 0; j < w.count; j++ {
				slot := &w.slots[j]
				if slot.receive != nil {
					r := slot.receive
					if uint64(r.credit)+uint64(r.pending)+uint64(r.buffered) > uint64(capacity) || w.failed && !r.failed {
						t.Fatal("receive capacity/fencing failed")
					}
				} else {
					s := slot.send
					if uint64(s.credit)+uint64(s.pending) > uint64(capacity) || w.failed && !s.failed {
						t.Fatal("send capacity/fencing failed")
					}
				}
			}
		}
	})
}
