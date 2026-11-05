package vmwire

import (
	"context"
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"sync/atomic"
	"time"
)

const DataTimeout = 5 * time.Second

// pollEpsilon keeps a caller-deadline read limit strictly before the context
// deadline so an idle receive returns ErrIdle before the abort callback can
// close the transport. It makes a short-deadline Receive a safe poll.
const pollEpsilon = time.Millisecond

// ChannelEvent2 is one received channel frame. Data is borrowed only for the
// duration of the delivery callback; it is not a queue or retained buffer.
// Credit is positive byte credit for a local Send lane.
type ChannelEvent2 struct {
	Kind    Kind
	Channel uint32
	Data    []byte
	Credit  uint64
}

// ChannelData2 owns the data/EOF/credit/drain phase for one already-admitted
// request plan. It consumes one bound session and exposes no dispatch, process,
// resource-lease or capacity/ID release authority. One serialized caller; copies
// and defaults are invalid. Methods either leave the owner usable or terminally
// close/fence it. No read-ahead queue exists: exactly one frame is processed at a
// time and received bytes are charged until the delivery callback returns.
type ChannelData2 struct {
	self     *ChannelData2
	session  *ChannelSession2
	key      ChannelKey
	windows  *ChannelWindows
	sequence uint64
	busy     bool
	idle     bool
	closed   bool
}

// NewChannelData2 transfers one bound session and claims exactly one admitted
// plan for byte ownership. Failure leaves the supplied session open and intact;
// success clears the caller handle. The plan must already be reserved by current
// authenticated admission; this constructor does not reserve or authorize it.
func NewChannelData2(s *ChannelSession2, key ChannelKey) (*ChannelData2, error) {
	if !s.live() || key.Binding != s.admission.binding || s.sequence == 0 {
		return nil, ErrWindow
	}
	w, err := s.admission.claimPlan(key)
	if err != nil {
		return nil, ErrWindow
	}
	owned := &ChannelSession2{owner: s.owner, admission: s.admission, sequence: s.sequence}
	owned.self = owned
	d := &ChannelData2{session: owned, key: key, windows: w, sequence: s.sequence}
	d.self = d
	*s = ChannelSession2{}
	return d, nil
}

func (d *ChannelData2) owned() bool { return d != nil && d.self == d }
func (d *ChannelData2) live() bool  { return d.owned() && !d.closed && d.session != nil }

func (d *ChannelData2) fail() {
	if d == nil {
		return
	}
	if d.session != nil {
		d.session.Close()
	}
	d.closed = true
}

// Close is idempotent on a live owner. It fences all lanes and closes raw
// transport; it acknowledges no remote cancellation, drain or resource cleanup.
func (d *ChannelData2) Close() error {
	if !d.owned() {
		return ErrFailed
	}
	if d.closed || d.session == nil {
		return nil
	}
	d.fail()
	return nil
}

// LocallyEnded reports local receive-drain and send-EOF full-write state only.
func (d *ChannelData2) LocallyEnded() bool {
	return d.live() && d.windows.LocallyEnded()
}

// ChannelsSettled reports local drained writes plus peer drained claims only.
// It does not prove peer honesty, process exit, resource cleanup or lease state.
func (d *ChannelData2) ChannelsSettled() bool {
	return d.live() && d.windows.ChannelsSettled()
}

func (d *ChannelData2) begin(ctx context.Context, poll bool) (time.Time, error) {
	if !d.live() || ctx == nil || d.busy {
		return time.Time{}, ErrWindow
	}
	deadline := time.Now().Add(DataTimeout)
	limit, ok := ctx.Deadline()
	idle := poll && ok && limit.Before(deadline)
	if ok && limit.Before(deadline) {
		deadline = limit.Add(-pollEpsilon)
	}
	if ctx.Err() != nil || !time.Now().Before(deadline) {
		return time.Time{}, ErrWindow
	}
	d.busy = true
	d.idle = idle
	return deadline, nil
}

