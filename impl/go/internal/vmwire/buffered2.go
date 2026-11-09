package vmwire

import (
	"context"
	"errors"
)

// laneQueue is one owned bounded byte queue. Every chunk is independently
// owned; the aggregate never exceeds the lane's immutable capacity.
type laneQueue struct {
	limit  uint64
	chunks [][]byte
	total  uint64
}

func (q *laneQueue) push(data []byte) bool {
	if len(data) == 0 || q.total+uint64(len(data)) > q.limit {
		return false
	}
	q.chunks = append(q.chunks, append([]byte(nil), data...))
	q.total += uint64(len(data))
	return true
}
func (q *laneQueue) pop(n uint64) []byte {
	if n == 0 || q.total == 0 {
		return nil
	}
	if n > q.total {
		n = q.total
	}
	var out []byte
	for n > 0 && len(q.chunks) != 0 {
		head := q.chunks[0]
		if uint64(len(head)) <= n {
			out = append(out, head...)
			q.chunks = q.chunks[1:]
			q.total -= uint64(len(head))
			n -= uint64(len(head))
			continue
		}
		out = append(out, head[:n]...)
		q.chunks[0] = head[n:]
		q.total -= n
		n = 0
	}
	return out
}
func (q *laneQueue) head() []byte {
	if len(q.chunks) == 0 {
		return nil
	}
	return q.chunks[0]
}

// pushFront restores bytes popped by a send that could not queue — ordering
// must hold or the peer decodes a torn stream.
func (q *laneQueue) pushFront(data []byte) {
	if len(data) == 0 {
		return
	}
	q.chunks = append([][]byte{data}, q.chunks...)
	q.total += uint64(len(data))
}

// ChannelBuffered2 owns bounded input/output buffers over one serialized
// ChannelData2 owner. Per-lane queues are capped at the immutable admitted
// capacity — credit never justifies unbounded output. Sends drain fairly
// across lanes, one bounded frame at a time, so control operations (credit,
// EOF, drained and whole-request cancellation by the caller) can interleave
// between pumps instead of queueing behind a bulk write. Receive staging is
// owned: charged bytes land in the caller-visible buffer and stay bounded
// because honest peers can only have used previously granted credit; a peer
// that overruns is already fenced by the receive windows. It adds no
// dispatch, lease, completion, release or exec authority.
type ChannelBuffered2 struct {
	self   *ChannelBuffered2
	data   *ChannelData2
	key    ChannelKey
	out    map[uint32]*laneQueue
	in     map[uint32]*laneQueue
	order  []uint32
	next   int
	closed bool
}

// NewChannelBuffered2 consumes one live ChannelData2 owner and binds owned
// bounded buffers to every lane of its admitted agreement. The agreement's
// key must match the data owner's plan; the lane plan is re-derived from the
// ledger, never trusted from the caller's snapshot.

func NewChannelBuffered2(d *ChannelData2, agreement *AdmissionAgreement2) (*ChannelBuffered2, error) {
	if !d.live() {
		return nil, ErrWindow
	}
	if agreement == nil || agreement.key != d.key {
		return nil, ErrWindow
	}
	b := &ChannelBuffered2{data: d, key: d.key}
	b.self = b
	b.out = map[uint32]*laneQueue{}
	b.in = map[uint32]*laneQueue{}
	for _, id := range d.windows.lanes() {
		dir, limit, ok := d.windows.lane(id)
		if !ok {
			return nil, ErrWindow
		}
		switch dir {
		case WindowSend:
			b.out[id] = &laneQueue{limit: uint64(limit)}
			b.order = append(b.order, id)
		case WindowReceive:
			b.in[id] = &laneQueue{limit: uint64(limit)}
		}
	}
	return b, nil
}
func (b *ChannelBuffered2) owned() bool { return b != nil && b.self == b }

func (b *ChannelBuffered2) live() bool { return b.owned() && !b.closed && b.data != nil }
func (b *ChannelBuffered2) Close() error {
	if !b.owned() {
		return ErrFailed
	}
	if b.closed {
		return nil
	}
	b.closed = true
	return b.data.Close()
}

// ErrQueueFull reports that a send lane's bounded backlog is at its immutable
// capacity — a backpressure condition, not a protocol fault. The caller holds
// the chunk and retries once Pump drains credit-bounded room.
var ErrQueueFull = errors.New("vmwire: channel send backlog full")

// Enqueue appends an owned copy of data to a send lane's bounded queue. It
// refuses a missing/send-direction lane, an empty payload and any fill past
// the immutable lane capacity; the owner stays live on refusal. A full queue
// returns ErrQueueFull so the caller can defer instead of fencing the owner.

func (b *ChannelBuffered2) Enqueue(channel uint32, data []byte) error {
	if !b.live() {
		return ErrFailed
	}
	q, ok := b.out[channel]
	if !ok {
		return ErrWindow
	}
	if !q.push(data) {
		return ErrQueueFull
	}
	return nil
}

// Queued reports one send lane's owned backlog in bytes.

func (b *ChannelBuffered2) Queued(channel uint32) uint64 {
	q, ok := b.out[channel]
	if ok {
		return q.total
	}
	return 0
}

// Buffered reports one receive lane's owned delivered-but-unread backlog.

func (b *ChannelBuffered2) Buffered(channel uint32) uint64 {
	q, ok := b.in[channel]
	if ok {
		return q.total
	}
	return 0
}

