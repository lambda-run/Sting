package vmwire

import (
	"errors"
	"sync"
	"time"
)

var ErrLease = errors.New("vmwire: invalid or expired target/content lease")

// leaseHandover bounds how long Issue waits for a terminating lease on the
// same binding to free. Serialized connection-per-operation sessions issue a
// fresh lease per incarnation; the previous incarnation's Revoke only lands
// once its transport EOF propagates and its serve loop returns, which races
// the next connection's admission. A bounded wait absorbs that lag while a
// genuinely stuck incarnation still fails the issue instead of deadlocking.
const leaseHandover = 3 * time.Second

// Lease2 binds one immutable trusted RequestPolicy — exact session/incarnation
// binding, target identity and locally owned content digests — to a single
// live connection incarnation. A lease produces the RequestGrant the server's
// request owners consume; it never proves remote authority, dispatch rights or
// resource existence. Revocation or expiry fences every operation admitted
// under it; a transport loss terminates the incarnation and its outstanding
// set survives only as reconciliation claims. One serialized caller; copies
// are invalid.
//
// All mutable state is guarded by the owning registry's mutex: serve loops
// run one goroutine per connection against a shared registry, so Issue,
// Revoke, Grant and the per-lease lifecycle must serialize.
type Lease2 struct {
	self        *Lease2
	registry    *LeaseRegistry2
	binding     Binding
	policy      RequestPolicy
	expires     time.Time
	terminated  bool
	parked      bool  // admission handed its session to an exec: no longer admission-authority
	reason      uint8 // 0 live, 1 revoked, 2 expired, 3 disconnected
	outstanding map[uint64]Operation
}

func (l *Lease2) owned() bool { return l != nil && l.self == l }

// liveLocked reports whether the lease may still produce grants. Expiry is
// checked lazily against the trusted monotonic clock and terminates the lease
// itself. Callers must hold l.registry.mu.
func (l *Lease2) liveLocked() bool {
	if !l.owned() || l.terminated {
		return false
	}
	if l.expires.IsZero() {
		return true
	}
	if !time.Now().Before(l.expires) {
		l.terminated, l.reason = true, 2
		return false
	}
	return true
}

// LeaseOp2 is one immutable outstanding-operation claim: the wire request ID
// admitted under a lease and its operation kind. Unknown-outcome operations
// survive disconnect only as these claims — never as success.
type LeaseOp2 struct {
	Request   uint64
	Operation Operation
}

// LeaseRegistry2 owns broker-side target/content lease issuance across
// incarnations. Grants are structurally bound to the exact binding they were
// minted for, so cross-session/target/baseline reuse cannot produce a grant.
// It tracks outstanding operations for fencing and disconnect/restart
// reconciliation; it holds no resource handles itself and reclaims nothing —
// actual reclamation is the later dispatcher's job, fed by Reconcile claims.
type LeaseRegistry2 struct {
	mu     sync.Mutex
	freed  *sync.Cond // broadcast when a binding's live lease terminates
	leases map[Binding]*Lease2
	dead   map[Binding]*Lease2 // terminated leases retained for reconciliation
}

func NewLeaseRegistry2() *LeaseRegistry2 {
	r := &LeaseRegistry2{leases: map[Binding]*Lease2{}, dead: map[Binding]*Lease2{}}
	r.freed = sync.NewCond(&r.mu)
	return r
}

