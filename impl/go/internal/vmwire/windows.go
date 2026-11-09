package vmwire

import (
	"fmt"
)

const MaxWindowChannels = 64
const MaxWindowAggregate = 16 << 20

type WindowDirection uint8

const (
	WindowReceive WindowDirection = 1 + iota
	WindowSend
)

// WindowChannel is a trusted local plan entry, not a peer's channel-open grant.
type WindowChannel struct {
	ID, Capacity uint32
	Direction    WindowDirection
}

type WindowAction uint8

const (
	WindowPrepareCredit WindowAction = 1 + iota
	WindowCommitCredit
	WindowAcceptData
	WindowReleaseData
	WindowReceiveEnd
	WindowGrantCredit
	WindowPrepareData
	WindowPrepareEnd
	WindowCommitWrite
	WindowPrepareDrained
	WindowCommitDrained
	WindowAcceptDrained
)

type windowSlot struct {
	id      uint32
	receive *ReceiveWindow
	send    *SendWindow
}

// ChannelWindows owns the counters for one immutable, externally authorized
// request plan. It copies all metadata and reserves aggregate CAPACITY, not only
// currently buffered bytes. It stores no bytes, implements no wire extension,
// and establishes no lease/resource authority. One serialized owner; do not copy.
// Session-wide admission across multiple requests remains an external gate.
type ChannelWindows struct {
	binding Binding
	target  [16]byte
	request uint64
	bytes   uint64
	count   int
	slots   [MaxWindowChannels]windowSlot
	failed  bool
}

func NewChannelWindows(binding Binding, target [16]byte, request uint64, aggregate uint64, channels []WindowChannel) (*ChannelWindows, error) {
	if !binding.valid() || !nonzero(target[:]) || request == 0 || aggregate == 0 || aggregate > MaxWindowAggregate ||
		len(channels) == 0 || len(channels) > MaxWindowChannels {
		return nil, ErrWindow
	}
	w := &ChannelWindows{binding: binding, target: target, request: request}
	for _, channel := range channels {
		if channel.ID == 0 || channel.Capacity == 0 || channel.Capacity > MaxChannelWindow ||
			channel.Direction != WindowReceive && channel.Direction != WindowSend || uint64(channel.Capacity) > aggregate-w.bytes {
			return nil, ErrWindow
		}
		for i := 0; i < w.count; i++ {
			if w.slots[i].id == channel.ID {
				return nil, ErrWindow
			}
		}
		slot := &w.slots[w.count]
		slot.id = channel.ID
		if channel.Direction == WindowReceive {
			slot.receive, _ = NewReceiveWindow(channel.Capacity)
		} else {
			slot.send, _ = NewSendWindow(channel.Capacity)
		}
		w.count++
		w.bytes += uint64(channel.Capacity)
	}
	return w, nil
}

func (w *ChannelWindows) valid() bool { return w != nil && !w.failed && w.count > 0 }

// Abort fences all lanes and does not acknowledge remote cancellation or reclaim
// guest resources. Capacity/IDs stay reserved until this entire object is freed;
// never recycle it for a different request, incarnation or channel plan.
func (w *ChannelWindows) Abort() {
	if w != nil {
		w.failed = true
		for i := 0; i < w.count; i++ {
			w.slots[i].receive.Abort()
			w.slots[i].send.Abort()
		}
	}
}

func (w *ChannelWindows) reject() error { w.Abort(); return ErrWindow }

// Step checks exact local association before changing a lane. Only byte actions
// take n > 0; EOF/commit actions require zero. Any error fences the entire plan,
// including errors from the individual window. The caller still owns framing,
// full-write ordering, byte buffers and actual-delivery evidence.
func (w *ChannelWindows) Step(binding Binding, target [16]byte, request uint64, channel uint32, action WindowAction, n uint32) error {
	if !w.valid() || binding != w.binding || target != w.target || request != w.request || channel == 0 {
		return w.reject()
	}
	bytes := action == WindowPrepareCredit || action == WindowAcceptData || action == WindowReleaseData || action == WindowGrantCredit || action == WindowPrepareData
	if bytes != (n != 0) {
		return w.reject()
	}
	for i := 0; i < w.count; i++ {
		slot := &w.slots[i]
		if slot.id != channel {
			continue
		}
		var err error
		switch action {
		case WindowPrepareCredit:
			err = slot.receive.Prepare(n)
		case WindowCommitCredit:
			err = slot.receive.Commit()
		case WindowAcceptData:
			err = slot.receive.Accept(n)
		case WindowReleaseData:
			err = slot.receive.Release(n)
		case WindowReceiveEnd:
			err = slot.receive.End()
		case WindowGrantCredit:
			err = slot.send.Grant(n)
		case WindowPrepareData:
			err = slot.send.Prepare(n)
		case WindowPrepareEnd:
			err = slot.send.PrepareEnd()
		case WindowCommitWrite:
			err = slot.send.Commit()
		case WindowPrepareDrained:
			err = slot.receive.PrepareDrained()
		case WindowCommitDrained:
			err = slot.receive.CommitDrained()
		case WindowAcceptDrained:
			err = slot.send.AcceptDrained()
		default:
			err = ErrWindow
		}
		if err != nil {
			return w.reject()
		}
		return nil
	}
	return w.reject()
}

