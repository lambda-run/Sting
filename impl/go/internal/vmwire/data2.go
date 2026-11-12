package vmwire

import (
	"context"
	"errors"
	"fmt"
	"time"
)

const DataTimeout = 5 * time.Second

// writeFence bounds a wedged outbox write: a dead peer must fence, but a
// busy relay may legitimately stall a burst for far longer than the per-call
// send ctx — 15 minutes rides out congestion while still fencing a peer
// that never drains.
const writeFence = 15 * time.Minute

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
	// Signal carries the payload byte of a channel-0 Signal frame — a
	// guest signal number for the exec's process group.
	Signal uint8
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

// SendCredit returns the committed peer credit available for a data send on
// channel: the bytes the peer has granted and not yet been charged. A caller
// must not send more than this without waiting for a Credit2 grant.
func (d *ChannelData2) SendCredit(channel uint32) (uint32, bool) {
	return d.windows.sendCredit(channel)
}

// RecvWindow returns one receive lane's committed window counters. A consumer
// may grant at most limit−credit−buffered fresh credit without fencing.
func (d *ChannelData2) RecvWindow(channel uint32) (credit, buffered, limit uint32, ok bool) {
	return d.windows.recvWindow(channel)
}

// ReceiveChannels lists the admitted receive-lane channel IDs in plan order.
func (d *ChannelData2) ReceiveChannels() []uint32 { return d.windows.receiveChannels() }

// RecvFlags returns one receive lane's committed end/settle/drain flags:
// ended is the peer's byte EOF, settled is the byte settlement a Drained
// acknowledge requires, drained is the committed local Drained full write.
// A driver must consult these rather than End events seen by its own
// callback — any serialized receive can consume the End frame, so only the
// ledger's flags are authoritative.
func (d *ChannelData2) RecvFlags(channel uint32) (ended, settled, drained, ok bool) {
	return d.windows.recvFlags(channel)
}

func (d *ChannelData2) owned() bool { return d != nil && d.self == d }
func (d *ChannelData2) live() bool  { return d.owned() && !d.closed && d.session != nil }

// stashTerminalReply drains queued plaintext for a terminal reply before
// the owner fences: a send racing the peer's post-reply close must not
// bury a reply the session reader already pulled off the wire. Any frame
// is accepted on the way to the reply; only Reply is kept.
func (d *ChannelData2) stashTerminalReply() {
	if d.session == nil || d.session.owner == nil {
		return
	}
	o := d.session.owner
	for {
		readable, err := o.reader.waitReadable(context.Background(), time.Now())
		if err != nil || !readable {
			return
		}
		// Never block: a partial frame at the tail just ends the drain.
		o.reader.setDeadline(time.Now())
		frame, err := o.decoder.decoder.readFrameVersion(DecodeHeader2, func(Header) error {
			return nil
		})
		if err != nil {
			return
		}
		if frame.Channel == 0 && frame.Kind == Reply {
			o.stash(frame)
		}
	}
}

