package vmwire

import "errors"

// MaxChannelWindow is an accounting ceiling, not an allocation request.
const MaxChannelWindow = 1 << 20

var ErrWindow = errors.New("vmwire: invalid channel receive window")

// ErrIdle reports a clean receive-deadline expiry with no frame consumed: the
// owner survives and the caller may retry. It is never a protocol fault.
var ErrIdle = errors.New("vmwire: channel receive idle")

// ReceiveWindow accounts for one already-authorized, unidirectional channel.
// It stores no bytes and grants no channel/request authority. The future channel
// owner must bind it to one live request and serialize all access; do not copy it.
// No v1 frame kind encodes credit and no existing transport uses this helper.
type ReceiveWindow struct {
	limit, credit, buffered, pending uint32
	ended, failed                    bool
	draining, drained                bool
}

func NewReceiveWindow(limit uint32) (*ReceiveWindow, error) {
	if limit == 0 || limit > MaxChannelWindow {
		return nil, ErrWindow
	}
	return &ReceiveWindow{limit: limit}, nil
}

func (w *ReceiveWindow) reject() error {
	if w != nil {
		w.failed = true
	}
	return ErrWindow
}

func (w *ReceiveWindow) valid() bool {
	return w != nil && !w.failed && w.limit != 0 && w.limit <= MaxChannelWindow
}

// Prepare stages one credit grant. Its bytes count against capacity immediately,
// but cannot authorize incoming data until Commit after the full frame write.
func (w *ReceiveWindow) Prepare(n uint32) error {
	if !w.valid() || w.ended || w.pending != 0 || n == 0 || n > w.limit-w.credit-w.buffered {
		return w.reject()
	}
	w.pending = n
	return nil
}

// Commit publishes the entire staged grant; never call on partial/ambiguous
// writes. If peer EOF crossed the write, discard that now-useless credit.
func (w *ReceiveWindow) Commit() error {
	if !w.valid() || w.pending == 0 {
		return w.reject()
	}
	if !w.ended {
		w.credit += w.pending
	}
	w.pending = 0
	return nil
}

// Accept reserves a whole validated data frame before allocation/read/delivery.
// The owner must retain that reservation until delivery, or abort on I/O error.
func (w *ReceiveWindow) Accept(n uint32) error {
	if !w.valid() || w.ended || n == 0 || n > MaxData || n > w.credit {
		return w.reject()
	}
	w.credit -= n
	w.buffered += n
	return nil
}

// Release follows actual consumer delivery, not receipt, parsing or enqueueing.
// It frees capacity but does not implicitly publish new credit.
func (w *ReceiveWindow) Release(n uint32) error {
	if !w.valid() || n == 0 || n > w.buffered {
		return w.reject()
	}
	w.buffered -= n
	return nil
}

// End records peer byte EOF, not operation completion. Buffered bytes and any
// already-staged outgoing grant must still settle. Repeated EOF is a violation.
func (w *ReceiveWindow) End() error {
	if !w.valid() || w.ended {
		return w.reject()
	}
	w.ended, w.credit = true, 0
	return nil
}

// Abort fences all later operations; it is not remote cancellation acknowledgement.
func (w *ReceiveWindow) Abort() {
	if w != nil {
		w.failed = true
	}
}

func (w *ReceiveWindow) Settled() bool {
	return w.valid() && w.ended && w.pending == 0 && w.buffered == 0
}

// PrepareDrained stages one acknowledgement only after byte settlement. It does
// not report a full write or peer receipt; ambiguous writes require Abort.
func (w *ReceiveWindow) PrepareDrained() error {
	if !w.Settled() || w.draining || w.drained {
		return w.reject()
	}
	w.draining = true
	return nil
}

func (w *ReceiveWindow) CommitDrained() error {
	if !w.valid() || !w.draining {
		return w.reject()
	}
	w.draining, w.drained = false, true
	return nil
}

// DrainedWritten is local acknowledgement full-write evidence, not peer receipt
// or operation/resource completion. Settled alone does not establish this state.
func (w *ReceiveWindow) DrainedWritten() bool { return w.valid() && w.drained }

// SendWindow reserves peer credit for at most one data frame or EOF write.
// It stores no bytes and establishes no authority or remote acknowledgement.
// Bind externally to one live channel, serialize access and do not copy state.
type SendWindow struct {
	limit, credit, pending uint32
	ending, ended, failed  bool
	drained                bool
}

func NewSendWindow(limit uint32) (*SendWindow, error) {
	if limit == 0 || limit > MaxChannelWindow {
		return nil, ErrWindow
	}
	return &SendWindow{limit: limit}, nil
}

func (w *SendWindow) valid() bool {
	return w != nil && !w.failed && w.limit != 0 && w.limit <= MaxChannelWindow
}

func (w *SendWindow) reject() error {
	if w != nil {
		w.failed = true
	}
	return ErrWindow
}

// Grant accepts one validated peer grant, bounded including reserved data.
// Grants crossing a local EOF remain bounded and accounted but cannot authorize
// more writes. Do not retire/reuse channel identity merely because EOF wrote.
func (w *SendWindow) Grant(n uint32) error {
	if !w.valid() || w.drained || n == 0 || n > w.limit-w.credit-w.pending {
		return w.reject()
	}
	w.credit += n
	return nil
}

func (w *SendWindow) Prepare(n uint32) error {
	if !w.valid() || w.ended || w.ending || w.pending != 0 || n == 0 || n > MaxData || n > w.credit {
		return w.reject()
	}
	w.credit -= n
	w.pending = n
	return nil
}

// PrepareEnd stages EOF only after the preceding data frame fully committed.
// EOF itself uses no byte credit; it still requires a full frame-write commit.
func (w *SendWindow) PrepareEnd() error {
	if !w.valid() || w.ended || w.ending || w.pending != 0 {
		return w.reject()
	}
	w.ending = true
	return nil
}

func (w *SendWindow) Commit() error {
	if !w.valid() || w.pending == 0 && !w.ending {
		return w.reject()
	}
	if w.ending {
		w.ending, w.ended = false, true
	}
	w.pending = 0
	return nil
}

// EndWritten is only local EOF full-write evidence, not peer drain/acknowledgement.
func (w *SendWindow) EndWritten() bool { return w.valid() && w.ended }

// AcceptDrained records one exactly associated peer claim only after local EOF
// fully committed. It is not independently proven peer delivery or VM cleanup.
func (w *SendWindow) AcceptDrained() error {
	if !w.valid() || !w.ended || w.drained {
		return w.reject()
	}
	w.drained = true
	return nil
}

func (w *SendWindow) PeerDrained() bool { return w.valid() && w.drained }

// Abort fences partial/ambiguous writes; no reservation can be refunded/retried.
func (w *SendWindow) Abort() {
	if w != nil {
		w.failed = true
	}
}