func (d *ChannelData2) end(final time.Time, ctx context.Context, disarm func(), poll bool) error {
	disarm()
	now := time.Now()
	d.busy = false
	d.idle = false
	if poll && ctx.Err() != nil {
		// A poll-context expiry is routine: the frame was delivered whole
		// and the transport stays live for the next poll.
		return nil
	}
	if ctx.Err() != nil {
		d.fail()
		return ctx.Err()
	}
	if !now.Before(final) {
		d.fail()
		return context.DeadlineExceeded
	}
	return nil
}

func (d *ChannelData2) failNow(final time.Time, ctx context.Context, disarm func(), err error) error {
	disarm()
	d.busy = false
	d.idle = false
	d.fail()
	if ctx.Err() != nil {
		return ctx.Err()
	}
	if !time.Now().Before(final) {
		return context.DeadlineExceeded
	}
	return err
}

// pollReader arms a full frame-completion budget once a poll read's first
// byte arrives, so a short idle deadline cannot expire mid-frame and fence
// the decoder on a partial read.
type pollReader struct {
	r    io.Reader
	conn net.Conn
	full time.Time
	seen atomic.Bool
}

func (p *pollReader) Read(b []byte) (int, error) {
	if p.seen.Load() {
		p.conn.SetReadDeadline(p.full)
	}
	n, err := p.r.Read(b)
	if n > 0 && p.seen.CompareAndSwap(false, true) {
		p.conn.SetReadDeadline(p.full)
	}
	return n, err
}

// Poll is Receive's ctx-bounded-poll variant: a parent-ctx deadline strictly
// inside the channel cap returns ErrIdle without fencing the owner. Receive
// is strict — its deadline always fences. Data and credit accounting are
// identical; Poll exists only so a full-duplex driver can interleave sends
// with a short non-fatal read check.
func (d *ChannelData2) Poll(ctx context.Context, deliver func(ChannelEvent2) error) error {
	return d.receive(ctx, deliver, true)
}

// Receive reads exactly one bounded channel frame. Data is offered to deliver
// only after its whole frame is charged against credit; successful delivery
// releases the bytes. A callback error fences the owner rather than pretending
// the bytes were consumed. Credit/drained frames may be received on Send lanes.
func (d *ChannelData2) Receive(ctx context.Context, deliver func(ChannelEvent2) error) error {
	return d.receive(ctx, deliver, false)
}

