package vmclient

import (
	"context"
	"crypto/rand"
	"encoding/hex"
	"encoding/json"
	"io"
	"net"
	"os"
	"path/filepath"
	"sync/atomic"
	"testing"
	"time"

	"github.com/lambda-run/Sting/internal/vmwire"
)

type testNet struct{ closed atomic.Bool }

func (t *testNet) Read(b []byte) (int, error)       { return 0, io.EOF }
func (t *testNet) Write(b []byte) (int, error)      { return len(b), nil }
func (t *testNet) Close() error                     { t.closed.Store(true); return nil }
func (t *testNet) LocalAddr() net.Addr              { return nil }
func (t *testNet) RemoteAddr() net.Addr             { return nil }
func (t *testNet) SetDeadline(time.Time) error      { return nil }
func (t *testNet) SetReadDeadline(time.Time) error  { return nil }
func (t *testNet) SetWriteDeadline(time.Time) error { return nil }

func testCfg() Config {
	var cfg Config
	cfg.Sock = "/tmp/test-broker.sock"
	cfg.Identity = vmwire.TLSIdentity{
		PeerName:           "broker.sting.invalid",
		CertificatePEM:     []byte("client-crt"),
		PrivateKeyPEM:      []byte("client-key"),
		PeerCertificatePEM: []byte("broker-crt"),
	}
	cfg.Binding.Session[0] = 1
	cfg.Binding.Incarnation[0] = 2
	cfg.Policy.Binding = cfg.Binding
	cfg.Policy.Target[0] = 9
	cfg.Policy.Target[8] = 1 // per-sandbox instance half — excluded from the key
	cfg.Policy.Contract = vmwire.Contract{MemoryBytes: 1 << 30, Pids: 64}
	cfg.Policy.Allowed = vmwire.AllOperations
	cfg.Required.Contract = cfg.Policy.Contract
	return cfg
}

// testPool returns a pool whose conn-liveness check is faked so tests do not
// need a live admission exchange.
func testPool(t *testing.T, live func(*Conn) bool) (*Pool, *[]*testNet) {
	t.Helper()
	var conns []*testNet
	p := NewPool()
	p.dial = func(ctx context.Context, cfg Config) (*Conn, error) {
		n := &testNet{}
		conns = append(conns, n)
		return &Conn{conn: n, key: poolKey(cfg), grant: vmwire.RequestGrant{Policy: cfg.Policy}}, nil
	}
	p.live = live
	return p, &conns
}

func TestPoolKeyDeployment(t *testing.T) {
	base := testCfg()
	if poolKey(base) == "" {
		t.Fatal("empty key")
	}
	// Per-sandbox target instance changes do not change the deployment key.
	other := base
	other.Policy.Target[8] = 7
	if poolKey(base) != poolKey(other) {
		t.Fatal("target instance leaked into pool key")
	}
	// The namespace high half does.
	other = base
	other.Policy.Target[0] = 8
	if poolKey(base) == poolKey(other) {
		t.Fatal("target namespace missing from pool key")
	}
	for _, mutate := range []func(*Config){
		func(c *Config) { c.Sock += "x" },
		func(c *Config) { c.Identity.CertificatePEM = append(c.Identity.CertificatePEM, 'x') },
		func(c *Config) { c.Identity.PeerCertificatePEM = append(c.Identity.PeerCertificatePEM, 'x') },
		func(c *Config) { c.Binding.Session[3] = 9 },
		func(c *Config) { c.Policy.Binding.Incarnation[4] = 9 },
		func(c *Config) { c.Policy.Allowed = 1 },
		func(c *Config) { c.Policy.Project[0] = 1 },
		func(c *Config) { c.Policy.Baseline[31] = 1 },
		func(c *Config) { c.Policy.Contract.MemoryBytes++ },
		func(c *Config) { c.Required.ChannelBudget.Channels++ },
	} {
		m := base
		mutate(&m)
		if poolKey(base) == poolKey(m) {
			t.Fatalf("pool key blind to change")
		}
	}
}

func TestPoolReusesWarmConn(t *testing.T) {
	cfg := testCfg()
	p, _ := testPool(t, func(*Conn) bool { return true })
	conn, err := p.Get(context.Background(), cfg)
	if err != nil {
		t.Fatal(err)
	}
	p.Put(conn)
	cfg2 := cfg
	cfg2.Policy.Target[8] = 42 // a different sandbox instance, same deployment
	got, err := p.Get(context.Background(), cfg2)
	if err != nil {
		t.Fatal(err)
	}
	if got != conn {
		t.Fatal("pool failed to reuse a live conn")
	}
	if got.grant.Policy.Target != cfg2.Policy.Target {
		t.Fatal("rebind failed to install the checkout's instance policy")
	}
	p.Put(got)
}

