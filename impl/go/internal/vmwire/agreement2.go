package vmwire

// AdmissionAgreement2 is the immutable complementary agreement one accepted
// admission produces identically at both endpoints: the exact operation
// reference association plus the local-direction lane plan of the owning TLS
// role. It is derived only from privately retained canonical request bytes
// and the privately negotiated budget, never from reply fields, and exists
// only after the full-write (server) or verified full-read (client) peer
// confirmation of the reply. It is a transport admission record: no resource
// lease, dispatch authority, byte I/O or cleanup proof is implied.
type AdmissionAgreement2 struct {
	key       ChannelKey
	operation Operation
	lanes     []WindowChannel
}

// newAgreement2 derives the local-perspective agreement for an accepted
// admission. lanes are the already validated immutable local-direction plan
// (nil for non-exec operations); they are copied so later mutation of the
// caller's slice cannot affect the agreement.
func newAgreement2(ref RequestReference2, lanes []WindowChannel) *AdmissionAgreement2 {
	if !ref.valid() {
		return nil
	}
	a := &AdmissionAgreement2{key: ref.Key, operation: ref.Operation}
	if len(lanes) != 0 {
		a.lanes = append([]WindowChannel(nil), lanes...)
	}
	return a
}

// Key returns the exact binding/target/request association.
func (a *AdmissionAgreement2) Key() ChannelKey {
	if a == nil {
		return ChannelKey{}
	}
	return a.key
}

// Operation returns the admitted operation kind.
func (a *AdmissionAgreement2) Operation() Operation {
	if a == nil {
		return 0
	}
	return a.operation
}

// Lanes returns an independent copy of the immutable local-direction lane
// plan (nil for non-exec admissions). It never aliases the ledger's plan.
func (a *AdmissionAgreement2) Lanes() []WindowChannel {
	if a == nil || len(a.lanes) == 0 {
		return nil
	}
	return append([]WindowChannel(nil), a.lanes...)
}

// ClientAdmissionRecord2 is one immutable entry of the client's
// outstanding-admission/reply replay registry: every wire request the client
// committed, its exact operation reference and the reply decision bound to it
// by the whole-reference check. Order is the strictly increasing request-ID
// order; the registry is the client's only outstanding/reply tracking, so a
// replayed or stale reply can never bind a newer request.
type ClientAdmissionRecord2 struct {
	Request   uint64
	Reference RequestReference2
	Decision  AdmissionDecision2
	agreement *AdmissionAgreement2
}

// Agreement returns the immutable agreement of an accepted record, or nil
// for a refused admission.
func (r ClientAdmissionRecord2) Agreement() *AdmissionAgreement2 { return r.agreement }

// ServerAdmissionRecord2 is the server's symmetric immutable admission
// record: the retained reference and committed decision of one receipt,
// including the consumed policy refusal that reserved no plan.
type ServerAdmissionRecord2 struct {
	Request   uint64
	Reference RequestReference2
	Decision  AdmissionDecision2
	agreement *AdmissionAgreement2
}

// Agreement returns the immutable agreement of an accepted record, or nil
// for a refused admission.
func (r ServerAdmissionRecord2) Agreement() *AdmissionAgreement2 { return r.agreement }
