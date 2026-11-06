package vmwire

// ChannelKey names one externally authorized request. It is not a lease or
// evidence that this request belongs to the current authenticated transport.
type ChannelKey struct {
	Binding Binding
	Target  [16]byte
	Request uint64
}

type AdmissionUsage struct {
	CapacityBytes uint64
	Channels      uint16
	Requests      uint16
	LastRequest   uint64
	Failed        bool
}

type admittedPlan struct {
	key     ChannelKey
	windows *ChannelWindows
	claimed bool
}

// ChannelAdmission owns one shared, trusted local connection budget. It creates
// no transport, payload storage or operation authority. All reservations/IDs are
// retained until destruction, even after settlement/abort: there is deliberately
// no release API before an authoritative resource/transport lifecycle exists.
// One serialized caller; shallow copies are invalid and cannot affect the owner.
type ChannelAdmission struct {
	self    *ChannelAdmission
	binding Binding
	budget  ChannelBudget
	usage   AdmissionUsage
	plans   [MaxWindowChannels]admittedPlan
	ids     [MaxWindowChannels]uint32
}

func NewChannelAdmission(binding Binding, budget ChannelBudget) (*ChannelAdmission, error) {
	if !binding.valid() || !budget.valid() {
		return nil, ErrWindow
	}
	a := &ChannelAdmission{binding: binding, budget: budget}
	a.self = a
	return a, nil
}

func (a *ChannelAdmission) owned() bool { return a != nil && a.self == a }

// Reserve commits a whole plan or leaves ALL state unchanged. Refusal is not a
// terminal protocol error; the future request owner must still reject wire replay
// and keep its own consumed request counter, including refused requests.
// Accepted request IDs strictly increase; channel IDs never repeat across plans.
func (a *ChannelAdmission) Reserve(key ChannelKey, channels []WindowChannel) error {
	if !a.owned() || a.usage.Failed || key.Binding != a.binding || !nonzero(key.Target[:]) ||
		key.Request == 0 || key.Request <= a.usage.LastRequest || len(channels) == 0 ||
		len(channels) > int(a.budget.Channels-a.usage.Channels) {
		return ErrWindow
	}
	var bytes uint64
	for i, c := range channels {
		if c.ID == 0 || c.Capacity == 0 || c.Capacity > a.budget.PerChannelBytes ||
			c.Direction != WindowReceive && c.Direction != WindowSend || uint64(c.Capacity) > a.budget.AggregateBytes-a.usage.CapacityBytes-bytes {
			return ErrWindow
		}
		for j := 0; j < int(a.usage.Channels); j++ {
			if a.ids[j] == c.ID {
				return ErrWindow
			}
		}
		for j := 0; j < i; j++ {
			if channels[j].ID == c.ID {
				return ErrWindow
			}
		}
		bytes += uint64(c.Capacity)
	}
	windows, err := NewChannelWindows(key.Binding, key.Target, key.Request, bytes, channels)
	if err != nil {
		return ErrWindow
	}
	a.plans[a.usage.Requests] = admittedPlan{key: key, windows: windows}
	for _, c := range channels {
		a.ids[a.usage.Channels] = c.ID
		a.usage.Channels++
	}
	a.usage.Requests++
	a.usage.CapacityBytes += bytes
	a.usage.LastRequest = key.Request
	return nil
}

func (a *ChannelAdmission) plan(key ChannelKey) *ChannelWindows {
	if !a.owned() || a.usage.Failed || key.Binding != a.binding {
		return nil
	}
	for i := 0; i < int(a.usage.Requests); i++ {
		if a.plans[i].key == key {
			return a.plans[i].windows
		}
	}
	return nil
}

// claimPlan transfers the byte-ownership role for one already-admitted plan.
// It does not release capacity/IDs, add data authority or change the ledger.
func (a *ChannelAdmission) claimPlan(key ChannelKey) (*ChannelWindows, error) {
	if !a.owned() || a.usage.Failed || key.Binding != a.binding {
		return nil, ErrWindow
	}
	for i := 0; i < int(a.usage.Requests); i++ {
		if a.plans[i].key == key {
			if a.plans[i].claimed {
				return nil, ErrWindow
			}
			a.plans[i].claimed = true
			return a.plans[i].windows, nil
		}
	}
	return nil, ErrWindow
}

// Step errors fence EVERY admitted plan. A future transport owner must close
// its stream on failure; this local ledger cannot close it or prove VM cleanup.
func (a *ChannelAdmission) Step(key ChannelKey, channel uint32, action WindowAction, n uint32) error {
	w := a.plan(key)
	if w == nil || w.Step(key.Binding, key.Target, key.Request, channel, action, n) != nil {
		a.Abort()
		return ErrWindow
	}
	return nil
}

func (a *ChannelAdmission) Abort() {
	if a.owned() {
		a.usage.Failed = true
		for i := 0; i < int(a.usage.Requests); i++ {
			a.plans[i].windows.Abort()
		}
	}
}

func (a *ChannelAdmission) Usage() (AdmissionUsage, error) {
	if !a.owned() {
		return AdmissionUsage{}, ErrWindow
	}
	return a.usage, nil
}

func (a *ChannelAdmission) LocallyEnded(key ChannelKey) bool {
	w := a.plan(key)
	return w != nil && w.LocallyEnded()
}

func (a *ChannelAdmission) ChannelsSettled(key ChannelKey) bool {
	w := a.plan(key)
	return w != nil && w.ChannelsSettled()
}
