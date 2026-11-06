package vmwire

import (
	"bytes"
	"context"
	"encoding/binary"
	"fmt"
	"math"
	"math/rand"
	"os"
	"os/exec"
	"testing"
	"time"
)

func admissionKey(request uint64, target byte) ChannelKey {
	b, _, _, _, _ := hello2Seed()
	k := ChannelKey{Binding: b, Request: request}
	for i := range k.Target {
		k.Target[i] = target
	}
	return k
}

func admissionUsage(t *testing.T, a *ChannelAdmission, want AdmissionUsage) {
	t.Helper()
	got, err := a.Usage()
	if err != nil || got != want {
		t.Fatalf("admission usage: %+v %v want %+v", got, err, want)
	}
}

func admissionSettle(t *testing.T, a *ChannelAdmission, key ChannelKey, id uint32, send bool) {
	t.Helper()
	actions := []WindowAction{WindowReceiveEnd, WindowPrepareDrained, WindowCommitDrained}
	if send {
		actions = []WindowAction{WindowPrepareEnd, WindowCommitWrite, WindowAcceptDrained}
	}
	for _, action := range actions {
		if a.Step(key, id, action, 0) != nil {
			t.Fatal("admitted settlement failed", action)
		}
	}
	if !a.LocallyEnded(key) || !a.ChannelsSettled(key) {
		t.Fatal("admitted settlement missing")
	}
}

func TestChannelAdmissionSharedBudgetAndLifetime(t *testing.T) {
	b := admissionKey(1, 0x33).Binding
	a, err := NewChannelAdmission(b, ChannelBudget{8, 4, 3})
	if err != nil {
		t.Fatal(err)
	}
	k1, k2, k3 := admissionKey(1, 0x33), admissionKey(2, 0x44), admissionKey(3, 0x33)
	channels := []WindowChannel{{1, 4, WindowReceive}}
	if a.Reserve(k1, channels) != nil {
		t.Fatal("first plan")
	}
	channels[0] = WindowChannel{2, 4, WindowSend}
	if a.Reserve(k2, channels) != nil {
		t.Fatal("second plan")
	}
	channels[0] = WindowChannel{99, 99, 99} // no borrowed input retained
	full := AdmissionUsage{CapacityBytes: 8, Channels: 2, Requests: 2, LastRequest: 2}
	if a.Reserve(k3, []WindowChannel{{3, 1, WindowReceive}}) != ErrWindow {
		t.Fatal("per-plan budget duplicated across requests")
	}
	admissionUsage(t, a, full)
	admissionSettle(t, a, k1, 1, false)
	admissionSettle(t, a, k2, 2, true)
	if a.Reserve(k3, []WindowChannel{{3, 1, WindowReceive}}) != ErrWindow {
		t.Fatal("settlement released capacity without resource proof")
	}
	admissionUsage(t, a, full)
	wrong := k1
	wrong.Target[0] ^= 1
	if a.Step(wrong, 1, WindowReceiveEnd, 0) != ErrWindow || a.ChannelsSettled(k2) || a.LocallyEnded(k1) {
		t.Fatal("misassociation did not fence all requests")
	}
	full.Failed = true
	admissionUsage(t, a, full)
	if a.Reserve(k3, []WindowChannel{{3, 1, WindowReceive}}) != ErrWindow {
		t.Fatal("aborted admission revived")
	}
}

