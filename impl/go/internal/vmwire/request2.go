package vmwire

import (
	"encoding/binary"
	"fmt"
	"os"
)

const RequestPrefixSize2 = 80
const MaxRequestSize2 = RequestPrefixSize2 + MaxExecBytes + MaxPlanSize2

// BrokerRequest2 binds an explicit v2 operation to its request ID and (exec only)
// exact typed plan. This codec is not a wire acceptance/replay/dispatch owner.
type BrokerRequest2 struct {
	Request   uint64
	Operation BrokerRequest
	Plan      ChannelPlan2
}

func (r BrokerRequest2) planBytes() ([]byte, error) {
	if r.Request == 0 {
		return nil, ErrRequest
	}
	if r.Operation.Operation != ExecSandbox {
		if r.Plan != (ChannelPlan2{}) {
			return nil, ErrRequest
		}
		return nil, nil
	}
	e := r.Operation.Exec
	key := ChannelKey{Binding: r.Operation.Binding, Target: r.Operation.Target, Request: r.Request}
	if e == nil || !r.Plan.valid() || r.Plan.key != key {
		return nil, ErrRequest
	}
	want := uint16(3)
	if e.PTY {
		want = 2
	}
	if r.Plan.count != want {
		return nil, ErrRequest
	}
	for _, lane := range r.Plan.lanes[:r.Plan.count] {
		switch lane.ID {
		case e.Stdin:
			if lane.Direction != WindowSend {
				return nil, ErrRequest
			}
		case e.Stdout:
			if lane.Direction != WindowReceive {
				return nil, ErrRequest
			}
		case e.Stderr:
			if e.PTY || lane.Direction != WindowReceive {
				return nil, ErrRequest
			}
		default:
			return nil, ErrRequest
		}
	}
	return r.Plan.Encode()
}

func (r BrokerRequest2) Encode() ([]byte, error) {
	_, err := r.Operation.bodySize()
	if err != nil {
		return nil, ErrRequest
	}
	plan, err := r.planBytes()
	if err != nil {
		return nil, ErrRequest
	}
	base, err := r.Operation.MarshalBinary()
	if err != nil {
		return nil, ErrRequest
	}
	// Reuse the explicitly shared typed BODY grammar, not a nested v1 payload.
	body := base[RequestPrefixSize:]
	p := make([]byte, RequestPrefixSize2+len(body)+len(plan))
	copy(p[:56], base[:56])
	p[0] = 2
	binary.BigEndian.PutUint64(p[56:64], r.Request)
	binary.BigEndian.PutUint32(p[64:68], uint32(len(plan)))
	copy(p[RequestPrefixSize2:], body)
	copy(p[RequestPrefixSize2+len(body):], plan)
	return p, nil
}

func DecodeRequest2(p []byte) (BrokerRequest2, error) {
	bad := func() (BrokerRequest2, error) { return BrokerRequest2{}, ErrRequest }
	if len(p) < RequestPrefixSize2 || len(p) > MaxRequestSize2 || p[0] != 2 || nonzero(p[2:4]) || nonzero(p[68:80]) {
		fmt.Fprintf(os.Stderr, "DBGdec hdr len=%d ver=%d r24=%v r6880=%v\n", len(p), p[0], nonzero(p[2:4]), nonzero(p[68:80]))
		return bad()
	}
	body, plan := uint64(binary.BigEndian.Uint32(p[4:8])), uint64(binary.BigEndian.Uint32(p[64:68]))
	request := binary.BigEndian.Uint64(p[56:64])
	if request == 0 || body > MaxExecBytes || plan > MaxPlanSize2 || body+plan != uint64(len(p)-RequestPrefixSize2) {
		fmt.Fprintf(os.Stderr, "DBGdec sz req=%d body=%d plan=%d sum=%d want=%d\n", request, body, plan, body+plan, len(p)-RequestPrefixSize2)
		return bad()
	}
	op := BrokerRequest{Operation: Operation(p[1])}
	copy(op.Session[:], p[8:24])
	copy(op.Incarnation[:], p[24:40])
	copy(op.Target[:], p[40:56])
	op, err := decodeRequestBody(op, p[RequestPrefixSize2:RequestPrefixSize2+int(body)])
	if err != nil {
		fmt.Fprintf(os.Stderr, "DBGdec body op=%d err=%v\n", op.Operation, err)
	}
	if err != nil {
		return bad()
	}
	r := BrokerRequest2{Request: request, Operation: op}
	if plan != 0 {
		r.Plan, err = DecodeChannelPlan2(p[RequestPrefixSize2+int(body):])
		if err != nil {
			fmt.Fprintf(os.Stderr, "DBGdec plan err=%v\n", err)
			return bad()
		}
	}
	_, err = r.planBytes()
	if err != nil {
		fmt.Fprintf(os.Stderr, "DBGdec planbytes err=%v\n", err)
		return bad()
	}
	return r, nil
}

func (r BrokerRequest2) Check(policy RequestPolicy, expectedRequest uint64, budget ChannelBudget) error {
	if !budget.valid() {
		fmt.Fprintf(os.Stderr, "DBGchk budget invalid\n")
		return ErrRequest
	}
	if r.Request != expectedRequest {
		fmt.Fprintf(os.Stderr, "DBGchk reqnum got=%d want=%d\n", r.Request, expectedRequest)
		return ErrRequest
	}
	if e := r.Operation.Check(policy); e != nil {
		fmt.Fprintf(os.Stderr, "DBGchk opcheck op=%d\n", r.Operation.Operation)
		return ErrRequest
	}
	_, err := r.planBytes()
	if err != nil {
		fmt.Fprintf(os.Stderr, "DBGchk planbytes\n")
		return ErrRequest
	}
	if r.Operation.Operation == ExecSandbox {
		_, err = r.Plan.LocalChannels(ChannelKey{Binding: policy.Binding, Target: r.Operation.Target, Request: expectedRequest}, budget, false)
		if err != nil {
			fmt.Fprintf(os.Stderr, "DBGchk localchannels\n")
			return ErrRequest
		}
	}
	return nil
}

// CheckRequestHeader2 is a pre-payload policy for an explicitly v2 request phase.
// Header has no version field: use only the explicitly selected v2 decoder.
func CheckRequestHeader2(h Header) error {
	if !h.valid() || h.Kind != Request || h.Length < RequestPrefixSize2 || h.Length > MaxRequestSize2 {
		return ErrRequest
	}
	return nil
}

func DecodeRequestFrame2(h Header, p []byte) (BrokerRequest2, error) {
	if CheckRequestHeader2(h) != nil || uint64(h.Length) != uint64(len(p)) {
		return BrokerRequest2{}, ErrRequest
	}
	r, err := DecodeRequest2(p)
	if err != nil || r.Request != h.Request {
		return BrokerRequest2{}, ErrRequest
	}
	return r, nil
}
