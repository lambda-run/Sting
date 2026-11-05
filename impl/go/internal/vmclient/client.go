// Package vmclient is the host frontend's client to a sandbox broker over
// the private transport sting-vzlaunch bridges to the guest vsock. It owns
// the serialized wire lifecycle: one authenticated v2 session admits
// create/diff/destroy directly and exec through the channel data phase —
// the same chain rt's sandbox calls use against the Linux backend.
package vmclient

import (
	"context"
	"errors"
	"fmt"
	"net"
	"time"

	"github.com/lambda-run/Sting/internal/vmwire"
)

// Config binds one serialized session: the host unix socket bridged to the
// guest, the authenticated identity, binding and required contract, and the
// request policy every admitted operation is charged against.
type Config struct {
	Sock     string
	Identity vmwire.TLSIdentity
	Binding  vmwire.Binding
	Required vmwire.Contract2
	Policy   vmwire.RequestPolicy
	LeaseTTL time.Duration
}

// Conn is one authenticated session. Admitted operations serialize on it;
// an exec admission relinquishes the session for the data phase and a
// fresh Connect is needed for further operations while it runs.
type Conn struct {
	conn    net.Conn
	ac      *vmwire.AdmissionClient2
	grant   vmwire.RequestGrant
	binding vmwire.Binding
}

// Connect dials the host socket and runs the pinned mutual-TLS v2 hello
// plus channel session negotiation. The returned Conn is not yet admitted;
// every op is charged against cfg.Policy through the admission exchange.
func Connect(ctx context.Context, cfg Config) (*Conn, error) {
	conn, err := net.Dial("unix", cfg.Sock)
	if err != nil {
		return nil, fmt.Errorf("vmclient: dial %s: %w", cfg.Sock, err)
	}
	stream, err := vmwire.Establish2(ctx, conn, false, cfg.Identity,
		cfg.Binding, cfg.Required)
	if err != nil {
		conn.Close()
		return nil, fmt.Errorf("vmclient: establish: %w", err)
	}
	session, err := vmwire.NewChannelSession2(stream, cfg.Binding, false)
	if err != nil {
		conn.Close()
		return nil, fmt.Errorf("vmclient: session: %w", err)
	}
	ac, err := vmwire.NewAdmissionClient2(session)
	if err != nil {
		conn.Close()
		return nil, fmt.Errorf("vmclient: admission: %w", err)
	}
	expires := time.Now().Add(cfg.LeaseTTL)
	if cfg.LeaseTTL == 0 {
		expires = time.Now().Add(time.Hour)
	}
	return &Conn{conn: conn, ac: ac, binding: cfg.Binding,
		grant: vmwire.RequestGrant{Policy: cfg.Policy, Expires: expires}}, nil
}

// Admit issues one non-channel operation — CreateSandbox, DiffSandbox or
// DestroySandbox — and waits for its completion reply. A refused admission
// or a Failed outcome is an error carrying the server's detail.
func (c *Conn) Admit(ctx context.Context, req vmwire.BrokerRequest) (vmwire.BrokerReply, error) {
	d, err := c.ac.Admit(ctx, c.grant, req, nil)
	if err != nil {
		return vmwire.BrokerReply{}, fmt.Errorf("vmclient: admit %d: %w", req.Operation, err)
	}
	if d != vmwire.AdmissionAccept2 {
		return vmwire.BrokerReply{}, fmt.Errorf("vmclient: admit %d refused: %d", req.Operation, d)
	}
	reply, err := c.ac.ReceiveReply(ctx)
	if err != nil {
		return vmwire.BrokerReply{}, fmt.Errorf("vmclient: reply %d: %w", req.Operation, err)
	}
	if reply.Outcome != vmwire.ReplySuccess {
		return reply, fmt.Errorf("vmclient: %d failed outcome=%d", req.Operation, reply.Outcome)
	}
	return reply, nil
}