func TestPoolIsolatesDeployments(t *testing.T) {
	p, _ := testPool(t, func(*Conn) bool { return true })
	cfg := testCfg()
	a, _ := p.Get(context.Background(), cfg)
	p.Put(a)
	other := cfg
	other.Sock = "/tmp/redeployed.sock"
	b, _ := p.Get(context.Background(), other)
	if b == a {
		t.Fatal("stale conn served a different deployment")
	}
}

func TestPoolDiscardsDeadConn(t *testing.T) {
	p, _ := testPool(t, func(c *Conn) bool { return false })
	cfg := testCfg()
	conn, _ := p.Get(context.Background(), cfg)
	n := conn.conn.(*testNet)
	p.Put(conn)
	got, _ := p.Get(context.Background(), cfg)
	if got == conn {
		t.Fatal("dead conn was reused")
	}
	if !n.closed.Load() {
		t.Fatal("dead conn was not closed")
	}
	p.Put(got)
}

func TestPoolBounds(t *testing.T) {
	p, _ := testPool(t, func(*Conn) bool { return true })
	cfg := testCfg()
	var held []*Conn
	for i := 0; i < warmPoolCap+1; i++ {
		c, err := p.Get(context.Background(), cfg)
		if err != nil {
			t.Fatal(err)
		}
		held = append(held, c)
	}
	nets := make([]*testNet, 0, len(held))
	for _, c := range held {
		nets = append(nets, c.conn.(*testNet))
		p.Put(c)
	}
	if !nets[len(nets)-1].closed.Load() {
		t.Fatal("over-capacity conn was not closed")
	}
	for _, n := range nets[:len(nets)-1] {
		if n.closed.Load() {
			t.Fatal("pooled conn was closed")
		}
	}
}

func TestPoolTakeWaitsForPut(t *testing.T) {
	p, _ := testPool(t, func(*Conn) bool { return true })
	cfg := testCfg()
	a, err := p.Get(context.Background(), cfg)
	if err != nil {
		t.Fatal(err)
	}
	got := make(chan *Conn, 1)
	go func() {
		c, err := p.Get(context.Background(), cfg)
		if err != nil {
			got <- nil
			return
		}
		got <- c
	}()
	time.Sleep(50 * time.Millisecond)
	p.Put(a)
	select {
	case c := <-got:
		if c != a {
			t.Fatal("blocked take did not receive the returned conn")
		}
	case <-time.After(2 * time.Second):
		t.Fatal("blocked take was never woken")
	}
	p.Put(a)
}

func TestPoolTakeDeadline(t *testing.T) {
	var dials int32
	p, _ := testPool(t, func(*Conn) bool { return true })
	p.dial = func(ctx context.Context, cfg Config) (*Conn, error) {
		atomic.AddInt32(&dials, 1)
		return &Conn{conn: &testNet{}, key: poolKey(cfg)}, nil
	}
	cfg := testCfg()
	a, _ := p.Get(context.Background(), cfg)
	_ = a // checked out, pool empty
	start := time.Now()
	if _, err := p.Get(context.Background(), cfg); err != nil {
		t.Fatal(err)
	}
	if elapsed := time.Since(start); elapsed < warmPoolTakeWait {
		t.Fatalf("fresh dial raced the checked-out conn after %s", elapsed)
	}
}

func TestPoolGetCancel(t *testing.T) {
	p, _ := testPool(t, func(*Conn) bool { return true })
	cfg := testCfg()
	if _, err := p.Get(context.Background(), cfg); err != nil {
		t.Fatal(err)
	} // conn checked out but never returned
	ctx, cancel := context.WithTimeout(context.Background(), 60*time.Millisecond)
	defer cancel()
	if _, err := p.Get(ctx, cfg); err == nil {
		t.Fatal("cancelled take ignored the context")
	}
}

func TestPoolIdleExpiry(t *testing.T) {
	p, _ := testPool(t, func(*Conn) bool { return true })
	cfg := testCfg()
	conn, _ := p.Get(context.Background(), cfg)
	n := conn.conn.(*testNet)
	p.Put(conn)
	time.Sleep(warmPoolIdleTTL + 300*time.Millisecond)
	got, _ := p.Get(context.Background(), cfg)
	if got == conn {
		t.Fatal("expired conn was reused")
	}
	if !n.closed.Load() {
		t.Fatal("expired conn was not closed")
	}
}

func TestPoolKeyDeterministic(t *testing.T) {
	// The key is a sha256 hex digest of the deployment identity; stability
	// across processes is not required, only determinism and coverage.
	cfg := testCfg()
	if poolKey(cfg) != poolKey(cfg) {
		t.Fatal("pool key is not deterministic")
	}
}

