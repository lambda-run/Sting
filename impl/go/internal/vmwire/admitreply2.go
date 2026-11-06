package vmwire

import (
	"crypto/sha256"
	"encoding/binary"
)

const AdmissionReplySize2 = 112
const requestReferenceDomain2 = "sting-vmwire/2/operation-reference\x00"

type AdmissionDecision2 uint8

const (
	AdmissionAccept2 AdmissionDecision2 = 1 + iota
	AdmissionRefuse2
)

// RequestReference2 is a value snapshot, not authenticated provenance or authority.
// Digest commits to the whole canonical envelope under a version-specific domain.
// Expectations must come from the locally owned immutable outstanding request.
type RequestReference2 struct {
	Key       ChannelKey
	Operation Operation
	Digest    [32]byte
}

func (r RequestReference2) valid() bool {
	return r.Key.Binding.valid() && nonzero(r.Key.Target[:]) && r.Key.Request != 0 && r.Operation >= CreateSandbox && r.Operation <= DiffSandbox
}

func ReferenceRequest2(payload []byte) (RequestReference2, error) {
	r, err := DecodeRequest2(payload)
	if err != nil {
		return RequestReference2{}, ErrRequest
	}
	// DecodeRequest2 accepts only canonical bytes; do not reserialize mutable
	// decoded state, hash a plan alone, or include direction-local frame sequences.
	h := sha256.New()
	h.Write([]byte(requestReferenceDomain2))
	var length [4]byte
	binary.BigEndian.PutUint32(length[:], uint32(len(payload)))
	h.Write(length[:])
	h.Write(payload)
	ref := RequestReference2{Key: ChannelKey{Binding: r.Operation.Binding, Target: r.Operation.Target, Request: r.Request}, Operation: r.Operation.Operation}
	copy(ref.Digest[:], h.Sum(nil))
	return ref, nil
}

// AdmissionReply2 claims acceptance/refusal of exact operation bytes. It is NOT
// completion, credit, peer-processing proof or a resource/lease cleanup result.
// This pure codec has no phase/replay state and enables no dispatch or exec.
type AdmissionReply2 struct {
	Reference RequestReference2
	Decision  AdmissionDecision2
}

func (r AdmissionReply2) valid() bool {
	return r.Reference.valid() && (r.Decision == AdmissionAccept2 || r.Decision == AdmissionRefuse2)
}

func (r AdmissionReply2) Encode() ([AdmissionReplySize2]byte, error) {
	var p [AdmissionReplySize2]byte
	if !r.valid() {
		return p, ErrReply
	}
	p[0], p[1], p[2] = 2, byte(r.Reference.Operation), byte(r.Decision)
	copy(p[8:24], r.Reference.Key.Binding.Session[:])
	copy(p[24:40], r.Reference.Key.Binding.Incarnation[:])
	copy(p[40:56], r.Reference.Key.Target[:])
	binary.BigEndian.PutUint64(p[56:64], r.Reference.Key.Request)
	copy(p[64:96], r.Reference.Digest[:])
	return p, nil
}

func DecodeAdmissionReply2(p []byte) (AdmissionReply2, error) {
	if len(p) != AdmissionReplySize2 || p[0] != 2 || nonzero(p[3:8]) || nonzero(p[96:112]) {
		return AdmissionReply2{}, ErrReply
	}
	r := AdmissionReply2{Decision: AdmissionDecision2(p[2])}
	r.Reference.Operation = Operation(p[1])
	copy(r.Reference.Key.Binding.Session[:], p[8:24])
	copy(r.Reference.Key.Binding.Incarnation[:], p[24:40])
	copy(r.Reference.Key.Target[:], p[40:56])
	r.Reference.Key.Request = binary.BigEndian.Uint64(p[56:64])
	copy(r.Reference.Digest[:], p[64:96])
	if !r.valid() {
		return AdmissionReply2{}, ErrReply
	}
	return r, nil
}

func (r AdmissionReply2) Check(expected RequestReference2) error {
	if !r.valid() || !expected.valid() || r.Reference != expected {
		return ErrReply
	}
	return nil
}

// Header alone has no version/phase provenance. Use only an explicitly v2
// continuous decoder while awaiting an admission reply, never v1/completion.
func CheckAdmissionReplyHeader2(h Header) error {
	if !h.valid() || h.Kind != Reply || h.Length != AdmissionReplySize2 {
		return ErrReply
	}
	return nil
}

func DecodeAdmissionReplyFrame2(h Header, p []byte, expected RequestReference2) (AdmissionReply2, error) {
	if CheckAdmissionReplyHeader2(h) != nil || h.Request != expected.Key.Request || len(p) != AdmissionReplySize2 {
		return AdmissionReply2{}, ErrReply
	}
	r, err := DecodeAdmissionReply2(p)
	if err != nil || r.Check(expected) != nil {
		return AdmissionReply2{}, ErrReply
	}
	return r, nil
}