func TestChannelAdmissionAtomicAndCopies(t *testing.T) {
	b := admissionKey(1, 0x33).Binding
	a, err := NewChannelAdmission(b, ChannelBudget{8, 4, 3})
	if err != nil {
		t.Fatal(err)
	}
	key := admissionKey(1, 0x33)
	for _, channels := range [][]WindowChannel{nil, {{1, 2, WindowSend}, {2, 2, 99}}, {{1, 2, WindowSend}, {1, 2, WindowReceive}}, {{1, 5, WindowSend}}, {{0, 1, WindowSend}}, {{1, 0, WindowSend}}, {{1, 4, WindowSend}, {2, 4, WindowReceive}, {3, 1, WindowReceive}}} {
		if a.Reserve(key, channels) != ErrWindow {
			t.Fatal("invalid plan accepted")
		}
		admissionUsage(t, a, AdmissionUsage{})
	}
	for _, change := range []string{"binding", "incarnation", "target", "request"} {
		wrong := key
		if change == "binding" {
			wrong.Binding.Session[0] ^= 1
		}
		if change == "incarnation" {
			wrong.Binding.Incarnation[0] ^= 1
		}
		if change == "target" {
			wrong.Target = [16]byte{}
		}
		if change == "request" {
			wrong.Request = 0
		}
		if a.Reserve(wrong, []WindowChannel{{1, 1, WindowSend}}) != ErrWindow {
			t.Fatal("invalid reservation key", change)
		}
		admissionUsage(t, a, AdmissionUsage{})
	}
	if a.Reserve(key, []WindowChannel{{1, 2, WindowSend}}) != nil {
		t.Fatal("refusal burned IDs/counters")
	}
	reserved := AdmissionUsage{CapacityBytes: 2, Channels: 1, Requests: 1, LastRequest: 1}
	for _, wrong := range []ChannelKey{key, admissionKey(0, 0x33), admissionKey(1, 0x44)} {
		if a.Reserve(wrong, []WindowChannel{{2, 1, WindowSend}}) != ErrWindow {
			t.Fatal("nonincreasing accepted request")
		}
		admissionUsage(t, a, reserved)
	}
	if a.Reserve(admissionKey(2, 0x44), []WindowChannel{{1, 2, WindowReceive}}) != ErrWindow {
		t.Fatal("channel ID reused across request/target/direction")
	}
	copy := *a
	copy.Abort()
	if copy.Reserve(admissionKey(2, 0x44), []WindowChannel{{2, 1, WindowReceive}}) != ErrWindow || copy.Step(key, 1, WindowPrepareEnd, 0) != ErrWindow {
		t.Fatal("copied owner usable")
	}
	_, err = copy.Usage()
	if err != ErrWindow {
		t.Fatal("copied owner exposed counters")
	}
	admissionUsage(t, a, reserved)
	if a.Reserve(admissionKey(math.MaxUint64, 0x44), []WindowChannel{{2, 1, WindowReceive}}) != nil {
		t.Fatal("last request ID rejected")
	}
	if a.Reserve(admissionKey(0, 0x33), []WindowChannel{{3, 1, WindowSend}}) != ErrWindow {
		t.Fatal("request counter wrapped")
	}
	admissionSettle(t, a, key, 1, true)
}

func TestChannelAdmissionAllLanesAndDefaults(t *testing.T) {
	b := admissionKey(1, 0x33).Binding
	for count := 1; count <= MaxWindowChannels; count++ {
		a, err := NewChannelAdmission(b, ChannelBudget{uint64(2 * count), 2, uint16(count)})
		if err != nil {
			t.Fatal(err)
		}
		for i := 1; i <= count; i++ {
			key := admissionKey(uint64(i), byte(0x33+i%2))
			dir := WindowReceive
			if i%2 == 0 {
				dir = WindowSend
			}
			if a.Reserve(key, []WindowChannel{{uint32(i), 2, dir}}) != nil {
				t.Fatal("valid lane not admitted", count, i)
			}
			admissionSettle(t, a, key, uint32(i), dir == WindowSend)
		}
		if a.Reserve(admissionKey(uint64(count+1), 0x33), []WindowChannel{{uint32(count + 1), 1, WindowReceive}}) != ErrWindow {
			t.Fatal("count budget exceeded")
		}
		admissionUsage(t, a, AdmissionUsage{CapacityBytes: uint64(2 * count), Channels: uint16(count), Requests: uint16(count), LastRequest: uint64(count)})
	}
	for _, budget := range []ChannelBudget{{}, {1, 1, 2}, {3, 1, 2}, {8, 9, 3}, {MaxWindowAggregate + 1, 1, 1}, {MaxWindowAggregate, MaxChannelWindow + 1, 64}, {64, 1, 65}} {
		a, err := NewChannelAdmission(b, budget)
		if a != nil || err != ErrWindow {
			t.Fatal("invalid admission budget", budget)
		}
	}
	a, err := NewChannelAdmission(Binding{}, ChannelBudget{8, 4, 3})
	if a != nil || err != ErrWindow {
		t.Fatal("default binding accepted")
	}
	for _, a := range []*ChannelAdmission{nil, {}} {
		if a.Reserve(admissionKey(1, 0x33), []WindowChannel{{1, 1, WindowReceive}}) != ErrWindow || a.Step(ChannelKey{}, 1, 1, 1) != ErrWindow || a.LocallyEnded(ChannelKey{}) || a.ChannelsSettled(ChannelKey{}) {
			t.Fatal("default admission usable")
		}
		a.Abort()
	}
}