func (d *ChannelData2) receive(ctx context.Context, deliver func(ChannelEvent2) error, poll bool) error {
	final, err := d.begin(ctx, poll)
	if err != nil {
		return err
	}
	if deliver == nil {
		d.busy = false
		d.fail()
		return ErrWindow
	}
	o := d.session.owner
	callbackDone := make(chan struct{})
	var pr *pollReader
	if poll {
		// The idle deadline must bound only the wait for a frame's first
		// byte: an expiry mid-frame fences the decoder on a partial read.
		// Extend to a full frame budget once any byte lands.
		pr = &pollReader{r: o.decoder.decoder.r, conn: o.conn,
			full: time.Now().Add(DataTimeout)}
	}
	stop := context.AfterFunc(ctx, func() {
		// A poll-context expiry is routine, not an abort: wake the read
		// through its deadline rather than destroying the transport, and
		// leave an in-flight frame its full completion budget.
		if pr == nil {
			o.raw.Close()
		} else if !pr.seen.Load() {
			o.conn.SetReadDeadline(time.Now())
		}
		close(callbackDone)
	})
	disarmed := false
	disarm := func() {
		if !disarmed {
			disarmed = true
			if !stop() {
				<-callbackDone
			}
		}
	}
	err = o.conn.SetReadDeadline(final)
	if err != nil {
		return d.failNow(final, ctx, disarm, ErrWindow)
	}
	if pr != nil {
		o.decoder.decoder.r = pr
		defer func() { o.decoder.decoder.r = pr.r }()
	}
	frame, err := o.decoder.decoder.readFrameVersion(DecodeHeader2, func(h Header) error {
		if h.Request != d.key.Request {
			return ErrWindow
		}
		dir, limit, ok := d.windows.lane(h.Channel)
		if !ok {
			return ErrWindow
		}
		switch h.Kind {
		case Data:
			if dir != WindowReceive || h.Length == 0 || h.Length > MaxData {
				return ErrWindow
			}
			return d.windows.Step(d.key.Binding, d.key.Target, d.key.Request, h.Channel, WindowAcceptData, h.Length)
		case End:
			if dir != WindowReceive || h.Length != 0 {
				return ErrWindow
			}
			return d.windows.Step(d.key.Binding, d.key.Target, d.key.Request, h.Channel, WindowReceiveEnd, 0)
		case Credit2:
			if dir != WindowSend || h.Length != 8 || limit == 0 {
				return ErrWindow
			}
			return nil
		case Drained2:
			fmt.Fprintf(os.Stderr, "recv Drained2 ch=%d dir=%v\n", h.Channel, dir)
			if dir != WindowSend || h.Length != 0 {
				return ErrWindow
			}
			return d.windows.Step(d.key.Binding, d.key.Target, d.key.Request, h.Channel, WindowAcceptDrained, 0)
		default:
			return ErrWindow
		}
	})
	if err != nil {
		if errors.Is(err, ErrIdle) && d.idle {
			disarm()
			d.busy = false
			d.idle = false
			return ErrIdle
		}
		return d.failNow(final, ctx, disarm, ErrWindow)
	}
	event := ChannelEvent2{Kind: frame.Kind, Channel: frame.Channel}
	switch frame.Kind {
	case Data:
		event.Data = frame.Payload
	case Credit2:
		n, err := DecodeCreditFrame2(frame.Header, frame.Payload, d.key.Request, frame.Channel, uint64(MaxChannelWindow))
		if err != nil {
			return d.failNow(final, ctx, disarm, ErrWindow)
		}
		err = d.windows.Step(d.key.Binding, d.key.Target, d.key.Request, frame.Channel, WindowGrantCredit, uint32(n))
		if err != nil {
			return d.failNow(final, ctx, disarm, ErrWindow)
		}
		event.Credit = n
	}
	err = deliver(event)
	if err != nil {
		return d.failNow(final, ctx, disarm, err)
	}
	if frame.Kind == Data {
		err = d.windows.Step(d.key.Binding, d.key.Target, d.key.Request, frame.Channel, WindowReleaseData, uint32(len(frame.Payload)))
		if err != nil {
			return d.failNow(final, ctx, disarm, ErrWindow)
		}
	}
	err = o.conn.SetReadDeadline(time.Time{})
	if err != nil {
		return d.failNow(final, ctx, disarm, ErrWindow)
	}
	return d.end(final, ctx, disarm, poll)
}

type dataSend2 uint8

const (
	sendData2 dataSend2 = iota + 1
	sendCredit2
	sendEnd2
	sendDrained2
)

