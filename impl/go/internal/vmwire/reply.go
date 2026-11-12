package vmwire

import (
	"encoding/binary"
	"errors"
	"math"
)

const ReplySize = 128
const MaxDiffFiles = 1000000

type ReplyPhase uint8
type ReplyOutcome uint8
type Termination uint8

const (
	ReplyAccepted ReplyPhase = 1 + iota
	ReplyCompleted
)
const (
	ReplySuccess ReplyOutcome = 1 + iota
	ReplyRejected
	ReplyFailed
	ReplyCancelled
)
const (
	Exited Termination = 1 + iota
	Signaled
)

var ErrReply = errors.New("vmwire: invalid or unsupported broker reply")

// BrokerReply is a claim, not evidence of enforcement, cleanup or judge success.
// Accepted has no outcome/result. Completed Success for exec means a reaped
// guest process, even for a nonzero exit code. Signals use Linux numbers only.
type BrokerReply struct {
	Binding
	Target       [16]byte
	Operation    Operation
	Phase        ReplyPhase
	Outcome      ReplyOutcome
	Termination  Termination
	ExitCode     uint8
	Signal       uint16
	Manifest     [32]byte
	Files, Bytes uint64
}

// ReplyExpectation is the locally owned outstanding request, not peer fields.
// File/byte budgets apply to successful diff results; zero grants only zero.
// This pure association check does not track reply phase/replay or resolve a
// manifest into an authorized lease. Continuous stream/lifecycle owners must.
type ReplyExpectation struct {
	Binding
	Target             [16]byte
	Operation          Operation
	Request            uint64
	MaxFiles, MaxBytes uint64
}

func (r BrokerReply) valid() bool {
	if !r.Binding.valid() || !nonzero(r.Target[:]) || r.Operation < CreateSandbox || r.Operation > ManageEnv {
		return false
	}
	empty := r.Termination == 0 && r.ExitCode == 0 && r.Signal == 0 && !nonzero(r.Manifest[:]) && r.Files == 0 && r.Bytes == 0
	if r.Phase == ReplyAccepted {
		return r.Outcome == 0 && empty
	}
	if r.Phase != ReplyCompleted || r.Outcome < ReplySuccess || r.Outcome > ReplyCancelled {
		return false
	}
	if r.Outcome != ReplySuccess {
		return empty
	}
	switch r.Operation {
	case CreateSandbox, DestroySandbox, CommitSandbox, LoadSandbox:
		return empty
	case ExecSandbox:
		return !nonzero(r.Manifest[:]) && r.Files == 0 && r.Bytes == 0 &&
			((r.Termination == Exited && r.Signal == 0) || (r.Termination == Signaled && r.ExitCode == 0 && r.Signal >= 1 && r.Signal <= 64))
	case DiffSandbox, ListEnvs, ManageEnv:
		return r.Termination == 0 && r.ExitCode == 0 && r.Signal == 0 && nonzero(r.Manifest[:]) && r.Files <= MaxDiffFiles && r.Bytes <= math.MaxInt64 && (r.Files != 0 || r.Bytes == 0)
	}
	return false
}

func (r BrokerReply) MarshalBinary() ([]byte, error) {
	if !r.valid() {
		return nil, ErrReply
	}
	p := make([]byte, ReplySize)
	p[0], p[1], p[2], p[3] = 1, byte(r.Operation), byte(r.Phase), byte(r.Outcome)
	copy(p[8:24], r.Session[:])
	copy(p[24:40], r.Incarnation[:])
	copy(p[40:56], r.Target[:])
	p[64], p[65] = byte(r.Termination), r.ExitCode
	binary.BigEndian.PutUint16(p[66:68], r.Signal)
	copy(p[72:104], r.Manifest[:])
	binary.BigEndian.PutUint64(p[104:112], r.Files)
	binary.BigEndian.PutUint64(p[112:120], r.Bytes)
	return p, nil
}

func DecodeReply(p []byte) (BrokerReply, error) {
	if len(p) != ReplySize || p[0] != 1 || nonzero(p[4:8]) || nonzero(p[56:64]) || nonzero(p[68:72]) || nonzero(p[120:128]) {
		return BrokerReply{}, ErrReply
	}
	r := BrokerReply{Operation: Operation(p[1]), Phase: ReplyPhase(p[2]), Outcome: ReplyOutcome(p[3]),
		Termination: Termination(p[64]), ExitCode: p[65], Signal: binary.BigEndian.Uint16(p[66:68]),
		Files: binary.BigEndian.Uint64(p[104:112]), Bytes: binary.BigEndian.Uint64(p[112:120])}
	copy(r.Session[:], p[8:24])
	copy(r.Incarnation[:], p[24:40])
	copy(r.Target[:], p[40:56])
	copy(r.Manifest[:], p[72:104])
	if !r.valid() {
		return BrokerReply{}, ErrReply
	}
	return r, nil
}

func CheckReplyHeader(h Header) error {
	if !h.valid() || h.Kind != Reply || h.Length != ReplySize {
		return ErrReply
	}
	return nil
}

func DecodeReplyFrame(h Header, p []byte, expected ReplyExpectation) (BrokerReply, error) {
	if CheckReplyHeader(h) != nil || expected.Request == 0 || h.Request != expected.Request ||
		!expected.Binding.valid() || !nonzero(expected.Target[:]) || expected.Operation < CreateSandbox || expected.Operation > ManageEnv ||
		expected.MaxFiles > MaxDiffFiles || expected.MaxBytes > math.MaxInt64 {
		return BrokerReply{}, ErrReply
	}
	r, err := DecodeReply(p)
	if err != nil || r.Binding != expected.Binding || r.Target != expected.Target || r.Operation != expected.Operation ||
		r.Files > expected.MaxFiles || r.Bytes > expected.MaxBytes {
		return BrokerReply{}, ErrReply
	}
	return r, nil
}