func TestChannelAdmissionMaximumAndMixedPlans(t *testing.T) {
	b := admissionKey(1, 0x33).Binding
	counted, err := NewChannelAdmission(b, ChannelBudget{8, 4, 3})
	if err != nil {
		t.Fatal(err)
	}
	if counted.Reserve(admissionKey(1, 0x33), []WindowChannel{{1, 1, WindowReceive}, {2, 1, WindowReceive}, {3, 1, WindowSend}}) != nil {
		t.Fatal("count-only setup")
	}
	if counted.Reserve(admissionKey(2, 0x44), []WindowChannel{{4, 1, WindowSend}}) != ErrWindow {
		t.Fatal("count limit bypassed despite spare bytes")
	}
	admissionUsage(t, counted, AdmissionUsage{CapacityBytes: 3, Channels: 3, Requests: 1, LastRequest: 1})
	a, err := NewChannelAdmission(b, ChannelBudget{MaxWindowAggregate, MaxChannelWindow, MaxWindowChannels})
	if err != nil {
		t.Fatal(err)
	}
	if a.Reserve(admissionKey(1, 0x33), []WindowChannel{{1, MaxChannelWindow + 1, WindowReceive}}) != ErrWindow {
		t.Fatal("absolute per-channel bound exceeded")
	}
	for i := 1; i <= MaxWindowAggregate/MaxChannelWindow; i++ {
		if a.Reserve(admissionKey(uint64(i), 0x33), []WindowChannel{{uint32(i), MaxChannelWindow, WindowReceive}}) != nil {
			t.Fatal("maximum valid reservation rejected")
		}
	}
	if a.Reserve(admissionKey(17, 0x33), []WindowChannel{{17, 1, WindowReceive}}) != ErrWindow {
		t.Fatal("absolute aggregate exceeded")
	}
	admissionUsage(t, a, AdmissionUsage{CapacityBytes: MaxWindowAggregate, Channels: 16, Requests: 16, LastRequest: 16})
	for _, bad := range []string{"binding", "incarnation", "target", "request", "channel", "direction", "shape", "action"} {
		a, err := NewChannelAdmission(b, ChannelBudget{12, 4, 4})
		if err != nil {
			t.Fatal(err)
		}
		k1, k2 := admissionKey(1, 0x33), admissionKey(2, 0x44)
		if a.Reserve(k1, []WindowChannel{{1, 4, WindowReceive}, {2, 2, WindowSend}}) != nil || a.Reserve(k2, []WindowChannel{{3, 2, WindowSend}, {4, 4, WindowReceive}}) != nil {
			t.Fatal("mixed plan admission")
		}
		for _, step := range []struct {
			id     uint32
			action WindowAction
		}{{3, WindowPrepareEnd}, {3, WindowCommitWrite}, {3, WindowAcceptDrained}, {4, WindowReceiveEnd}, {4, WindowPrepareDrained}, {4, WindowCommitDrained}} {
			if a.Step(k2, step.id, step.action, 0) != nil {
				t.Fatal("mixed plan settlement")
			}
		}
		if !a.ChannelsSettled(k2) || a.ChannelsSettled(k1) {
			t.Fatal("plans shared settlement state")
		}
		wrong, channel, action, n := k1, uint32(1), WindowReceiveEnd, uint32(0)
		switch bad {
		case "binding":
			wrong.Binding.Session[0] ^= 1
		case "incarnation":
			wrong.Binding.Incarnation[0] ^= 1
		case "target":
			wrong.Target[0] ^= 1
		case "request":
			wrong.Request = 99
		case "channel":
			channel = 4
		case "direction":
			action = WindowPrepareData
			n = 1
		case "shape":
			n = 1
		case "action":
			action = 99
		}
		if a.Step(wrong, channel, action, n) != ErrWindow || a.ChannelsSettled(k2) || a.plans[1].windows.ChannelsSettled() {
			t.Fatal("step error did not fence all plans", bad)
		}
		admissionUsage(t, a, AdmissionUsage{CapacityBytes: 12, Channels: 4, Requests: 2, LastRequest: 2, Failed: true})
	}
}