// Issue binds one lease to an incarnation's immutable binding. A binding may
// hold at most one live lease; the policy must already carry the same
// binding, a nonzero target and a valid contract — the registry never rewrites
// trusted content. A zero expiry means no lease TTL (operation deadlines
// still apply per exchange).
//
// Serialized connection-per-operation sessions overlap at the handover: the
// next connection's Issue can arrive while the previous incarnation's serve
// loop is still draining toward Revoke. Issue waits up to leaseHandover for
// that live lease to terminate rather than failing a valid successor, then
// refuses — a live lease that outlives the bound is a real conflict.
func (r *LeaseRegistry2) Issue(policy RequestPolicy, ttl time.Duration) (*Lease2, error) {
	// policy.Target is the deployment's namespace: its high half is the
	// deployment ID, the low half the request's instance ID. Issue only
	// requires a nonzero deployment namespace.
	if r == nil || !policy.Binding.valid() || !nonzero(policy.Target[:8]) ||
		!policy.Contract.valid() || policy.Allowed&^AllOperations != 0 || ttl < 0 {
		return nil, ErrLease
	}
	deadline := time.Now().Add(leaseHandover)
	timer := time.AfterFunc(leaseHandover, func() {
		r.mu.Lock()
		r.freed.Broadcast()
		r.mu.Unlock()
	})
	defer timer.Stop()
	r.mu.Lock()
	defer r.mu.Unlock()
	for {
		old, ok := r.leases[policy.Binding]
		if !ok || !old.liveLocked() {
			if d := r.dead[policy.Binding]; d == nil || len(d.outstanding) == 0 {
				delete(r.dead, policy.Binding)
			}
			l := &Lease2{registry: r, binding: policy.Binding, policy: policy,
				outstanding: map[uint64]Operation{}}
			if ttl != 0 {
				l.expires = time.Now().Add(ttl)
			}
			l.self = l
			r.leases[policy.Binding] = l
			return l, nil
		}
		if old.parked {
			// The old lease's session is owned by a running exec: it is no
			// longer admission-authority, so a new conn may take the
			// binding while the exec's channels keep running. Its
			// outstanding ops stay recorded for reconciliation.
			old.terminated, old.reason = true, 1
			delete(r.leases, policy.Binding)
			r.dead[policy.Binding] = old
			continue
		}
		if !time.Now().Before(deadline) {
			return nil, ErrLease
		}
		r.freed.Wait()
	}
}

// Park marks the lease admission-handed-over: its session now belongs to a
// running exec, so a subsequent conn's Issue may take the binding while the
// exec's channels keep running. Outstanding ops stay recorded for
// reconciliation; the lease is only a handover hint, not a liveness signal.
func (l *Lease2) Park() {
	if !l.owned() {
		return
	}
	l.registry.mu.Lock()
	defer l.registry.mu.Unlock()
	if !l.terminated {
		l.parked = true
	}
}

// Grant produces the current RequestGrant for the request-receive owners.
// It exists only while the lease lives: a revoked, expired or disconnected
// lease yields no grant and therefore admits nothing.
func (r *LeaseRegistry2) Grant(binding Binding) (RequestGrant, error) {
	if r == nil {
		return RequestGrant{}, ErrLease
	}
	r.mu.Lock()
	defer r.mu.Unlock()
	l, ok := r.leases[binding]
	if !ok || !l.liveLocked() {
		return RequestGrant{}, ErrLease
	}
	return RequestGrant{Policy: l.policy, Expires: l.expires}, nil
}

// Admitted records one accepted wire operation as outstanding under the
// lease. Callers invoke it once per accepted admission before exposing the
// operation's channels; it refuses dead leases and duplicate request IDs
// without fencing the lease.
func (l *Lease2) Admitted(request uint64, op Operation) error {
	if !l.owned() {
		return ErrLease
	}
	r := l.registry
	r.mu.Lock()
	defer r.mu.Unlock()
	if !l.liveLocked() || request == 0 || op < CreateSandbox || op > LoadSandbox {
		return ErrLease
	}
	if _, dup := l.outstanding[request]; dup {
		return ErrLease
	}
	l.outstanding[request] = op
	return nil
}

// Settled marks one outstanding operation's lifecycle independently
// evidenced (channels settled and postconditions established by the later
// dispatcher). It is not remote-acknowledgement or cleanup proof itself.
func (l *Lease2) Settled(request uint64) error {
	if !l.owned() {
		return ErrLease
	}
	r := l.registry
	r.mu.Lock()
	defer r.mu.Unlock()
	_, ok := l.outstanding[request]
	if !ok {
		return ErrLease
	}
	delete(l.outstanding, request)
	return nil
}

