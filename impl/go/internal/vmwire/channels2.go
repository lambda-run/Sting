package vmwire

// ChannelSession2 holds one authenticated v2 stream and exactly one admission
// ledger, using the private negotiated profile. It exposes no raw I/O, request
// dispatcher, payload buffers or release/reuse API. Methods require serialization;
// callers must relinquish ALL ready-stream aliases on successful construction.
type ChannelSession2 struct {
	self      *ChannelSession2
	owner     *readyOwnership2
	admission *ChannelAdmission
	sequence  uint64
	closed    bool
}

// NewChannelSession2 consumes readiness only on success, clearing stream. Failure
// leaves it untouched/open. Copies share the original one-use token and cannot
// mint another session. The binding/role must be current trusted local inputs;
// this supplies transport association, not a current target/resource lease.
func NewChannelSession2(stream *ReadyStream2, binding Binding, server bool) (*ChannelSession2, error) {
	o, err := stream.inspect(binding, server)
	if err != nil {
		return nil, ErrWindow
	}
	a, err := NewChannelAdmission(o.binding, o.agreement.ChannelBudget)
	if err != nil {
		return nil, ErrWindow
	}
	o, err = stream.take(binding, server)
	if err != nil {
		return nil, ErrWindow
	}
	s := &ChannelSession2{owner: o, admission: a, sequence: stream.NextSequence}
	s.self = s
	*stream = ReadyStream2{}
	return s, nil
}

func (s *ChannelSession2) owned() bool { return s != nil && s.self == s }
func (s *ChannelSession2) live() bool  { return s.owned() && !s.closed }

func (s *ChannelSession2) Reserve(key ChannelKey, channels []WindowChannel) error {
	if !s.live() {
		return ErrWindow
	}
	return s.admission.Reserve(key, channels)
}

// Step errors abort every plan and close the transport; close_notify is
// attempted under a bounded grace timer before the raw close. This fences
// local accounting, not remote operation cleanup.
func (s *ChannelSession2) Step(key ChannelKey, channel uint32, action WindowAction, n uint32) error {
	if !s.live() {
		return ErrWindow
	}
	if s.admission.Step(key, channel, action, n) != nil {
		s.Close()
		return ErrWindow
	}
	return nil
}

func (s *ChannelSession2) Usage() (AdmissionUsage, error) {
	if !s.owned() {
		return AdmissionUsage{}, ErrWindow
	}
	return s.admission.Usage()
}

func (s *ChannelSession2) LocallyEnded(key ChannelKey) bool {
	return s.live() && s.admission.LocallyEnded(key)
}
func (s *ChannelSession2) ChannelsSettled(key ChannelKey) bool {
	return s.live() && s.admission.ChannelsSettled(key)
}

// Close is idempotent on a live owner and retains failed reservation snapshots.
// It proves no VM/resource cleanup and sends no remote drain acknowledgement.
func (s *ChannelSession2) Close() error {
	if !s.owned() {
		return ErrWindow
	}
	if s.closed {
		return nil
	}
	s.closed = true
	s.admission.Abort()
	s.owner.decoder.decoder.failed = true
	/* Close the TLS conn (not the raw socket) so a healthy teardown emits
	 * close_notify: a bare raw.Close() leaves OpenSSL reporting the conn as
	 * truncated (unexpected eof) even though the queued ciphertext arrived.
	 * On a fenced/broken peer the close_notify write fails fast and the raw
	 * close still fences the transport, so error fencing is preserved. */
	return s.owner.closeConn()
}