type admissionTrace struct {
	a           *ChannelAdmission
	input, want bytes.Buffer
}

func (r *admissionTrace) number(v uint64, n int) {
	var p [8]byte
	binary.BigEndian.PutUint64(p[:], v)
	r.input.Write(p[8-n:])
}
func (r *admissionTrace) key(k ChannelKey) {
	r.input.Write(k.Binding.Session[:])
	r.input.Write(k.Binding.Incarnation[:])
	r.input.Write(k.Target[:])
	r.number(k.Request, 8)
}
func flag(b bool) int {
	if b {
		return 1
	}
	return 0
}
func (r *admissionTrace) result(ok bool) {
	u, err := r.a.Usage()
	fmt.Fprintf(&r.want, "%d/%d/%d/%d/%d/%d/%d\n", flag(ok), flag(err == nil), u.CapacityBytes, u.Channels, u.Requests, u.LastRequest, flag(u.Failed))
}
func (r *admissionTrace) new(b Binding, budget ChannelBudget) {
	r.input.WriteByte('N')
	r.input.Write(b.Session[:])
	r.input.Write(b.Incarnation[:])
	r.number(budget.AggregateBytes, 8)
	r.number(uint64(budget.PerChannelBytes), 4)
	r.number(uint64(budget.Channels), 2)
	var err error
	r.a, err = NewChannelAdmission(b, budget)
	r.result(err == nil)
}
func (r *admissionTrace) reserve(k ChannelKey, channels []WindowChannel) {
	r.input.WriteByte('R')
	r.key(k)
	r.number(uint64(len(channels)), 2)
	for _, c := range channels {
		r.number(uint64(c.ID), 4)
		r.number(uint64(c.Capacity), 4)
		r.number(uint64(c.Direction), 1)
	}
	r.result(r.a.Reserve(k, channels) == nil)
}
func (r *admissionTrace) step(k ChannelKey, channel uint32, action WindowAction, n uint32) {
	r.input.WriteByte('S')
	r.key(k)
	r.number(uint64(channel), 4)
	r.number(uint64(action), 1)
	r.number(uint64(n), 4)
	r.result(r.a.Step(k, channel, action, n) == nil)
}
func (r *admissionTrace) query(k ChannelKey, settled bool) {
	if settled {
		r.input.WriteByte('D')
	} else {
		r.input.WriteByte('L')
	}
	r.key(k)
	if settled {
		r.result(r.a.ChannelsSettled(k))
	} else {
		r.result(r.a.LocallyEnded(k))
	}
}
func (r *admissionTrace) abort() { r.input.WriteByte('A'); r.a.Abort(); r.result(true) }
func (r *admissionTrace) usage() { r.input.WriteByte('U'); _, err := r.a.Usage(); r.result(err == nil) }
func TestChannelAdmissionCTraces(t *testing.T) {
	peer := os.Getenv("STING_VMADMIT_TEST_PEER")
	if peer == "" {
		t.Skip("run test-platform-vmadmit for production C/Go ledger traces")
	}
	var trace admissionTrace
	b := admissionKey(1, 0x33).Binding
	trace.usage()
	trace.abort()
	trace.new(Binding{}, ChannelBudget{8, 4, 3})
	trace.usage()
	trace.new(b, ChannelBudget{8, 4, 3})
	trace.reserve(admissionKey(1, 0x33), []WindowChannel{{1, 2, WindowReceive}, {2, 2, WindowSend}})
	trace.reserve(admissionKey(2, 0x44), []WindowChannel{{1, 1, WindowReceive}})                     // collision across targets
	trace.reserve(admissionKey(2, 0x44), []WindowChannel{{3, 1, WindowReceive}, {4, 1, WindowSend}}) // count cap
	trace.reserve(admissionKey(math.MaxUint64, 0x44), []WindowChannel{{3, 1, WindowReceive}})
	trace.reserve(admissionKey(0, 0x33), []WindowChannel{{4, 1, WindowSend}})
	trace.usage()
	trace.abort()
	trace.usage()
	for count := 1; count <= MaxWindowChannels; count++ {
		trace.new(b, ChannelBudget{uint64(count * 2), 2, uint16(count)})
		for i := 1; i <= count; i++ {
			k := admissionKey(uint64(i), byte(0x33+i%2))
			dir := WindowReceive
			if i%2 == 0 {
				dir = WindowSend
			}
			trace.reserve(k, []WindowChannel{{uint32(i), 2, dir}})
			trace.query(k, true)
			if dir == WindowReceive {
				trace.step(k, uint32(i), WindowReceiveEnd, 0)
				trace.step(k, uint32(i), WindowPrepareDrained, 0)
				trace.step(k, uint32(i), WindowCommitDrained, 0)
			} else {
				trace.step(k, uint32(i), WindowPrepareEnd, 0)
				trace.step(k, uint32(i), WindowCommitWrite, 0)
				trace.step(k, uint32(i), WindowAcceptDrained, 0)
			}
			trace.query(k, false)
			trace.query(k, true)
		}
		trace.reserve(admissionKey(uint64(count+1), 0x33), []WindowChannel{{uint32(count + 1), 1, WindowReceive}})
		trace.abort()
		trace.usage()
	}
	random := rand.New(rand.NewSource(0xada17))
	budgets := []ChannelBudget{{8, 4, 3}, {64, 1, 64}, {MaxWindowAggregate, MaxChannelWindow, 64}, {}, {3, 1, 2}}
	for session := 0; session < 100; session++ {
		trace.new(b, budgets[session%len(budgets)])
		for i := 0; i < 100; i++ {
			k := admissionKey(uint64(random.Intn(8)), byte(0x33+random.Intn(2)))
			if random.Intn(10) == 0 {
				k.Binding.Incarnation[0] ^= 1
			}
			switch random.Intn(5) {
			case 0, 1:
				channels := make([]WindowChannel, random.Intn(5))
				for j := range channels {
					channels[j] = WindowChannel{uint32(random.Intn(8)), uint32(random.Intn(6)), WindowDirection(random.Intn(4))}
				}
				trace.reserve(k, channels)
			case 2:
				trace.step(k, uint32(random.Intn(8)), WindowAction(random.Intn(15)), uint32(random.Intn(6)))
			case 3:
				trace.query(k, false)
			case 4:
				trace.query(k, true)
			}
		}
	}
	ctx, cancel := context.WithTimeout(context.Background(), 15*time.Second)
	defer cancel()
	cmd := exec.CommandContext(ctx, peer, "--peer")
	cmd.Env = []string{"PATH=/usr/bin:/bin"}
	cmd.Stdin = &trace.input
	got, err := cmd.CombinedOutput()
	if err != nil || !bytes.Equal(got, trace.want.Bytes()) {
		t.Fatalf("C admission trace mismatch: %v, bytes=%d want=%d", err, len(got), trace.want.Len())
	}
}