// liveConfig rebuilds the deployment the way sandbox.backendConfig does —
// deployment.json digests plus the pinned vmvz TLS identity — so the pool's
// reuse path runs against the real broker, not a fake. Skips without
// STING_E2E or a provisioned deployment.
func liveConfig(t *testing.T) Config {
	t.Helper()
	if os.Getenv("STING_E2E") != "1" {
		t.Skip("set STING_E2E=1 to run the live VZ broker test")
	}
	root := filepath.Join(os.Getenv("HOME"), ".local", "share", "sting", "vmvz")
	data, err := os.ReadFile(filepath.Join(root, "deployment.json"))
	if err != nil {
		t.Skipf("no deployment: %v", err)
	}
	var d struct {
		Sock    string `json:"sock"`
		Binding struct {
			Session     string `json:"session"`
			Incarnation string `json:"incarnation"`
		} `json:"binding"`
		Target      string `json:"target"`
		Project     string `json:"project"`
		Environment string `json:"environment"`
		Baseline    string `json:"baseline"`
	}
	if err := json.Unmarshal(data, &d); err != nil {
		t.Fatalf("deployment: %v", err)
	}
	var cfg Config
	cfg.Sock = d.Sock
	if cfg.Sock == "" {
		cfg.Sock = filepath.Join(root, "vz.sock")
	}
	dec := func(dst []byte, s string) {
		b, err := hex.DecodeString(s)
		if err != nil || len(b) != len(dst) {
			t.Fatalf("bad digest %q", s)
		}
		copy(dst, b)
	}
	dec(cfg.Binding.Session[:], d.Binding.Session)
	dec(cfg.Binding.Incarnation[:], d.Binding.Incarnation)
	dec(cfg.Policy.Target[:], d.Target)
	dec(cfg.Policy.Project[:], d.Project)
	dec(cfg.Policy.Environment[:], d.Environment)
	dec(cfg.Policy.Baseline[:], d.Baseline)
	if _, err := rand.Read(cfg.Policy.Target[8:]); err != nil {
		t.Fatal(err)
	}
	rd := func(name string) []byte {
		b, err := os.ReadFile(filepath.Join(root, "tls", name))
		if err != nil {
			t.Skipf("no TLS identity: %v", err)
		}
		return b
	}
	cfg.Identity = vmwire.TLSIdentity{CertificatePEM: rd("client.crt"),
		PrivateKeyPEM: rd("client.key"), PeerCertificatePEM: rd("broker.crt"),
		PeerName: "broker.sting.invalid"}
	cfg.Policy.Binding = cfg.Binding
	cfg.Policy.Contract = vmwire.Contract{Capabilities: vmwire.RequiredIsolation,
		MemoryBytes: 1 << 30, Pids: 64}
	cfg.Policy.Allowed = vmwire.AllOperations
	cfg.Required.Contract = cfg.Policy.Contract
	cfg.Required.ChannelBudget = vmwire.ChannelBudget{
		AggregateBytes:  3 * vmwire.MaxChannelWindow,
		PerChannelBytes: vmwire.MaxChannelWindow, Channels: 3}
	cfg.LeaseTTL = time.Hour
	return cfg
}

// TestPoolLiveReuse drives the real broker: a conn that completes a control
// op must remain reusable, pool back, and serve the next sandbox instance's
// admit on the same authenticated session — the end-to-end proof the unit
// tests fake.
func TestPoolLiveReuse(t *testing.T) {
	cfg := liveConfig(t)
	ctx := context.Background()
	conn, err := Connect(ctx, cfg)
	if err != nil {
		t.Skipf("broker unreachable: %v", err)
	}
	if !conn.reusable() {
		conn.Close()
		t.Fatal("fresh authenticated conn is not reusable")
	}
	if _, err := conn.CreateFlags(ctx, cfg.Policy.Target,
		cfg.Policy.Project, cfg.Policy.Environment, 0); err != nil {
		conn.Close()
		t.Fatalf("create on fresh conn: %v", err)
	}
	if !conn.reusable() {
		conn.Close()
		t.Fatal("completed control op fenced the session")
	}
	p := NewPool()
	p.Put(conn)
	next := cfg
	if _, err := rand.Read(next.Policy.Target[8:]); err != nil {
		t.Fatal(err)
	}
	got, err := p.Get(ctx, next)
	if err != nil {
		t.Fatal(err)
	}
	if got != conn {
		t.Fatal("pool did not reuse the live session")
	}
	// The reused session's serialized admit must still work wire-for-wire:
	// Diff is a non-channel op that keeps the session reusable afterwards.
	if _, err := got.Diff(ctx, cfg.Policy.Target, cfg.Policy.Baseline); err != nil {
		p.Put(got)
		t.Fatalf("control op on reused session: %v", err)
	}
	if !got.reusable() {
		p.Put(got)
		t.Fatal("reused session fenced after its control op")
	}
	if _, err := got.Destroy(ctx, cfg.Policy.Target); err != nil {
		p.Put(got)
		t.Fatalf("destroy on reused session: %v", err)
	}
	p.Put(got)
}