// lane returns immutable local direction/limit metadata for an admitted lane.
func (w *ChannelWindows) lane(channel uint32) (WindowDirection, uint32, bool) {
	if !w.valid() {
		return 0, 0, false
	}
	for i := 0; i < w.count; i++ {
		if w.slots[i].id != channel {
			continue
		}
		if w.slots[i].receive != nil {
			return WindowReceive, w.slots[i].receive.limit, true
		}
		if w.slots[i].send != nil {
			return WindowSend, w.slots[i].send.limit, true
		}
		return 0, 0, false
	}
	return 0, 0, false
}

// lanes lists the plan's immutable channel IDs in plan order; used by owning
// I/O phases to enumerate lanes without exposing mutable window state.
func (w *ChannelWindows) lanes() []uint32 {
	if !w.valid() {
		return nil
	}
	ids := make([]uint32, w.count)
	for i := 0; i < w.count; i++ {
		ids[i] = w.slots[i].id
	}
	return ids
}

// recvWindow is a read-only snapshot of one receive lane's window counters;
// a consumer granting limit−credit−buffered keeps the peer's send window
// open without ever over-committing capacity.
func (w *ChannelWindows) recvWindow(channel uint32) (credit, buffered, limit uint32, ok bool) {
	dir, lim, ok := w.lane(channel)
	if !ok || dir != WindowReceive {
		return 0, 0, 0, false
	}
	for i := 0; i < w.count; i++ {
		if w.slots[i].id == channel && w.slots[i].receive != nil {
			r := w.slots[i].receive
			return r.credit, r.buffered, lim, true
		}
	}
	return 0, 0, 0, false
}

// recvFlags reports one receive lane's committed end/settle/drain flags for
// serialized drivers: ended is the peer's byte EOF, settled the byte
// settlement a drained acknowledge requires, drained the committed local
// Drained full write. Delivered-callback tracking cannot substitute for
// these: any serialized receive consumes an End frame, so only the ledger's
// flags are authoritative.
func (w *ChannelWindows) recvFlags(channel uint32) (ended, settled, drained, ok bool) {
	dir, _, ok := w.lane(channel)
	if !ok || dir != WindowReceive {
		return false, false, false, false
	}
	for i := 0; i < w.count; i++ {
		if w.slots[i].id == channel && w.slots[i].receive != nil {
			r := w.slots[i].receive
			return r.ended, r.Settled(), r.drained, true
		}
	}
	return false, false, false, false
}

// unstage rolls back a staged-but-uncommitted op on channel when a send
// could not even be queued — without it the charged credit, the staged EOF
// or the draining flag would wedge the lane's next Prepare.
func (w *ChannelWindows) unstage(channel uint32) {
	for i := 0; i < w.count; i++ {
		if w.slots[i].id != channel {
			continue
		}
		if s := w.slots[i].send; s != nil {
			s.credit += s.pending
			s.pending = 0
			s.ending = false
		}
		if r := w.slots[i].receive; r != nil {
			r.pending = 0
			r.draining = false
		}
		return
	}
}

// receiveChannels lists the admitted receive-lane channel IDs in plan order.
func (w *ChannelWindows) receiveChannels() []uint32 {
	if !w.valid() {
		return nil
	}
	var ids []uint32
	for i := 0; i < w.count; i++ {
		if w.slots[i].receive != nil {
			ids = append(ids, w.slots[i].id)
		}
	}
	return ids
}

// sendCredit is a read-only snapshot of one send lane's committed available
// peer credit (0 when another frame is staged or the lane does not send).
// It mutates nothing and grants no authority.
func (w *ChannelWindows) sendCredit(channel uint32) (uint32, bool) {
	dir, _, ok := w.lane(channel)
	if !ok || dir != WindowSend {
		return 0, false
	}
	for i := 0; i < w.count; i++ {
		if w.slots[i].id == channel {
			s := w.slots[i].send
			if s.pending != 0 {
				return 0, true
			}
			return s.credit, true
		}
	}
	return 0, false
}

// LocallyEnded requires drained peer EOF on receive lanes and full-write EOF on
// send lanes. It is NOT a remote drain/cancel acknowledgement, process exit,
// operation completion, resource cleanup or permission to release/reuse IDs.
func (w *ChannelWindows) LocallyEnded() bool {
	if !w.valid() {
		return false
	}
	for i := 0; i < w.count; i++ {
		slot := &w.slots[i]
		if slot.receive != nil && !slot.receive.Settled() || slot.send != nil && !slot.send.EndWritten() {
			return false
		}
	}
	return true
}

// ChannelsSettled combines local receive-acknowledgement full writes and send
// peer-drained claims for every lane. It proves no peer honesty, operation exit,
// resource cleanup, lease authority or permission to recycle IDs/capacity.
func (w *ChannelWindows) ChannelsSettled() bool {
	if !w.valid() {
		return false
	}
	for i := 0; i < w.count; i++ {
		slot := &w.slots[i]
		if slot.receive != nil && !slot.receive.DrainedWritten() || slot.send != nil && !slot.send.PeerDrained() {
			return false
		}
	}
	return true
}

// SettleState reports per-lane receive/send completion flags for settle
// diagnostics: drained-write on receive lanes, peer-drained on send lanes.
func (w *ChannelWindows) SettleState() string {
	out := ""
	for i := 0; i < w.count; i++ {
		slot := &w.slots[i]
		if slot.receive != nil {
			out += fmt.Sprintf(" ch%d rcv:settled=%v drained=%v", slot.id, slot.receive.Settled(), slot.receive.DrainedWritten())
		}
		if slot.send != nil {
			out += fmt.Sprintf(" ch%d snd:end=%v peerdrained=%v", slot.id, slot.send.EndWritten(), slot.send.PeerDrained())
		}
	}
	return out
}