// Read removes up to n bytes from a receive lane's owned buffer.

func (b *ChannelBuffered2) Read(channel uint32, n uint64) ([]byte, error) {
	if !b.live() {
		return nil, ErrFailed
	}
	q, ok := b.in[channel]
	if !ok {
		return nil, ErrWindow
	}
	return q.pop(n), nil
}

// Pump performs one fair send step: the next send lane in round-robin order
// with queued bytes and committed peer credit writes one frame bounded by
// MaxData, the lane's available credit and its queue head. It reports whether
// a frame was sent. No frame is staged for a lane without committed credit,
// so the step cannot fence the owner on a still-uncredited lane.

func (b *ChannelBuffered2) Pump(ctx context.Context) (bool, error) {
	if !b.live() {
		return false, ErrFailed
	}
	if len(b.order) == 0 {
		return false, nil
	}
	for i := 0; i < len(b.order); i++ {
		id := b.order[(b.next+i)%len(b.order)]
		q := b.out[id]
		head := q.head()
		if len(head) == 0 {
			continue
		}
		credit, ok := b.data.windows.sendCredit(id)
		if !ok || credit == 0 {
			continue
		}
		n := uint64(credit)
		if n > MaxData {
			n = MaxData
		}
		if uint64(len(head)) < n {
			n = uint64(len(head))
		}
		data := q.pop(n)
		err := b.data.SendData(ctx, id, data)
		if err != nil {
			if errors.Is(err, ErrQueueFull) {
				// Outbox congestion: restore the popped bytes and let the
				// caller drain inbound work — backpressure, not a fault.
				q.pushFront(data)
				return false, err
			}
			b.Close()
			return false, err
		}
		b.next = (b.next + i + 1) % len(b.order)
		return true, nil
	}
	return false, nil
}

// Receive consumes exactly one inbound frame through the serialized data
// owner. Data lands in the lane's owned buffer (bounded because honest peers
// only ever had granted credit); Credit, End and Drained are forwarded to the
// caller's control callback, which runs while the owner stays serialized.

func (b *ChannelBuffered2) Receive(ctx context.Context, control func(ChannelEvent2) error) error {
	if !b.live() {
		return ErrFailed
	}
	return b.data.Receive(ctx, func(e ChannelEvent2) error {
		if e.Kind == Data {
			q, ok := b.in[e.Channel]
			if !ok {
				return ErrWindow
			}
			if !q.push(e.Data) {
				return ErrWindow
			}
			return nil
		}
		if control != nil {
			return control(e)
		}
		return nil
	})
}

// Poll is Receive's ctx-bounded-poll variant — a parent deadline strictly
// inside the channel cap returns ErrIdle without fencing, letting a full-
// duplex driver alternate short receive checks with serialized sends. Any
// real frame, cap, peer error or malformed wire still fences identically.

func (b *ChannelBuffered2) Poll(ctx context.Context, control func(ChannelEvent2) error) error {
	if !b.live() {
		return ErrFailed
	}
	return b.data.Poll(ctx, func(e ChannelEvent2) error {
		if e.Kind == Data {
			q, ok := b.in[e.Channel]
			if !ok {
				return ErrWindow
			}
			if !q.push(e.Data) {
				return ErrWindow
			}
			return nil
		}
		if control != nil {
			return control(e)
		}
		return nil
	})
}

// Control pass-throughs serialize through the data owner with the same
// deadlines/cancellation: granting receive credit, ending a send lane and
// acknowledging drain. They interleave freely with pumps because every
// serialized operation is independently bounded.

func (b *ChannelBuffered2) Grant(ctx context.Context, channel uint32, n uint32) error {
	if !b.live() {
		return ErrFailed
	}
	return b.data.GrantCredit(ctx, channel, n)
}
func (b *ChannelBuffered2) End(ctx context.Context, channel uint32) error {
	if !b.live() {
		return ErrFailed
	}
	return b.data.SendEnd(ctx, channel)
}
func (b *ChannelBuffered2) Drained(ctx context.Context, channel uint32) error {
	if !b.live() {
		return ErrFailed
	}
	return b.data.SendDrained(ctx, channel)
}

// LocallyEnded and ChannelsSettled forward the ledger's local byte-EOF and
// whole-plan settlement evidence: still not remote acknowledgement, process
// completion or cleanup proof.

func (b *ChannelBuffered2) LocallyEnded() bool {
	return b.live() && b.data.LocallyEnded()
}
func (b *ChannelBuffered2) ChannelsSettled() bool {
	return b.live() && b.data.ChannelsSettled()
}

// RecvFlags forwards the ledger's committed end/settle/drain flags for one
// receive lane — the authoritative state a driver needs when a previous
// receive callback may already have consumed the lane's End frame.
func (b *ChannelBuffered2) RecvFlags(channel uint32) (ended, settled, drained, ok bool) {
	return b.data.RecvFlags(channel)
}

// SettleState forwards the ledger's per-lane settle flags for diagnostics.
func (b *ChannelBuffered2) SettleState() string {
	if !b.live() {
		return " <dead>"
	}
	return b.data.windows.SettleState()
}

// Idle reports whether every owned buffer is empty.

func (b *ChannelBuffered2) Idle() bool {
	if !b.live() {
		return true
	}
	for _, q := range b.out {
		if q.total != 0 {
			return false
		}
	}
	for _, q := range b.in {
		if q.total != 0 {
			return false
		}
	}
	return true
}