// Create admits a fresh sandbox over target for project/environment.
func (c *Conn) Create(ctx context.Context, target [16]byte, project, env [32]byte) (vmwire.BrokerReply, error) {
	return c.Admit(ctx, vmwire.BrokerRequest{Binding: c.binding, Target: target,
		Operation: vmwire.CreateSandbox,
		Create: &vmwire.CreateRequest{Contract: c.grant.Policy.Contract,
			Project: project, Environment: env}})
}

// Diff admits a diff of target's sandbox bound to the baseline digest.
func (c *Conn) Diff(ctx context.Context, target [16]byte, baseline [32]byte) (vmwire.BrokerReply, error) {
	return c.Admit(ctx, vmwire.BrokerRequest{Binding: c.binding, Target: target,
		Operation: vmwire.DiffSandbox, Baseline: baseline})
}

// Destroy admits a destroy of target's sandbox.
func (c *Conn) Destroy(ctx context.Context, target [16]byte) (vmwire.BrokerReply, error) {
	return c.Admit(ctx, vmwire.BrokerRequest{Binding: c.binding, Target: target,
		Operation: vmwire.DestroySandbox})
}

// ExecData owns the channel data phase for one admitted exec. Stdin,
// stdout and stderr ride the admitted lanes; settlement ends the phase and
// the completion reply follows through WaitReply.
type ExecData struct {
	d         *vmwire.ChannelData2
	agreement *vmwire.AdmissionAgreement2
}

// Exec issues an exec admission with channel lanes and relinquishes the
// session for the data phase. key binds the channel plan to the admitted
// request (Request must equal the request's own sequence position).
func (c *Conn) Exec(ctx context.Context, req vmwire.BrokerRequest,
	lanes []vmwire.WindowChannel, key vmwire.ChannelKey) (*ExecData, error) {
	d, err := c.ac.Admit(ctx, c.grant, req, lanes)
	if err != nil {
		return nil, fmt.Errorf("vmclient: exec admit: %w", err)
	}
	if d != vmwire.AdmissionAccept2 {
		return nil, fmt.Errorf("vmclient: exec refused: %d", d)
	}
	ds, err := c.ac.TakeSession()
	if err != nil {
		return nil, fmt.Errorf("vmclient: take session: %w", err)
	}
	cd, err := vmwire.NewChannelData2(ds, key)
	if err != nil {
		return nil, fmt.Errorf("vmclient: channel data: %w", err)
	}
	return &ExecData{d: cd, agreement: c.ac.Agreement()}, nil
}

func (e *ExecData) GrantCredit(ctx context.Context, ch uint32, n uint32) error {
	return e.d.GrantCredit(ctx, ch, n)
}
func (e *ExecData) SendEnd(ctx context.Context, ch uint32) error {
	return e.d.SendEnd(ctx, ch)
}
func (e *ExecData) SendDrained(ctx context.Context, ch uint32) error {
	return e.d.SendDrained(ctx, ch)
}
func (e *ExecData) SendData(ctx context.Context, ch uint32, b []byte) error {
	return e.d.SendData(ctx, ch, b)
}
func (e *ExecData) Receive(ctx context.Context, deliver func(vmwire.ChannelEvent2) error) error {
	return e.d.Receive(ctx, deliver)
}
func (e *ExecData) ChannelsSettled() bool { return e.d.ChannelsSettled() }

// WaitReply reads the exec completion reply once lanes settle. expires
// bounds the wait; the reply carries termination, exit code and signal.
func (e *ExecData) WaitReply(ctx context.Context, expires time.Time) (vmwire.BrokerReply, error) {
	rc, err := vmwire.NewReplyClient2(e.d, e.agreement, expires)
	if err != nil {
		return vmwire.BrokerReply{}, fmt.Errorf("vmclient: reply client: %w", err)
	}
	reply, err := rc.Receive(ctx)
	if err != nil {
		return vmwire.BrokerReply{}, fmt.Errorf("vmclient: exec reply: %w", err)
	}
	return reply, nil
}

// Close drops the session; the daemon revokes the target/content lease on
// transport EOF so the next serialized Connect can issue a fresh one.
func (c *Conn) Close() error {
	if c.conn == nil {
		return errors.New("vmclient: closed")
	}
	err := c.conn.Close()
	c.conn = nil
	return err
}