func FuzzChannelAdmission(f *testing.F) {
	f.Add([]byte{0, 1, 1, 1, 1, 0, 0, 0})
	f.Fuzz(func(t *testing.T, data []byte) {
		if len(data) > 4096 {
			data = data[:4096]
		}
		b := admissionKey(1, 0x33).Binding
		a, err := NewChannelAdmission(b, ChannelBudget{8, 4, 3})
		if err != nil {
			t.Fatal(err)
		}
		for len(data) >= 8 {
			p := data[:8]
			data = data[8:]
			key := admissionKey(uint64(p[1]), 0x33)
			before, _ := a.Usage()
			if p[0]%2 == 0 {
				err := a.Reserve(key, []WindowChannel{{uint32(p[2]), uint32(p[3]), WindowDirection(p[4])}})
				after, _ := a.Usage()
				if err != nil && before != after {
					t.Fatal("refusal changed ledger")
				}
			} else {
				_ = a.Step(key, uint32(p[2]), WindowAction(p[4]), uint32(p[3]))
			}
			after, _ := a.Usage()
			if after.CapacityBytes > 8 || after.Channels > 3 || after.Requests > after.Channels || after.CapacityBytes < uint64(after.Channels) || (before.Failed && !after.Failed) {
				t.Fatal("admission invariant violated")
			}
		}
	})
}
