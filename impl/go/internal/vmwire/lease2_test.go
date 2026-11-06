package vmwire

import (
	"testing"
	"time"
)

func leasePolicy2(t *testing.T, binding Binding) RequestPolicy {
	t.Helper()
	var project, env, baseline [32]byte
	copy(project[:], "project-a")
	copy(env[:], "env-a")
	copy(baseline[:], "baseline-a")
	return RequestPolicy{
		Binding: binding, Target: admissionKey(1, 0x33).Target,
		Project: project, Environment: env, Baseline: baseline,
		Contract: Contract{RequiredIsolation, 1 << 28, 64}, Allowed: AllOperations,
	}
}
func leaseBinding2(seed byte) Binding {
	var b Binding
	for i := range b.Session {
		b.Session[i] = seed
		b.Incarnation[i] = seed + 1
	}
	return b
}
func TestLease2IssueGrantAndOutstanding(t *testing.T) {
	r := NewLeaseRegistry2()
	b := leaseBinding2(1)
	l, err := r.Issue(leasePolicy2(t, b), 0)
	if err != nil || l == nil {
		t.Fatal(err)
	}
	g, err := r.Grant(b)
	if err != nil || g.Policy.Target != l.policy.Target {
		t.Fatal("grant", err)
	}
	// Cross-session reuse is structurally impossible: another binding has no lease.
	_, err = r.Grant(leaseBinding2(9))
	if err != ErrLease {
		t.Fatal("foreign binding produced a grant")
	}
	err = l.Admitted(1, ExecSandbox)
	if err != nil {
		t.Fatal(err)
	}
	err = l.Admitted(1, ExecSandbox)
	if err != ErrLease {
		t.Fatal("duplicate request admitted")
	}
	err = l.Admitted(0, ExecSandbox)
	if err != ErrLease {
		t.Fatal("zero request admitted")
	}
	out := l.Outstanding()
	if len(out) != 1 || out[0].Request != 1 {
		t.Fatal("outstanding", out)
	}
	err = l.Settled(1)
	if err != nil {
		t.Fatal(err)
	}
	if len(l.Outstanding()) != 0 {
		t.Fatal("settled left claims")
	}
	// Duplicate issue while live refuses.
	_, err = r.Issue(leasePolicy2(t, b), 0)
	if err != ErrLease {
		t.Fatal("double issue")
	}
}
func TestLease2RevokeExpiryDisconnectReconcile(t *testing.T) {
	r := NewLeaseRegistry2()
	b := leaseBinding2(1)
	l, err := r.Issue(leasePolicy2(t, b), time.Hour)
	if err != nil {
		t.Fatal(err)
	}
	err = l.Admitted(1, CreateSandbox)
	if err != nil {
		t.Fatal(err)
	}
	err = l.Admitted(2, DestroySandbox)
	if err != nil {
		t.Fatal(err)
	}
	// Disconnect: no further grants, outstanding become claims.
	claims := l.Disconnect()
	if len(claims) != 2 || l.Reason() != 3 {
		t.Fatal("disconnect", claims, l.Reason())
	}
	_, err = r.Grant(b)
	if err != ErrLease {
		t.Fatal("dead lease granted")
	}
	err = l.Admitted(3, ExecSandbox)
	if err != ErrLease {
		t.Fatal("dead lease admitted")
	}
	// A new incarnation reconciles the unknown-outcome claims explicitly.
	b2 := leaseBinding2(1)
	for i := range b2.Incarnation {
		b2.Incarnation[i] = 42
	}
	fresh, err := r.Issue(leasePolicy2(t, b2), 0)
	if err != nil {
		t.Fatal(err)
	}
	adopted, err := r.Reconcile(b, b2, claims[:1])
	if err != nil || len(adopted) != 1 {
		t.Fatal("reconcile", err)
	}
	out := fresh.Outstanding()
	if len(out) != 1 || out[0].Request != claims[0].Request {
		t.Fatal("adopted claim missing", fresh.Outstanding())
	}
	// The remaining claim stays on the dead lease; bogus claims refuse.
	_, err = r.Reconcile(b, b2, []LeaseOp2{{Request: 99, Operation: ExecSandbox}})
	if err != ErrLease {
		t.Fatal("bogus claim reconciled")
	}
	// Revoke fences outstanding and kills the live lease.
	fresh.Revoke()
	_, err = r.Grant(b2)
	if err != ErrLease {
		t.Fatal("revoked lease granted")
	}
	if fresh.Reason() != 1 {
		t.Fatal("reason", fresh.Reason())
	}
	// Expiry terminates lazily.
	b3 := leaseBinding2(7)
	l3, err := r.Issue(leasePolicy2(t, b3), time.Nanosecond)
	if err != nil {
		t.Fatal(err)
	}
	time.Sleep(2 * time.Millisecond)
	_, err = r.Grant(b3)
	if err != ErrLease || l3.Reason() != 2 {
		t.Fatal("expiry", err, l3.Reason())
	}
}