// Outstanding returns an independent snapshot of the lease's outstanding
// operations, including those of a terminated lease awaiting reconciliation.
func (l *Lease2) Outstanding() []LeaseOp2 {
	if !l.owned() {
		return nil
	}
	r := l.registry
	r.mu.Lock()
	defer r.mu.Unlock()
	out := make([]LeaseOp2, 0, len(l.outstanding))
	for request, op := range l.outstanding {
		out = append(out, LeaseOp2{Request: request, Operation: op})
	}
	return out
}

// Revoke terminates the lease: no further grants are produced and every
// outstanding operation is fenced. The lease is retained for explicit
// reconciliation — outstanding claims are never silently dropped.
func (l *Lease2) Revoke() {
	if !l.owned() {
		return
	}
	r := l.registry
	r.mu.Lock()
	defer r.mu.Unlock()
	if l.terminated {
		return
	}
	l.terminated, l.reason = true, 1
	delete(r.leases, l.binding)
	r.dead[l.binding] = l
	r.freed.Broadcast()
}

// Reason reports why a terminated lease ended: 1 revoked, 2 expired,
// 3 disconnected. It is provenance only, never authority.
func (l *Lease2) Reason() uint8 {
	if !l.owned() {
		return 0
	}
	r := l.registry
	r.mu.Lock()
	defer r.mu.Unlock()
	return l.reason
}

// Disconnect records transport/incarnation loss: the lease terminates and
// its outstanding operations become reconciliation claims. A timed-out or
// interrupted operation is unknown-outcome until reconciled, never success.
func (l *Lease2) Disconnect() []LeaseOp2 {
	if !l.owned() {
		return nil
	}
	r := l.registry
	r.mu.Lock()
	defer r.mu.Unlock()
	if !l.terminated {
		l.terminated, l.reason = true, 3
		delete(r.leases, l.binding)
		r.dead[l.binding] = l
		r.freed.Broadcast()
	}
	out := make([]LeaseOp2, 0, len(l.outstanding))
	for request, op := range l.outstanding {
		out = append(out, LeaseOp2{Request: request, Operation: op})
	}
	return out
}

// Reconcile performs explicit restart reconciliation: a new incarnation's
// lease adopts a terminated lease's remaining claims, which are moved out of
// the dead lease and recorded as outstanding under the new one. It never
// silently replays operations — claims return to the caller's dispatcher,
// which must establish each outcome independently. The old lease must be
// terminated; the new must live. The claims are validated against the old
// lease's outstanding set: no cross-target invention is possible because
// only ops admitted under that lease can reconcile.
func (r *LeaseRegistry2) Reconcile(oldBinding, newBinding Binding, claims []LeaseOp2) ([]LeaseOp2, error) {
	if r == nil || oldBinding == newBinding {
		return nil, ErrLease
	}
	r.mu.Lock()
	defer r.mu.Unlock()
	old, ok := r.dead[oldBinding]
	if !ok || old == nil || !old.terminated {
		return nil, ErrLease
	}
	fresh, ok := r.leases[newBinding]
	if !ok || !fresh.liveLocked() {
		return nil, ErrLease
	}
	// Cross-lease adoption is impossible: the old lease's target/binding is
	// immutable, and claims must name real outstanding operations.
	var adopted []LeaseOp2
	for _, claim := range claims {
		op, ok := old.outstanding[claim.Request]
		if !ok || op != claim.Operation {
			return nil, ErrLease
		}
		adopted = append(adopted, claim)
	}
	for _, claim := range adopted {
		delete(old.outstanding, claim.Request)
		fresh.outstanding[claim.Request] = claim.Operation
	}
	return adopted, nil
}