func (d *ChannelData2) send(ctx context.Context, channel uint32, kind dataSend2, data []byte, n uint32) error {
	final, err := d.begin(ctx, false)
	if err != nil {
		return err
	}
	if d.sequence == ^uint64(0) {
		d.busy = false
		d.fail()
		return ErrWindow
	}
	dir, _, ok := d.windows.lane(channel)
	if !ok {
		d.busy = false
		d.fail()
		return ErrWindow
	}
	var action WindowAction
	var amount uint32
	var payload []byte
	switch kind {
	case sendData2:
		if dir != WindowSend || len(data) == 0 || len(data) > MaxData {
			d.busy = false
			d.fail()
			return ErrWindow
		}
		action, amount, payload = WindowPrepareData, uint32(len(data)), data
	case sendCredit2:
		if dir != WindowReceive || n == 0 || n > MaxChannelWindow {
			d.busy = false
			d.fail()
			return ErrWindow
		}
		credit, err := EncodeCredit2(uint64(n))
		if err != nil {
			d.busy = false
			d.fail()
			return ErrWindow
		}
		action, amount, payload = WindowPrepareCredit, n, credit[:]
	case sendEnd2:
		if dir != WindowSend || len(data) != 0 || n != 0 {
			d.busy = false
			d.fail()
			return ErrWindow
		}
		action = WindowPrepareEnd
	case sendDrained2:
		if dir != WindowReceive || len(data) != 0 || n != 0 {
			d.busy = false
			d.fail()
			return ErrWindow
		}
		action = WindowPrepareDrained
	default:
		d.busy = false
		d.fail()
		return ErrWindow
	}
	err = d.windows.Step(d.key.Binding, d.key.Target, d.key.Request, channel, action, amount)
	if err != nil {
		d.busy = false
		d.fail()
		return ErrWindow
	}
	wireKind := Data
	length := len(data)
	switch kind {
	case sendCredit2:
		wireKind, length = Credit2, 8
	case sendEnd2:
		wireKind, length = End, 0
	case sendDrained2:
		wireKind, length = Drained2, 0
	}
	header, err := EncodeHeader2(Header{Kind: wireKind, Length: uint32(length), Channel: channel, Request: d.key.Request, Sequence: d.sequence})
	if err != nil {
		d.busy = false
		d.fail()
		return ErrWindow
	}
	o := d.session.owner
	callbackDone := make(chan struct{})
	stop := context.AfterFunc(ctx, func() { o.raw.Close(); close(callbackDone) })
	disarmed := false
	disarm := func() {
		if !disarmed {
			disarmed = true
			if !stop() {
				<-callbackDone
			}
		}
	}
	err = o.conn.SetWriteDeadline(final)
	if err != nil {
		return d.failNow(final, ctx, disarm, ErrWindow)
	}
	frame := make([]byte, 0, HeaderSize+len(payload))
	frame = append(frame, header[:]...)
	frame = append(frame, payload...)
	if writeControl(o.conn, frame) != nil {
		return d.failNow(final, ctx, disarm, ErrWindow)
	}
	d.sequence++
	d.session.sequence = d.sequence
	commit := WindowCommitWrite
	if kind == sendCredit2 {
		commit = WindowCommitCredit
	} else if kind == sendDrained2 {
		commit = WindowCommitDrained
	}
	err = d.windows.Step(d.key.Binding, d.key.Target, d.key.Request, channel, commit, 0)
	if err != nil {
		return d.failNow(final, ctx, disarm, ErrWindow)
	}
	err = o.conn.SetWriteDeadline(time.Time{})
	if err != nil {
		return d.failNow(final, ctx, disarm, ErrWindow)
	}
	return d.end(final, ctx, disarm, false)
}

// SendData writes one bounded Data frame for a local Send lane using currently
// granted credit. Only a complete error-free write commits the credit/sequence.
func (d *ChannelData2) SendData(ctx context.Context, channel uint32, data []byte) error {
	return d.send(ctx, channel, sendData2, data, 0)
}

// GrantCredit writes one bounded Credit frame for a local Receive lane.
func (d *ChannelData2) GrantCredit(ctx context.Context, channel uint32, n uint32) error {
	return d.send(ctx, channel, sendCredit2, nil, n)
}

// SendEnd writes byte EOF for a local Send lane; it is not operation completion.
func (d *ChannelData2) SendEnd(ctx context.Context, channel uint32) error {
	return d.send(ctx, channel, sendEnd2, nil, 0)
}

// SendDrained writes the receive-side drained acknowledgement only after all
// bytes were delivered and EOF was received. It is not process/resource cleanup.
func (d *ChannelData2) SendDrained(ctx context.Context, channel uint32) error {
	return d.send(ctx, channel, sendDrained2, nil, 0)
}
