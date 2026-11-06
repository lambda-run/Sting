package vmwire

import "encoding/binary"

const PlanPrefixSize2 = 64
const PlanLaneSize2 = 12
const MaxPlanSize2 = PlanPrefixSize2 + MaxWindowChannels*PlanLaneSize2

// ChannelPlan2 is an immutable typed proposal, not admission or an operation.
// Directions are always relative to the authenticated TLS client, on both peers.
// No v1 request/channel identifier is implicitly converted into a proposal.
type ChannelPlan2 struct {
	key   ChannelKey
	count uint16
	lanes [MaxWindowChannels]WindowChannel
}

func NewChannelPlan2(key ChannelKey, clientChannels []WindowChannel) (ChannelPlan2, error) {
	if len(clientChannels) == 0 || len(clientChannels) > MaxWindowChannels {
		return ChannelPlan2{}, ErrWindow
	}
	p := ChannelPlan2{key: key, count: uint16(len(clientChannels))}
	copy(p.lanes[:], clientChannels)
	if !p.valid() {
		return ChannelPlan2{}, ErrWindow
	}
	return p, nil
}

func (p ChannelPlan2) valid() bool {
	if !p.key.Binding.valid() || !nonzero(p.key.Target[:]) || p.key.Request == 0 || p.count == 0 || p.count > MaxWindowChannels {
		return false
	}
	var total uint64
	var previous uint32
	for _, lane := range p.lanes[:p.count] {
		if lane.ID <= previous || lane.Capacity == 0 || lane.Capacity > MaxChannelWindow ||
			lane.Direction != WindowReceive && lane.Direction != WindowSend {
			return false
		}
		previous = lane.ID
		total += uint64(lane.Capacity)
	}
	return total <= MaxWindowAggregate
}

func (p ChannelPlan2) Encode() ([]byte, error) {
	if !p.valid() {
		return nil, ErrWindow
	}
	b := make([]byte, PlanPrefixSize2+int(p.count)*PlanLaneSize2)
	b[0] = 2
	binary.BigEndian.PutUint16(b[6:8], p.count)
	copy(b[8:24], p.key.Binding.Session[:])
	copy(b[24:40], p.key.Binding.Incarnation[:])
	copy(b[40:56], p.key.Target[:])
	binary.BigEndian.PutUint64(b[56:64], p.key.Request)
	for i, lane := range p.lanes[:p.count] {
		o := PlanPrefixSize2 + i*PlanLaneSize2
		binary.BigEndian.PutUint32(b[o:o+4], lane.ID)
		binary.BigEndian.PutUint32(b[o+4:o+8], lane.Capacity)
		b[o+8] = byte(lane.Direction)
	}
	return b, nil
}

func DecodeChannelPlan2(b []byte) (ChannelPlan2, error) {
	if len(b) < PlanPrefixSize2 || len(b) > MaxPlanSize2 || b[0] != 2 || nonzero(b[1:6]) {
		return ChannelPlan2{}, ErrWindow
	}
	n := binary.BigEndian.Uint16(b[6:8])
	if n == 0 || n > MaxWindowChannels || len(b) != PlanPrefixSize2+int(n)*PlanLaneSize2 {
		return ChannelPlan2{}, ErrWindow
	}
	p := ChannelPlan2{count: n}
	copy(p.key.Binding.Session[:], b[8:24])
	copy(p.key.Binding.Incarnation[:], b[24:40])
	copy(p.key.Target[:], b[40:56])
	p.key.Request = binary.BigEndian.Uint64(b[56:64])
	for i := range int(n) {
		o := PlanPrefixSize2 + i*PlanLaneSize2
		if nonzero(b[o+9 : o+12]) {
			return ChannelPlan2{}, ErrWindow
		}
		p.lanes[i] = WindowChannel{binary.BigEndian.Uint32(b[o : o+4]), binary.BigEndian.Uint32(b[o+4 : o+8]), WindowDirection(b[o+8])}
	}
	if !p.valid() {
		return ChannelPlan2{}, ErrWindow
	}
	return p, nil
}

// LocalChannels checks exact trusted association and negotiated bounds before
// returning a fresh local-direction snapshot. It neither reserves shared budget
// nor checks replay, current leases, operation permissions or remote agreement.
func (p ChannelPlan2) LocalChannels(expected ChannelKey, budget ChannelBudget, server bool) ([]WindowChannel, error) {
	if !p.valid() || p.key != expected || !budget.valid() || p.count > budget.Channels {
		return nil, ErrWindow
	}
	var total uint64
	for _, lane := range p.lanes[:p.count] {
		total += uint64(lane.Capacity)
		if lane.Capacity > budget.PerChannelBytes || total > budget.AggregateBytes {
			return nil, ErrWindow
		}
	}
	lanes := make([]WindowChannel, p.count)
	copy(lanes, p.lanes[:p.count])
	if server {
		for i := range lanes {
			if lanes[i].Direction == WindowReceive {
				lanes[i].Direction = WindowSend
			} else {
				lanes[i].Direction = WindowReceive
			}
		}
	}
	return lanes, nil
}