func (d *ChannelData2) fail() {
	if d == nil {
		return
	}
	d.stashTerminalReply()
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
// ReplyStashed reports a terminal reply already queued on the session by
// the data-phase receive loop — a dispatch failure owes ReplyFailed
// before settlement, and the reply exchange still owns reading it. The
// stash is pure buffered state: it stays readable after the owner fences,
// since a send that races the peer's post-reply close can fence the owner
// with the reply already consumed.
func (d *ChannelData2) ReplyStashed() bool {
	if d == nil || d.session == nil || d.session.owner == nil {
		return false
	}
	for _, f := range d.session.owner.pendv {
		if f.Header.Kind == Reply && f.Header.Request == d.key.Request {
			return true
		}
	}
	return false
}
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
	if err := ctx.Err(); err != nil {
		// A routine poll-interval expiry is idle; a real cancel or a non-poll
		// ctx error fences via ErrWindow without consuming the owner.
		if idle && errors.Is(err, context.DeadlineExceeded) {
			return time.Time{}, ErrIdle
		}
		return time.Time{}, ErrWindow
	}
	if !time.Now().Before(deadline) {
		// The computed idle deadline already passed for a poll — routine idle,
		// never a transport fence. A real (non-poll) expiry still fences.
		if idle {
			return time.Time{}, ErrIdle
		}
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
	if poll && (ctx.Err() != nil || !now.Before(final)) {
		// A poll-context expiry is routine: the frame was delivered whole
		// and the transport stays live for the next poll. The ε-narrowed
		// read deadline (final) can pass a beat before ctx.Err() latches,
		// so either signal counts as the routine poll bound.
		return nil
	}
	if ctx.Err() != nil {
		d.fail()
		return ctx.Err()
	}
	if !final.IsZero() && !now.Before(final) {
		d.fail()
		return context.DeadlineExceeded
	}
	return nil
}

func (d *ChannelData2) failNow(final time.Time, ctx context.Context, disarm func(), err error) error {
	disarm()
	idle := d.idle
	d.busy = false
	d.idle = false
	// A poll-bounded receive treats its own deadline as routine idle even
	// when it fires mid-frame — mirroring begin/end — never fencing the
	// owner on a deadline the caller set just to interleave other work.
	if idle && (ctx.Err() != nil || !time.Now().Before(final)) {
		return ErrIdle
	}
	d.fail()
	if ctx.Err() != nil {
		return ctx.Err()
	}
	if !time.Now().Before(final) {
		return context.DeadlineExceeded
	}
	return err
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
	stop := context.AfterFunc(ctx, func() {
		// A strict receive's cancel closes the transport; a poll's ctx is
		// bounded by the raw-fd wait below, which must never put a deadline
		// on the TLS conn — a mid-record expiry poisons it permanently.
		if !poll {
			o.raw.Close()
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
	if poll {
		// Idle checks run over the session's stream queue, never the
		// socket: plaintext already drained into TLS buffers is invisible
		// to fd polling, and a short deadline on tls.Conn poisons it.
		readable, rerr := o.reader.waitReadable(ctx, final)
		if rerr != nil {
			// A routine poll-interval expiry is idle; a real cancel fences.
			if errors.Is(rerr, context.DeadlineExceeded) {
				disarm()
				d.busy = false
				d.idle = false
				return ErrIdle
			}
			return d.failNow(final, ctx, disarm, rerr)
		}
		if !readable {
			disarm()
			d.busy = false
			d.idle = false
			return ErrIdle
		}
		final = time.Now().Add(DataTimeout)
	}
	o.reader.setDeadline(final)
	var frame Frame
	for {
		frame, err = o.decoder.decoder.readFrameVersion(DecodeHeader2, func(h Header) error {
			if h.Request != d.key.Request {
				return ErrWindow
			}
			if h.Channel == 0 {
				// Channel-0 control frames belong to the reply exchange
				// (and to exec signalling), not a data lane — only a whole
				// Reply or a one-byte Signal may pass; any other
				// control-lane shape is a protocol fault.
				if h.Kind == Reply && h.Length == ReplySize ||
					h.Kind == Signal && h.Length == 1 {
					return nil
				}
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
				if dir != WindowSend || h.Length != 0 {
					return ErrWindow
				}
				return d.windows.Step(d.key.Binding, d.key.Target, d.key.Request, h.Channel, WindowAcceptDrained, 0)
			default:
				return ErrWindow
			}
		})
		if err == nil && frame.Channel == 0 {
			if frame.Kind == Signal {
				// An inbound signal request is one received frame like
				// any other — deliver it and end this receive; unlike a
				// stashed Reply it is not terminal for the data phase.
				if derr := deliver(ChannelEvent2{Kind: Signal, Channel: 0, Signal: frame.Payload[0]}); derr != nil {
					return d.failNow(final, ctx, disarm, derr)
				}
				o.reader.setDeadline(time.Time{})
				return d.end(final, ctx, disarm, poll)
			}
			// A control-lane frame the reply exchange owns — queue it and
			// keep reading rather than delivering it to a lane deliver.
			o.stash(frame)
			if frame.Kind == Reply {
				// A terminal reply ends the data phase before settlement
				// (a dispatch failure owes ReplyFailed, not channel
				// traffic): surface it so the pump stops draining dead
				// lanes — reading on would only see the transport's end.
				if derr := deliver(ChannelEvent2{Kind: Reply, Channel: 0}); derr != nil {
					return d.failNow(final, ctx, disarm, derr)
				}
				o.reader.setDeadline(time.Time{})
				return d.end(final, ctx, disarm, poll)
			}
			continue
		}
		break
	}
	if err != nil {
		if errors.Is(err, ErrIdle) && d.idle {
			disarm()
			d.busy = false
			d.idle = false
			return ErrIdle
		}
		// Inbound faults still fence as ErrWindow, but keep the wrapped
		// cause in the message: a bare "invalid channel receive window"
		// hides whether the peer sent a bad frame or simply went away,
		// and the distinction is the whole diagnosis on a wedge.
		if !errors.Is(err, ErrWindow) {
			err = fmt.Errorf("%w: %v", ErrWindow, err)
		}
		return d.failNow(final, ctx, disarm, err)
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
			return d.failNow(final, ctx, disarm, err)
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
			return d.failNow(final, ctx, disarm, err)
		}
	}
	o.reader.setDeadline(time.Time{})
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
	/* No SetWriteDeadline on *tls.Conn: a deadline firing mid-write emits a
	 * partial ciphertext record and latches a permanent conn error — the
	 * client then decodes a corrupt record and alerts decode_error. The ctx
	 * AfterFunc (o.raw.Close) already fences a dead peer. */
	frame := make([]byte, 0, HeaderSize+len(payload))
	frame = append(frame, header[:]...)
	frame = append(frame, payload...)
	if werr := o.sendControl(ctx, time.Now().Add(writeFence), frame); werr != nil {
		if errors.Is(werr, ErrQueueFull) {
			/* The outbox is full: roll back the staged window op and let the
			 * caller drain inbound work before retrying. This is backpressure,
			 * not a fence — fencing here would turn ordinary congestion into
			 * conn death. */
			d.windows.unstage(channel)
			disarm()
			d.busy = false
			d.idle = false
			return ErrQueueFull
		}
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
	// A completed send is not fenced by the channel cap: the frame wrote
	// fully, so a slow-but-live peer must not cost the owner its session.
	return d.end(time.Time{}, ctx, disarm, false)
}

// SendData writes one bounded Data frame for a local Send lane using currently
// granted credit. Staging commits once the frame is queued to the outbox —
// an unqueued send (ErrQueueFull) refunds the lane instead of fencing it.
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

// SendOutcome writes one Completed reply frame bound to this plan's request
// association without requiring whole-plan settlement. It is the terminal
// outcome for an exec whose dispatch failed before channel settlement: the
// peer is owed an outcome instead of an abrupt transport loss. The write is
// bounded by the caller ctx; the caller still fences the
// owner afterwards — a returned error only means the outcome could not be
// written, not that the exec's failure is unresolved.
func (d *ChannelData2) SendOutcome(ctx context.Context, reply BrokerReply) error {
	if !d.live() || ctx == nil || reply.Phase != ReplyCompleted ||
		reply.Binding != d.key.Binding || reply.Target != d.key.Target {
		return ErrWindow
	}
	payload, err := reply.MarshalBinary()
	if err != nil {
		return ErrWindow
	}
	return sendSessionFrame(ctx, d.session, d.sequence, Reply, d.key.Request, payload)
}

// SendSignal writes a channel-0 Signal frame asking the broker to deliver a
// guest signal to the exec's process group. Unlike SendOutcome it commits the
// sequence it consumes: the frame rides mid-flight next to lane traffic, and
// the peer's continuous-sequence check admits one frame per sequence number.
func (d *ChannelData2) SendSignal(ctx context.Context, sig uint8) error {
	final, err := d.begin(ctx, false)
	if err != nil {
		return err
	}
	if sig == 0 || d.sequence == ^uint64(0) {
		d.busy = false
		d.fail()
		return ErrWindow
	}
	if err := sendSessionFrame(ctx, d.session, d.sequence, Signal, d.key.Request, []byte{sig}); err != nil {
		return d.failNow(final, ctx, func() {}, ErrWindow)
	}
	d.sequence++
	d.session.sequence = d.sequence
	return d.end(final, ctx, func() {}, false)
}

// SendOutcome writes one Completed reply frame bound to request on a session
// whose exec plan never reached the channel-data owner (dispatch failed before
// NewChannelData2). Same contract as ChannelData2.SendOutcome.
func (s *ChannelSession2) SendOutcome(ctx context.Context, request uint64, reply BrokerReply) error {
	if !s.live() || ctx == nil || reply.Phase != ReplyCompleted ||
		reply.Binding != s.admission.binding {
		return ErrWindow
	}
	payload, err := reply.MarshalBinary()
	if err != nil {
		return ErrWindow
	}
	return sendSessionFrame(ctx, s, s.sequence, Reply, request, payload)
}

// sendSessionFrame performs one bounded whole-frame write on the session's
// transport with the same deadline/cancellation discipline as the channel
// send path, without stepping any window or committing the sequence: the
// frame is a terminal outcome, not a channel operation.
func sendSessionFrame(parent context.Context, s *ChannelSession2, sequence uint64, kind Kind, request uint64, payload []byte) error {
	header, err := EncodeHeader2(Header{Kind: kind, Length: uint32(len(payload)), Request: request, Sequence: sequence})
	if err != nil {
		return ErrWindow
	}
	o := s.owner
	/* Bound by the caller's op deadline, not a fixed data fence: a client may
	 * legitimately take longer than DataTimeout to start reading the reply,
	 * and a deadline firing mid-write emits a partial record that poisons
	 * the conn. */
	ctx := parent
	if ctx.Err() != nil {
		return ctx.Err()
	}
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
	defer disarm()
	frame := append(header[:], payload...)
	if o.sendControlSync(ctx, frame) != nil {
		return ErrWindow
	}
	return nil
}
