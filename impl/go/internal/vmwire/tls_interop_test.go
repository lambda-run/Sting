package vmwire

import (
	"bytes"
	"context"
	"crypto"
	"crypto/ed25519"
	"crypto/rand"
	"crypto/tls"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/pem"
	"errors"
	"io"
	"math/big"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"golang.org/x/sys/unix"
)

type cTLSPeer struct {
	raw    net.Conn
	cmd    *exec.Cmd
	out    bytes.Buffer
	errout bytes.Buffer
	waited bool
}

func TestTLSInteropCControlServer(t *testing.T) {
	testCControlServer(t, []string{"twice", "retained", "direct", "create", "diff", "rejected", "input-owned", "target", "binding", "operation", "budget", "next-before-completed", "duplicate", "extra-completed", "exec", "receive-expiry", "receive-deadline", "receive-eof", "receive-truncated", "receive-cancel", "cancel-immediate", "send-expired", "send-expiry", "send-deadline", "send-cap", "send-cancel", "no-request", "invalid-expiry", "invalid-contract", "invalid-budget", "invalid-mask"})
}

func TestTLSInteropCRespondFaults(t *testing.T) {
	peer := os.Getenv("STING_VMTLS_TEST_RESPOND_FAULT_PEER")
	if peer == "" {
		t.Skip("run test-vmtls-interop for mandatory server reply faults")
	}
	t.Setenv("STING_VMTLS_TEST_PEER", peer)
	testCControlServer(t, []string{"watch-setup", "watch-again", "write-partial", "write-zero", "write-over", "write-error", "exhaust-id", "exhaust-tx", "exhaust-rx", "final-id", "final-tx", "final-rx", "accepted-final"})
}

func testCControlServer(t *testing.T, names []string) {
	t.Helper()
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, name := range names {
		t.Run(name, func(t *testing.T) {
			p := startCTLS(t, true, server.identity(client), "loop-ready-respond-"+name)
			grant := exchangeGrant()
			grant.Policy.Contract = Contract{RequiredIsolation, 1 << 20, 128}
			ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
			defer cancel()
			stream, err := Establish(ctx, p.raw, false, client.identity(server), grant.Policy.Binding, grant.Policy.Contract)
			if err != nil {
				t.Fatal(err)
			}
			c, err := NewControlExchange(stream)
			if err != nil {
				t.Fatal(err)
			}
			defer c.Close()
			if name == "receive-eof" || name == "receive-truncated" {
				if name == "receive-truncated" {
					_, err = c.owner.conn.Write(requestBytes(t, 1, 3, nil)[:HeaderSize+1])
					if err != nil {
						t.Fatal(err)
					}
				}
				p.raw.Close()
				p.wait(t, 0)
				return
			}
			if strings.HasPrefix(name, "receive-") || strings.HasPrefix(name, "invalid-") || strings.HasPrefix(name, "exhaust-") || name == "cancel-immediate" || name == "no-request" {
				p.wait(t, 0)
				return
			}
			if strings.HasPrefix(name, "send-") || name == "exec" || name == "watch-again" {
				var data []byte
				if name == "exec" {
					data = requestBytes(t, 1, 3, nil)
				} else {
					data = requestBytes(t, 1, 3, func(r *BrokerRequest) { *r = seedRequest(DestroySandbox) })
				}
				_, err = c.owner.conn.Write(data)
				if err != nil {
					t.Fatal(err)
				}
				// Deliberately do not read again: C write-stall cases fill only
				// this private socket to exercise real nonblocking TLS backpressure.
				p.wait(t, 0)
				return
			}
			request := seedRequest(DestroySandbox)
			if name == "final-id" {
				c.last = ^uint64(0) - 1
			}
			if name == "final-tx" {
				c.owner.decoder.seq.last = ^uint64(0) - 1
			}
			if name == "final-rx" {
				c.sequence = ^uint64(0)
			}
			if name == "create" {
				request = seedRequest(CreateSandbox)
				request.Create.Contract = grant.Policy.Contract
				for i := range grant.Policy.Project {
					grant.Policy.Project[i], grant.Policy.Environment[i] = 0x44, 0x55
				}
			}
			if name == "diff" || name == "budget" {
				request = seedRequest(DiffSandbox)
				grant.Policy.Baseline = request.Baseline
			}
			bad := name == "target" || name == "binding" || name == "operation" || name == "budget" || name == "next-before-completed" || name == "duplicate" ||
				name == "watch-setup" || name == "write-zero" || name == "write-over" || name == "write-error" || name == "accepted-final"
			rounds := 1
			if name == "twice" || name == "retained" {
				rounds = 2
			}
			for round := range rounds {
				reply, err := c.Call(ctx, grant, request)
				if bad {
					if err != ErrExchange || reply != nil {
						t.Fatal("C server emitted invalid reply", err)
					}
					break
				}
				if err != nil || reply.Phase != ReplyCompleted || reply.Operation != request.Operation {
					t.Fatal("C server control cycle", err)
				}
				outcome := ReplySuccess
				if name == "rejected" {
					outcome = ReplyRejected
				}
				wantID := uint64(round + 1)
				if name == "final-id" {
					wantID = ^uint64(0)
				}
				if reply.Outcome != outcome || c.last != wantID {
					t.Fatal("C server phase/commit changed")
				}
				if name == "diff" && (reply.Files != 3 || reply.Bytes != 4096 || reply.Manifest[0] != 0x44) {
					t.Fatal("C server diff claim changed")
				}
			}
			p.wait(t, 0)
		})
	}
}

func TestTLSInteropCRespondWrongRole(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	p := startCTLS(t, false, client.identity(server), "loop-ready-respond-wrong-role")
	grant := exchangeGrant()
	ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
	defer cancel()
	_, err := Establish(ctx, p.raw, true, server.identity(client), grant.Policy.Binding, Contract{RequiredIsolation, 2 << 20, 256})
	if err != nil {
		t.Fatal(err)
	}
	p.wait(t, 0)
}

func TestTLSInteropCControlExchange(t *testing.T) {
	testCControlExchange(t, []string{"twice", "retained", "direct", "fragment", "create", "diff", "rejected", "input-owned", "duplicate", "wrong-id", "binding", "target", "operation", "budget", "sequence-replay", "sequence-skip", "oversize", "wrong-kind", "malformed", "truncated", "accepted-eof", "late", "expiry", "expired", "deadline", "cap", "cancel", "cancel-immediate", "write-stall", "write-cancel", "invalid", "invalid-expiry", "invalid-exec", "invalid-budget"})
}

func TestTLSInteropCExchangeFaults(t *testing.T) {
	peer := os.Getenv("STING_VMTLS_TEST_EXCHANGE_FAULT_PEER")
	if peer == "" {
		t.Skip("run test-vmtls-interop for mandatory C exchange faults")
	}
	t.Setenv("STING_VMTLS_TEST_PEER", peer)
	testCControlExchange(t, []string{"watch-setup", "watch-again", "write-partial", "write-zero", "write-over", "write-error", "exhaust-id", "exhaust-tx", "exhaust-rx", "final-id", "final-tx", "final-rx"})
}

func testCControlExchange(t *testing.T, names []string) {
	t.Helper()
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, name := range names {
		t.Run(name, func(t *testing.T) {
			p := startCTLS(t, false, client.identity(server), "loop-ready-exchange-"+name)
			grant := receiveGrant()
			grant.Policy.Contract = Contract{RequiredIsolation, 2 << 20, 256}
			ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
			defer cancel()
			stream, err := Establish(ctx, p.raw, true, server.identity(client), grant.Policy.Binding, grant.Policy.Contract)
			if err != nil {
				t.Fatal(err)
			}
			grant.Policy.Contract = stream.Agreement
			for i := range grant.Policy.Project {
				grant.Policy.Project[i], grant.Policy.Environment[i], grant.Policy.Baseline[i] = 0x44, 0x55, 0x66
			}
			var r *RequestReceiver
			var sender *ControlServer
			switch name {
			case "twice", "retained", "direct", "create", "diff", "budget", "rejected", "input-owned", "write-partial", "expiry", "deadline", "cancel", "accepted-eof", "cap":
				sender, err = NewControlServer(stream)
				if err == nil {
					r = sender.receiver
					defer sender.Close()
				}
			default:
				r, err = NewRequestReceiver(stream)
				if err == nil {
					defer r.Close()
				}
			}
			if err != nil {
				t.Fatal(err)
			}
			if strings.HasPrefix(name, "invalid") || strings.HasPrefix(name, "exhaust-") ||
				name == "expired" || name == "watch-setup" || name == "watch-again" || name == "write-zero" || name == "write-over" || name == "write-error" || name == "write-stall" || name == "write-cancel" || name == "cancel-immediate" {
				p.wait(t, 0)
				return
			}
			rounds := 1
			if name == "twice" || name == "retained" {
				rounds = 2
			}
			sequence := uint64(2)
			for round := range rounds {
				if name == "final-tx" {
					r.owner.decoder.seq.last = ^uint64(0) - 1
				} // synthetic boundary only
				var request *ReceivedRequest
				if sender != nil {
					request, err = sender.Next(context.Background(), ExchangeGrant{RequestGrant: grant, MaxFiles: 3, MaxBytes: 4096})
				} else {
					request, err = r.Next(context.Background(), grant)
				}
				wantID, wantSequence := uint64(round+1), uint64(round+3)
				if name == "final-id" {
					wantID = ^uint64(0)
				}
				if name == "final-tx" {
					wantSequence = ^uint64(0)
				}
				if err != nil || request.Header.Request != wantID || request.Header.Sequence != wantSequence {
					t.Fatal("C request commit/continuous state", err)
				}
				if name == "cap" {
					break
				}
				accepted := controlReply(t, request, ReplyAccepted, 0, sequence, nil)
				if name == "expiry" || name == "deadline" || name == "cancel" || name == "accepted-eof" {
					if sender != nil {
						err = sender.Send(context.Background(), ownedReply(request, ReplyAccepted, 0))
					} else {
						_, err = r.owner.conn.Write(accepted)
					}
					if err != nil {
						t.Fatal(err)
					}
					if name == "accepted-eof" {
						r.Close()
					}
					break
				}
				terminalSequence := sequence + 1
				if name == "direct" || name == "late" {
					accepted = nil
					terminalSequence = sequence
				}
				if name == "final-rx" {
					accepted = nil
					terminalSequence = ^uint64(0)
				}
				outcome := ReplySuccess
				if name == "rejected" {
					outcome = ReplyRejected
				}
				if sender != nil {
					if name != "direct" {
						err = sender.Send(context.Background(), ownedReply(request, ReplyAccepted, 0))
						if err != nil {
							t.Fatal(err)
						}
					}
					reply := ownedReply(request, ReplyCompleted, outcome)
					if reply.Operation == DiffSandbox {
						for i := range reply.Manifest {
							reply.Manifest[i] = 0x44
						}
						reply.Files, reply.Bytes = 3, 4096
					}
					err = sender.Send(context.Background(), reply)
					if err != nil {
						t.Fatal(err)
					}
					continue
				}
				completed := controlReply(t, request, ReplyCompleted, outcome, terminalSequence, func(reply *BrokerReply, h *Header) {
					if reply.Operation == DiffSandbox {
						for i := range reply.Manifest {
							reply.Manifest[i] = 0x44
						}
						reply.Files, reply.Bytes = 3, 4096
					}
					switch name {
					case "wrong-id":
						h.Request++
					case "binding":
						reply.Incarnation[0] ^= 1
					case "target":
						reply.Target[0] ^= 1
					case "operation":
						reply.Operation = CreateSandbox
					case "sequence-replay":
						h.Sequence = sequence
					case "sequence-skip":
						h.Sequence++
					case "wrong-kind":
						h.Kind = Request
					}
				})
				if name == "duplicate" {
					completed = controlReply(t, request, ReplyAccepted, 0, terminalSequence, nil)
				}
				if name == "oversize" {
					h, _ := EncodeHeader(Header{Kind: Reply, Length: MaxPayload, Request: request.Header.Request, Sequence: terminalSequence})
					completed = h[:]
				}
				if name == "malformed" {
					completed[HeaderSize+4] = 1
				}
				if name == "truncated" {
					completed = completed[:HeaderSize+1]
				}
				data := append(accepted, completed...)
				if name == "late" {
					data = append(data, controlReply(t, request, ReplyCompleted, ReplySuccess, terminalSequence+1, nil)...)
				}
				if name == "fragment" {
					for _, b := range data {
						_, err = r.owner.conn.Write([]byte{b})
						if err != nil {
							t.Fatal(err)
						}
					}
				} else {
					_, err = r.owner.conn.Write(data)
					if err != nil {
						t.Fatal(err)
					}
				}
				if name == "truncated" {
					r.Close()
				}
				if name == "late" {
					_, err = r.Next(context.Background(), grant)
					if err != nil {
						t.Fatal(err)
					}
				}
				sequence = terminalSequence + 1
			}
			p.wait(t, 0)
		})
	}
}

func TestTLSInteropControlExchange(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, mode := range []string{"twice", "fragment", "duplicate", "create", "diff", "budget"} {
		t.Run(mode, func(t *testing.T) {
			p := startCTLS(t, true, server.identity(client), "loop-ready-control-"+mode)
			grant := exchangeGrant()
			grant.Policy.Contract = Contract{RequiredIsolation, 1 << 20, 128}
			ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
			defer cancel()
			stream, err := Establish(ctx, p.raw, false, client.identity(server), grant.Policy.Binding, grant.Policy.Contract)
			if err != nil {
				t.Fatal(err)
			}
			c, err := NewControlExchange(stream)
			if err != nil {
				t.Fatal(err)
			}
			defer c.Close()
			request := seedRequest(DestroySandbox)
			if mode == "create" {
				request = seedRequest(CreateSandbox)
				request.Create.Contract = grant.Policy.Contract
				// Synthetic locally configured content grants, not peer fields.
				for i := range grant.Policy.Project {
					grant.Policy.Project[i], grant.Policy.Environment[i] = 0x44, 0x55
				}
			}
			if mode == "diff" || mode == "budget" {
				request = seedRequest(DiffSandbox)
				grant.Policy.Baseline = request.Baseline
				grant.MaxFiles, grant.MaxBytes = 3, 4096
				if mode == "budget" {
					grant.MaxFiles = 2
				}
			}
			reply, err := c.Call(ctx, grant, request)
			if mode == "duplicate" || mode == "budget" {
				if err != ErrExchange || reply != nil {
					t.Fatal("invalid C reply accepted", err)
				}
			} else {
				if err != nil || reply.Phase != ReplyCompleted || reply.Outcome != ReplySuccess {
					t.Fatal("C control exchange", err)
				}
				if mode == "diff" && (reply.Files != 3 || reply.Bytes != 4096 || reply.Manifest[0] != 0x44) {
					t.Fatal("C diff result changed")
				}
				if mode == "twice" {
					first := *reply
					reply, err = c.Call(ctx, grant, request)
					if err != nil || *reply != first || c.last != 2 || c.sequence != 5 || c.owner.decoder.seq.last != 5 {
						t.Fatal("C repeated call state/ownership", err)
					}
				}
			}
			p.wait(t, 0)
		})
	}
}

func TestTLSInteropOwningRequestReceiver(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	p := startCTLS(t, false, client.identity(server), "loop-ready-requests")
	grant := receiveGrant()
	grant.Policy.Contract = Contract{RequiredIsolation, 1 << 20, 128}
	ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
	defer cancel()
	stream, err := Establish(ctx, p.raw, true, server.identity(client), grant.Policy.Binding, grant.Policy.Contract)
	if err != nil {
		t.Fatal(err)
	}
	r, err := NewRequestReceiver(stream)
	if err != nil {
		t.Fatal(err)
	}
	defer r.Close()
	var first *ReceivedRequest
	for i, id := range []uint64{1, 7} {
		out, err := r.Next(ctx, grant)
		if err != nil || out.Header.Request != id || out.Header.Sequence != uint64(i+3) || out.Request.Operation != DestroySandbox {
			t.Fatal("C typed request receive", err)
		}
		if i == 0 {
			first = out
		}
	}
	out, err := r.Next(ctx, grant)
	if out != nil || err != ErrRequest || first.Header.Request != 1 || first.Request.Target != grant.Policy.Target {
		t.Fatal("C replay/owned result", err)
	}
	p.wait(t, 0)
}

func TestTLSInteropCOwningRequestReceiver(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, name := range []string{"many", "many-large", "binding", "target", "malformed", "oversize", "kind", "sequence-replay", "sequence-skip", "content", "grant-expire", "expired", "deadline", "cap", "cancel", "invalid", "invalid-expiry", "invalid-binding", "invalid-target", "invalid-mask", "invalid-default", "truncated"} {
		t.Run(name, func(t *testing.T) {
			mode := "loop-ready-receive-" + name
			p := startCTLS(t, true, server.identity(client), mode)
			grant := receiveGrant()
			contract := Contract{RequiredIsolation, 1 << 20, 128}
			ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
			defer cancel()
			stream, err := Establish(ctx, p.raw, false, client.identity(server), grant.Policy.Binding, contract)
			if err != nil {
				t.Fatal(err)
			}
			// Keep raw open for timeout tests; waiting for C also verifies that
			// cancellation does not depend on Go writing a TLS close_notify.
			data := requestBytes(t, 1, 3, nil)
			switch name {
			case "many":
				for _, b := range data {
					_, err = stream.Conn.Write([]byte{b})
					if err != nil {
						t.Fatal(err)
					}
				}
				data = append(requestBytes(t, 7, 4, nil), requestBytes(t, 7, 5, nil)...)
			case "many-large":
				data = requestBytes(t, 1, 3, func(r *BrokerRequest) {
					r.Exec.Cwd, r.Exec.Env = "", nil
					r.Exec.Argv = []string{"x", strings.Repeat("x", 32768), strings.Repeat("x", 32768), strings.Repeat("x", 32768), strings.Repeat("x", 32719)}
				})
				data = append(data, requestBytes(t, 7, 4, nil)...)
				data = append(data, requestBytes(t, 7, 5, nil)...)
			case "binding":
				data = requestBytes(t, 1, 3, func(r *BrokerRequest) { r.Incarnation[0] ^= 1 })
			case "target":
				data = requestBytes(t, 1, 3, func(r *BrokerRequest) { r.Target[0] ^= 1 })
			case "malformed":
				data[HeaderSize+2] = 1
			case "oversize":
				h, err := EncodeHeader(Header{Kind: Request, Length: MaxPayload, Request: 1, Sequence: 3})
				if err != nil {
					t.Fatal(err)
				}
				data = h[:]
			case "kind":
				data[5] = byte(Reply)
			case "sequence-replay":
				data = requestBytes(t, 1, 2, nil)
			case "sequence-skip":
				data = requestBytes(t, 1, 4, nil)
			case "content":
				data = requestBytes(t, 1, 3, func(r *BrokerRequest) { *r = seedRequest(DiffSandbox) })
			case "grant-expire", "deadline", "cancel":
				data = data[:HeaderSize+1] // stall within payload, not just header
			case "cap", "expired", "invalid", "invalid-expiry", "invalid-binding", "invalid-target", "invalid-mask", "invalid-default":
				data = nil
			case "truncated":
				p.raw.Close()
				data = nil
			}
			if len(data) != 0 {
				_, err = stream.Conn.Write(data)
				if err != nil {
					t.Fatal(err)
				}
			}
			p.wait(t, 0)
		})
	}
}

func TestTLSInteropCRequestReceiverWatchFaults(t *testing.T) {
	peer := os.Getenv("STING_VMTLS_TEST_FAULT_PEER")
	if peer == "" {
		t.Skip("run test-vmtls-interop for real C receive watch fault checks")
	}
	t.Setenv("STING_VMTLS_TEST_PEER", peer)
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, name := range []string{"watch-setup", "watch-again"} {
		t.Run(name, func(t *testing.T) {
			p := startCTLS(t, true, server.identity(client), "loop-ready-receive-"+name)
			grant := receiveGrant()
			ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
			defer cancel()
			_, err := Establish(ctx, p.raw, false, client.identity(server), grant.Policy.Binding, Contract{RequiredIsolation, 1 << 20, 128})
			if err != nil {
				t.Fatal(err)
			}
			p.wait(t, 0)
		})
	}
}

func startCTLS(t *testing.T, server bool, identity TLSIdentity, mode string) *cTLSPeer {
	t.Helper()
	return startCTLSWithExtra(t, server, identity, mode, nil)
}

// Extra files are synthetic fixture synchronization only, never host resources
// or production protocol bytes. Caller closes its copies after start returns.
func startCTLSWithExtra(t *testing.T, server bool, identity TLSIdentity, mode string, extra []*os.File) *cTLSPeer {
	t.Helper()
	helper := os.Getenv("STING_VMTLS_TEST_PEER")
	if helper == "" {
		t.Skip("C interoperability requires STING_VMTLS_TEST_PEER; run make test-vmtls-interop")
	}
	root := t.TempDir()
	for name, data := range map[string][]byte{"local.pem": identity.CertificatePEM, "key.pem": identity.PrivateKeyPEM, "peer.pem": identity.PeerCertificatePEM} {
		err := os.WriteFile(filepath.Join(root, name), data, 0600)
		if err != nil {
			t.Fatal(err)
		}
	}
	fds, err := unix.Socketpair(unix.AF_UNIX, unix.SOCK_STREAM, 0)
	if err != nil {
		t.Fatal(err)
	}
	unix.CloseOnExec(fds[0])
	unix.CloseOnExec(fds[1])
	a, b := os.NewFile(uintptr(fds[0]), "go-peer"), os.NewFile(uintptr(fds[1]), "c-peer")
	raw, err := net.FileConn(a)
	a.Close()
	if err != nil {
		b.Close()
		t.Fatal(err)
	}
	role := "client"
	if server {
		role = "server"
	}
	ctx, cancel := context.WithTimeout(context.Background(), 12*time.Second)
	p := &cTLSPeer{raw: raw}
	p.cmd = exec.CommandContext(ctx, helper, role, filepath.Join(root, "local.pem"), filepath.Join(root, "key.pem"), filepath.Join(root, "peer.pem"), identity.PeerName, mode)
	p.cmd.ExtraFiles = append([]*os.File{b}, extra...)
	// No host credentials/SSH agent/proxy environment are inherited. Invalid
	// ambient CA paths also prove this transport uses its private pinned store.
	p.cmd.Env = []string{"PATH=/usr/bin:/bin", "SSL_CERT_FILE=/nonexistent-sting-ca", "SSL_CERT_DIR=/nonexistent-sting-ca"}
	p.cmd.Stdout, p.cmd.Stderr = &p.out, &p.errout
	err = p.cmd.Start()
	b.Close()
	if err != nil {
		raw.Close()
		cancel()
		t.Fatal(err)
	}
	t.Cleanup(func() {
		raw.Close()
		cancel()
		if !p.waited {
			p.cmd.Process.Kill()
			p.cmd.Wait()
		}
	})
	return p
}

func (p *cTLSPeer) wait(t *testing.T, code int) {
	t.Helper()
	err := p.cmd.Wait()
	p.waited = true
	if p.cmd.ProcessState.ExitCode() != code || (code == 0 && err != nil) {
		t.Fatalf("C peer exit: %v; stdout=%s stderr=%s", err, p.out.String(), p.errout.String())
	}
	if strings.Contains(p.errout.String(), "AddressSanitizer") || strings.Contains(p.errout.String(), "runtime error:") {
		t.Fatalf("C sanitizer failed: %s", p.errout.String())
	}
}

func TestTLSInteropMutualFraming(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, cServer := range []bool{true, false} {
		name := "C-client-Go-server"
		cIdentity, goIdentity := client.identity(server), server.identity(client)
		if cServer {
			name = "Go-client-C-server"
			cIdentity, goIdentity = server.identity(client), client.identity(server)
		}
		t.Run(name, func(t *testing.T) {
			runInteropEcho(t, cServer, cIdentity, goIdentity)
		})
	}
}

func runInteropEcho(t *testing.T, cServer bool, cIdentity, goIdentity TLSIdentity) {
	t.Helper()
	runInteropEchoMode(t, cServer, cIdentity, goIdentity, "echo")
}

func runInteropEchoMode(t *testing.T, cServer bool, cIdentity, goIdentity TLSIdentity, mode string) {
	t.Helper()
	p := startCTLS(t, cServer, cIdentity, mode)
	ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
	defer cancel()
	version2 := strings.HasPrefix(mode, "v2-") || strings.HasPrefix(mode, "loop-v2-")
	authenticate := AuthenticatedTLS
	protocol := BrokerALPN
	if version2 {
		authenticate, protocol = AuthenticatedTLS2, BrokerALPN2
	}
	conn, err := authenticate(ctx, p.raw, !cServer, goIdentity)
	if err != nil {
		p.wait(t, 0)
		t.Fatal(err)
	}
	if conn.ConnectionState().NegotiatedProtocol != protocol {
		t.Fatal("wrong explicit ALPN")
	}
	conn.SetDeadline(time.Now().Add(3 * time.Second))
	data := wire(t, 1, "a\x00ü")
	if version2 {
		data = wire2Frame(t, Data, 1, []byte("a\x00ü"))
	}
	if strings.HasSuffix(mode, "echo-cleanup") {
		conn.SetDeadline(time.Now().Add(8 * time.Second))
	}
	if cServer {
		_, err = conn.Write(data)
		if err != nil {
			t.Fatal(err)
		}
	}
	var frame Frame
	if version2 {
		frame, err = NewDecoder2(conn).ReadFrame()
	} else {
		frame, err = NewDecoder(conn).ReadFrame()
	}
	if err != nil || !bytes.Equal(frame.Payload, []byte("a\x00ü")) {
		t.Fatalf("interoperable frame: %q (%v)", frame.Payload, err)
	}
	if !cServer {
		_, err = conn.Write(data)
		if err != nil {
			t.Fatal(err)
		}
	}
	p.wait(t, 0)
	if p.out.String() != "authenticated\n" {
		t.Fatal("C peer did not authenticate")
	}
}

func TestTLSInteropLoopOwnership(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	t.Run("successful-deadline-cleanup", func(t *testing.T) {
		runInteropEchoMode(t, true, server.identity(client), client.identity(server), "loop-echo-cleanup")
	})
	for _, cServer := range []bool{true, false} {
		name := "C-client"
		cID, gID := client.identity(server), server.identity(client)
		if cServer {
			name = "C-server"
			cID, gID = server.identity(client), client.identity(server)
		}
		t.Run(name, func(t *testing.T) { runInteropEchoMode(t, cServer, cID, gID, "loop-echo") })
	}
	for _, mode := range []string{"loop-deadline", "loop-cancel", "loop-cancel-pending"} {
		t.Run(mode, func(t *testing.T) {
			p := startCTLS(t, true, server.identity(client), mode)
			// Leave the peer dormant: the real loop must enforce expiry or cancel,
			// detach callbacks, and safely reuse the closed descriptor number.
			p.wait(t, 0)
			if p.out.Len() != 0 {
				t.Fatal("unauthenticated peer reached application I/O")
			}
			p.raw.SetReadDeadline(time.Now().Add(time.Second))
			var one [1]byte
			_, err := p.raw.Read(one[:])
			if err == nil || errors.Is(err, os.ErrDeadlineExceeded) {
				t.Fatal("loop did not close failed transport:", err)
			}
		})
	}
	t.Run("rejected-peer", func(t *testing.T) {
		replacement := newTLSFixture(t, "frontend.sting.invalid", false)
		p := startCTLS(t, true, server.identity(client), "loop-reject")
		ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
		defer cancel()
		conn, _ := AuthenticatedTLS(ctx, p.raw, false, replacement.identity(server))
		if conn != nil {
			conn.SetReadDeadline(time.Now().Add(time.Second))
			var one [1]byte
			_, err := conn.Read(one[:])
			if err == nil || errors.Is(err, os.ErrDeadlineExceeded) {
				t.Fatal("loop accepted wrong client")
			}
		}
		p.wait(t, 0)
		if p.out.Len() != 0 {
			t.Fatal("rejected peer reached application I/O")
		}
	})
	t.Run("disconnected-peer", func(t *testing.T) {
		p := startCTLS(t, true, server.identity(client), "loop-reject")
		p.raw.Close()
		p.wait(t, 0)
		if p.out.Len() != 0 {
			t.Fatal("disconnected peer reached application I/O")
		}
	})
}

func issuedTLSFixture(t *testing.T, name string, issuer *tlsFixture) tlsFixture {
	t.Helper()
	public, private, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	serial, err := rand.Int(rand.Reader, new(big.Int).Lsh(big.NewInt(1), 128))
	if err != nil {
		t.Fatal(err)
	}
	template := &x509.Certificate{SerialNumber: serial, Subject: pkix.Name{CommonName: name}, DNSNames: []string{name},
		NotBefore: time.Now().Add(-time.Hour), NotAfter: time.Now().Add(time.Hour),
		KeyUsage:    x509.KeyUsageDigitalSignature,
		ExtKeyUsage: []x509.ExtKeyUsage{x509.ExtKeyUsageClientAuth, x509.ExtKeyUsageServerAuth}}
	parent, signer := template, crypto.Signer(private)
	if issuer == nil {
		template.IsCA, template.BasicConstraintsValid = true, true
		template.KeyUsage |= x509.KeyUsageCertSign
	} else {
		block, _ := pem.Decode(issuer.cert)
		parent, err = x509.ParseCertificate(block.Bytes)
		if err != nil {
			t.Fatal(err)
		}
		key, err := tls.X509KeyPair(issuer.cert, issuer.key)
		if err != nil {
			t.Fatal(err)
		}
		signer = key.PrivateKey.(crypto.Signer)
	}
	der, err := x509.CreateCertificate(rand.Reader, template, parent, public, signer)
	if err != nil {
		t.Fatal(err)
	}
	key, err := x509.MarshalPKCS8PrivateKey(private)
	if err != nil {
		t.Fatal(err)
	}
	return tlsFixture{cert: pem.EncodeToMemory(&pem.Block{Type: "CERTIFICATE", Bytes: der}),
		key: pem.EncodeToMemory(&pem.Block{Type: "PRIVATE KEY", Bytes: key}), name: name}
}

func TestTLSInteropCExactPinAndDirectLeafTrust(t *testing.T) {
	clientCA := issuedTLSFixture(t, "frontend.sting.invalid", nil)
	serverCA := issuedTLSFixture(t, "broker.sting.invalid", nil)
	client := issuedTLSFixture(t, clientCA.name, &clientCA)
	server := issuedTLSFixture(t, serverCA.name, &serverCA)
	for _, cServer := range []bool{true, false} {
		t.Run(stringRole(cServer)+"/pinned-issued-leaf", func(t *testing.T) {
			cID, gID := client.identity(server), server.identity(client)
			if cServer {
				cID, gID = server.identity(client), client.identity(server)
			}
			runInteropEcho(t, cServer, cID, gID)
		})
		t.Run(stringRole(cServer)+"/chain-valid-replacement", func(t *testing.T) {
			// The offered leaf is signed by the trusted CA but is not the exact
			// pinned certificate. Standard chain validation alone would allow it.
			cID, gID := client.identity(serverCA), server.identity(client)
			if cServer {
				cID, gID = server.identity(clientCA), client.identity(server)
			}
			p := startCTLS(t, cServer, cID, "echo")
			ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
			defer cancel()
			AuthenticatedTLS(ctx, p.raw, !cServer, gID)
			p.wait(t, 1)
			if p.out.Len() != 0 {
				t.Fatal("C accepted a chain-valid leaf instead of the exact pin")
			}
		})
	}
}

func TestTLSInteropRejectsIdentityMismatch(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	otherClient := newTLSFixture(t, client.name, false)
	otherServer := newTLSFixture(t, server.name, false)
	expiredClient := newTLSFixture(t, client.name, true)
	expiredServer := newTLSFixture(t, server.name, true)
	for _, tc := range []struct {
		name     string
		cServer  bool
		cID, gID TLSIdentity
		goReject bool
	}{
		{"C-rejects-server-pin", false, client.identity(server), otherServer.identity(client), false},
		{"C-rejects-client-pin", true, server.identity(client), otherClient.identity(server), false},
		{"Go-rejects-server-pin", true, otherServer.identity(client), client.identity(server), true},
		{"Go-rejects-client-pin", false, otherClient.identity(server), server.identity(client), true},
		{"C-rejects-expired-server", false, client.identity(expiredServer), expiredServer.identity(client), false},
		{"C-rejects-expired-client", true, server.identity(expiredClient), expiredClient.identity(server), false},
	} {
		t.Run(tc.name, func(t *testing.T) {
			p := startCTLS(t, tc.cServer, tc.cID, "echo")
			ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
			defer cancel()
			conn, err := AuthenticatedTLS(ctx, p.raw, !tc.cServer, tc.gID)
			if tc.goReject && (err != ErrTLSAuth || conn != nil) {
				t.Fatalf("Go verifier accepted mismatched identity: %v", err)
			}
			p.wait(t, 1)
			if !tc.goReject && p.out.Len() != 0 {
				t.Fatal("C verifier exposed application I/O before authentication")
			}
		})
	}
}

func TestTLSInteropCRejectsProtocolDowngrades(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, cServer := range []bool{true, false} {
		for _, mode := range []string{"TLS12", "wrong-ALPN", "missing-ALPN", "missing-cert"} {
			t.Run(stringRole(cServer)+"/"+mode, func(t *testing.T) {
				cID, gID := client.identity(server), server.identity(client)
				if cServer {
					cID, gID = server.identity(client), client.identity(server)
				}
				p := startCTLS(t, cServer, cID, "echo")
				cfg, err := pinnedTLSConfig(gID)
				if err != nil {
					t.Fatal(err)
				}
				// This deliberately weakened fixture must not reject first in
				// Go's policy callback and mask a missing C-side policy check.
				cfg.VerifyConnection = nil
				switch mode {
				case "TLS12":
					cfg.MinVersion, cfg.MaxVersion = tls.VersionTLS12, tls.VersionTLS12
				case "wrong-ALPN":
					cfg.NextProtos = []string{"unrelated/1"}
				case "missing-ALPN":
					cfg.NextProtos = nil
				case "missing-cert":
					cfg.Certificates = nil
				}
				ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
				defer cancel()
				var conn *tls.Conn
				if cServer {
					conn = tls.Client(p.raw, cfg)
				} else {
					conn = tls.Server(p.raw, cfg)
				}
				conn.HandshakeContext(ctx)
				p.wait(t, 1)
				if p.out.Len() != 0 {
					t.Fatal("C accepted an unrelated or downgraded transport")
				}
			})
		}
	}
}

func stringRole(server bool) string {
	if server {
		return "C-server"
	}
	return "C-client"
}

func TestTLSInteropCPreauthClosureAndDeadline(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, mode := range []string{"preauth-read", "preauth-write", "preauth-ready", "closed-peer", "deadline", "concurrent-init"} {
		t.Run(mode, func(t *testing.T) {
			p := startCTLS(t, mode == "deadline", client.identity(server), mode)
			if mode == "closed-peer" {
				ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
				defer cancel()
				_, err := AuthenticatedTLS(ctx, p.raw, true, server.identity(client))
				if err != nil {
					t.Fatal("could not establish peer-reset fixture:", err)
				}
				p.raw.Close()
			}
			started := time.Now()
			p.wait(t, 0)
			if mode == "deadline" && (time.Since(started) < 4*time.Second || time.Since(started) > 9*time.Second) {
				t.Fatal("C handshake deadline not enforced")
			}
			if p.out.Len() != 0 {
				t.Fatal("unauthenticated C peer exposed application I/O")
			}
		})
	}
}

func TestTLSInteropCConfigurationFailureClosesConnection(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, change := range []func(*TLSIdentity){
		func(i *TLSIdentity) { i.PeerName = "wrong.sting.invalid" },
		func(i *TLSIdentity) { i.PeerName = "*.sting.invalid" },
		func(i *TLSIdentity) { i.PeerName = "Broker.sting.invalid" },
		func(i *TLSIdentity) { i.PrivateKeyPEM = server.key },
		func(i *TLSIdentity) { i.PrivateKeyPEM = []byte("fixture-secret-invalid-key") },
		func(i *TLSIdentity) { i.PrivateKeyPEM = append([]byte("garbage"), client.key...) },
		func(i *TLSIdentity) { i.CertificatePEM = append([]byte("garbage"), client.cert...) },
		func(i *TLSIdentity) { i.PrivateKeyPEM = bytes.Repeat([]byte{'x'}, MaxIdentityPEM+1) },
		func(i *TLSIdentity) {
			i.PrivateKeyPEM = pem.EncodeToMemory(&pem.Block{Type: "RSA PRIVATE KEY", Headers: map[string]string{"Proc-Type": "4,ENCRYPTED"}, Bytes: []byte("fixture-secret")})
		},
		func(i *TLSIdentity) { i.PeerCertificatePEM = append(append([]byte{}, server.cert...), client.cert...) },
		func(i *TLSIdentity) { i.PeerCertificatePEM = append([]byte("garbage"), server.cert...) },
	} {
		id := client.identity(server)
		change(&id)
		for _, mode := range []string{"echo", "loop-echo"} {
			p := startCTLS(t, false, id, mode)
			p.wait(t, 1)
			p.raw.SetReadDeadline(time.Now().Add(time.Second))
			var one [1]byte
			_, err := p.raw.Read(one[:])
			if err == nil || errors.Is(err, os.ErrDeadlineExceeded) || p.out.Len() != 0 || strings.Contains(p.errout.String(), "fixture-secret") {
				t.Fatal("C configuration failure did not close/redact transport")
			}
		}
	}
}

// Test-only composition driver. Production identity bootstrap, capability
// enforcement probes, operation dispatch and cancellation are separate work.
func driveInteropHello(conn *tls.Conn, h *HelloNegotiator, corruptAck bool) (result error) {
	return driveInteropHelloDecoder(conn, h, corruptAck, NewDecoder(conn))
}

func driveInteropHelloDecoder(conn *tls.Conn, h *HelloNegotiator, corruptAck bool, decoder *Decoder) (result error) {
	defer func() {
		if result != nil {
			h.Abort()
		}
	}()
	conn.SetDeadline(time.Now().Add(3 * time.Second))
	for !h.Ready() {
		frame, err := h.Next()
		if err != nil {
			return err
		}
		if frame != nil {
			if corruptAck && frame.Payload[1] == 2 {
				frame.Payload[119] ^= 1
			}
			header, err := EncodeHeader(frame.Header)
			if err != nil {
				return err
			}
			p := append(header[:], frame.Payload...)
			for len(p) > 0 {
				n, err := conn.Write(p)
				if err != nil {
					return err
				}
				if n == 0 {
					return io.ErrNoProgress
				}
				p = p[n:]
			}
			err = h.Sent()
			if err != nil {
				return err
			}
			if h.Ready() {
				break
			}
		}
		incoming, err := decoder.ReadFrame()
		if err != nil {
			return err
		}
		err = h.Receive(incoming)
		if err != nil {
			return err
		}
	}
	return nil
}

func TestTLSInteropRequestBeforeHelloRejected(t *testing.T) {
	for _, mode := range []string{"hello", "loop-ready"} {
		t.Run(mode, func(t *testing.T) { testInteropRequestBeforeHello(t, mode) })
	}
}

func testInteropRequestBeforeHello(t *testing.T, mode string) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	p := startCTLS(t, true, server.identity(client), mode)
	ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
	defer cancel()
	conn, err := AuthenticatedTLS(ctx, p.raw, false, client.identity(server))
	if err != nil {
		t.Fatal(err)
	}
	conn.SetDeadline(time.Now().Add(3 * time.Second))
	header, err := EncodeHeader(Header{Kind: Request, Length: 1, Request: 1, Sequence: 1})
	if err != nil {
		t.Fatal(err)
	}
	n, err := conn.Write(append(header[:], 'x'))
	if err != nil || n != HeaderSize+1 {
		t.Fatal("request write failed:", err)
	}
	p.wait(t, 1)
	if p.out.String() != "authenticated\n" {
		t.Fatal("C reached readiness without hello")
	}
	var one [1]byte
	_, err = conn.Read(one[:])
	if err == nil || errors.Is(err, os.ErrDeadlineExceeded) {
		t.Fatal("premature request did not close transport:", err)
	}
}

func TestTLSInteropPartialConfirmationCannotBecomeReady(t *testing.T) {
	for _, mode := range []string{"hello", "loop-ready"} {
		t.Run(mode, func(t *testing.T) { testInteropPartialConfirmation(t, mode) })
	}
}

func testInteropPartialConfirmation(t *testing.T, mode string) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	p := startCTLS(t, true, server.identity(client), mode)
	ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
	defer cancel()
	conn, err := AuthenticatedTLS(ctx, p.raw, false, client.identity(server))
	if err != nil {
		t.Fatal(err)
	}
	conn.SetDeadline(time.Now().Add(3 * time.Second))
	c, _ := helloPair(t)
	_, err = rand.Read(c.msg.client[:])
	if err != nil {
		t.Fatal(err)
	}
	offer := helloNext(t, c)
	header, err := EncodeHeader(offer.Header)
	if err != nil {
		t.Fatal(err)
	}
	n, err := conn.Write(append(header[:], offer.Payload...))
	if err != nil || n != HeaderSize+HelloSize || c.Sent() != nil {
		t.Fatal("offer write failed:", err)
	}
	ack, err := NewDecoder(conn).ReadFrame()
	if err != nil || c.Receive(ack) != nil {
		t.Fatal("ack failed:", err)
	}
	confirm := helloNext(t, c)
	header, err = EncodeHeader(confirm.Header)
	if err != nil {
		t.Fatal(err)
	}
	_, err = conn.Write(append(header[:], confirm.Payload[:HelloSize/2]...))
	if err != nil {
		t.Fatal(err)
	}
	c.Abort()
	p.raw.Close()
	if c.Ready() || c.Sent() != ErrHello {
		t.Fatal("incomplete/cancelled write revived readiness")
	}
	p.wait(t, 1)
	if strings.Contains(p.out.String(), "ready") {
		t.Fatal("C became ready on partial confirmation")
	}
}

func TestTLSInteropHelloReadinessAndContract(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, transport := range []string{"hello", "loop-ready"} {
		for _, mode := range []string{"C-server", "C-client", "wrong-binding", "unsupported-host-no-swap", "changed-grant"} {
			t.Run(transport+"/"+mode, func(t *testing.T) {
				cServer := mode != "C-client" && mode != "changed-grant"
				cID, gID := client.identity(server), server.identity(client)
				if cServer {
					cID, gID = server.identity(client), client.identity(server)
				}
				p := startCTLS(t, cServer, cID, transport)
				ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
				defer cancel()
				conn, err := AuthenticatedTLS(ctx, p.raw, !cServer, gID)
				if err != nil {
					t.Fatal(err)
				}
				var binding Binding
				for i := range binding.Session {
					binding.Session[i], binding.Incarnation[i] = 0x11, 0x22
				}
				if mode == "wrong-binding" {
					binding.Incarnation[0] ^= 1
				}
				var nonce [32]byte
				_, err = rand.Read(nonce[:])
				if err != nil {
					t.Fatal(err)
				}
				contract := Contract{RequiredIsolation, 1 << 20, 128}
				if mode == "unsupported-host-no-swap" {
					contract.Capabilities |= HostNoSwap
				}
				var hello *HelloNegotiator
				if cServer {
					hello, err = NewClientHello(binding, contract, nonce)
				} else {
					hello, err = NewServerHello(binding, Contract{RequiredIsolation, 2 << 20, 256}, nonce)
				}
				if err != nil {
					t.Fatal(err)
				}
				err = driveInteropHello(conn, hello, mode == "changed-grant")
				if mode != "C-client" && mode != "C-server" {
					if err == nil || hello.Ready() {
						t.Fatal("invalid hello reached protocol readiness")
					}
					p.raw.Close()
					p.wait(t, 1)
					if strings.Contains(p.out.String(), "ready") {
						t.Fatal("C accepted an invalid hello")
					}
					return
				}
				if err != nil || !hello.Ready() {
					t.Fatalf("hello did not become ready: %v", err)
				}
				agreement, err := hello.Agreement()
				if err != nil || agreement != contract {
					t.Fatal("negotiated contract changed")
				}
				p.wait(t, 0)
				if p.out.String() != "authenticated\nready\n" {
					t.Fatal("C readiness fence not reached")
				}
			})
		}
	}
}

func TestTLSInteropReadinessLoopFragmentsAndBufferedApplication(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	p := startCTLS(t, true, server.identity(client), "loop-ready-data")
	ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
	defer cancel()
	conn, err := AuthenticatedTLS(ctx, p.raw, false, client.identity(server))
	if err != nil {
		t.Fatal(err)
	}
	conn.SetDeadline(time.Now().Add(3 * time.Second))
	c, _ := helloPair(t)
	_, err = rand.Read(c.msg.client[:])
	if err != nil {
		t.Fatal(err)
	}
	encode := func(frame Frame) []byte {
		header, err := EncodeHeader(frame.Header)
		if err != nil {
			t.Fatal(err)
		}
		return append(header[:], frame.Payload...)
	}
	write := func(data []byte) {
		n, err := conn.Write(data)
		if err != nil || n != len(data) {
			t.Fatal("fragment write failed:", err)
		}
	}
	offer := encode(helloNext(t, c))
	// More TLS records than an arbitrary event-loop work-iteration cap. TLS
	// can buffer plaintext while the underlying fd is no longer readable.
	for i := range offer {
		write(offer[i : i+1])
	}
	if c.Sent() != nil {
		t.Fatal("offer commit failed")
	}
	decoder := NewDecoder(conn)
	ack, err := decoder.ReadFrame()
	if err != nil || c.Receive(ack) != nil {
		t.Fatal("ack failed:", err)
	}
	confirm := encode(helloNext(t, c))
	for i := 0; i < len(confirm)-1; i++ {
		write(confirm[i : i+1])
	}
	request := encode(Frame{Header: Header{Kind: Request, Length: 1, Request: 1, Sequence: 3}, Payload: []byte{'x'}})
	// The final confirmation byte and following request share one TLS record.
	// Readiness must neither swallow application bytes nor reset the decoder.
	write(append(confirm[len(confirm)-1:], request...))
	if c.Sent() != nil || !c.Ready() {
		t.Fatal("confirmation commit failed")
	}
	reply, err := decoder.ReadFrame()
	if err != nil || reply.Kind != Reply || reply.Sequence != 2 || reply.Request != 1 || !bytes.Equal(reply.Payload, []byte{'x'}) {
		t.Fatal("buffered application bytes/sequence lost:", err)
	}
	p.wait(t, 0)
}

func TestTLSInteropReadinessLoopRejectsHeaderBeforePayload(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, header := range []Header{
		{Kind: Hello, Length: 65536, Sequence: 1},
		{Kind: Hello, Length: HelloSize - 1, Sequence: 1},
		{Kind: Request, Length: MaxPayload, Request: 1, Sequence: 1},
		{Kind: Hello, Length: HelloSize, Sequence: 2},
	} {
		p := startCTLS(t, true, server.identity(client), "loop-ready-reject")
		ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
		conn, err := AuthenticatedTLS(ctx, p.raw, false, client.identity(server))
		cancel()
		if err != nil {
			t.Fatal(err)
		}
		conn.SetWriteDeadline(time.Now().Add(time.Second))
		raw, err := EncodeHeader(header)
		if err != nil {
			t.Fatal(err)
		}
		n, err := conn.Write(raw[:])
		if err != nil || n != HeaderSize {
			t.Fatal("header write failed:", err)
		}
		// No payload is supplied. The C peer must reject, not stall until its
		// deadline or allocate the advertised application-frame payload.
		p.wait(t, 0)
		if p.out.String() != "authenticated\n" {
			t.Fatal("invalid header reached readiness")
		}
	}
}

func TestTLSInteropEstablishTransfersReadyStream(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	fixture, _ := helloPair(t)
	for _, cServer := range []bool{true, false} {
		t.Run(stringRole(cServer), func(t *testing.T) {
			cID, gID := client.identity(server), server.identity(client)
			contract := Contract{RequiredIsolation, 2 << 20, 256}
			if cServer {
				cID, gID = server.identity(client), client.identity(server)
				contract = fixture.msg.Contract
			}
			p := startCTLS(t, cServer, cID, "loop-ready-data")
			ctx, cancel := context.WithCancel(context.Background())
			defer cancel()
			stream, err := Establish(ctx, p.raw, !cServer, gID, fixture.msg.Binding, contract)
			if err != nil {
				t.Fatal("production Go/C readiness failed:", err)
			}
			cancel() // successful transfer must have disarmed the old owner
			if stream.Agreement != fixture.msg.Contract {
				t.Fatal("agreement changed")
			}
			stream.Conn.SetDeadline(time.Now().Add(time.Second))
			kind := Request
			if !cServer {
				kind = Reply
			}
			header, err := EncodeHeader(Header{Kind: kind, Length: 1, Request: 1, Sequence: stream.NextSequence})
			if err != nil {
				t.Fatal(err)
			}
			write := func() {
				n, err := stream.Conn.Write(append(header[:], 'x'))
				if err != nil || n != HeaderSize+1 {
					t.Fatal("transferred connection write failed:", err)
				}
			}
			if cServer {
				write()
			}
			frame, err := stream.Decoder.ReadFrame()
			if err != nil || frame.Request != 1 || frame.Channel != 0 || !bytes.Equal(frame.Payload, []byte{'x'}) ||
				(cServer && (frame.Kind != Reply || frame.Sequence != 2)) || (!cServer && (frame.Kind != Request || frame.Sequence != 3)) {
				t.Fatal("continuous stream handoff failed:", err)
			}
			if !cServer {
				write()
			}
			p.wait(t, 0)
			if p.out.String() != "authenticated\nready\n" {
				t.Fatal("C readiness owner failed")
			}
		})
	}
	for _, mode := range []string{"binding", "host-no-swap", "identity", "cancelled"} {
		t.Run(mode, func(t *testing.T) {
			p := startCTLS(t, true, server.identity(client), "loop-ready")
			binding, contract, identity := fixture.msg.Binding, fixture.msg.Contract, client.identity(server)
			ctx, cancel := context.WithCancel(context.Background())
			defer cancel()
			if mode == "binding" {
				binding.Incarnation[0] ^= 1
			}
			if mode == "host-no-swap" {
				contract.Capabilities |= HostNoSwap
			}
			if mode == "identity" {
				identity.PeerName = "wrong.sting.invalid"
			}
			if mode == "cancelled" {
				cancel()
			}
			stream, err := Establish(ctx, p.raw, false, identity, binding, contract)
			if err == nil || stream != nil {
				t.Fatal("invalid establishment exposed a stream")
			}
			if mode == "cancelled" && err != context.Canceled {
				t.Fatal("cancelled establishment lost context error")
			}
			p.wait(t, 1)
			if strings.Contains(p.out.String(), "ready") {
				t.Fatal("C accepted invalid establishment")
			}
		})
	}
}

func TestTLSInteropReadinessLoopLifecycle(t *testing.T) {
	client := newTLSFixture(t, "frontend.sting.invalid", false)
	server := newTLSFixture(t, "broker.sting.invalid", false)
	for _, mode := range []string{"loop-ready-data", "loop-ready-cleanup", "loop-ready-deadline", "loop-ready-cancel"} {
		roles := []bool{true}
		if mode == "loop-ready-data" {
			roles = append(roles, false)
		}
		for _, cServer := range roles {
			role := "C-server"
			cID, gID := server.identity(client), client.identity(server)
			if !cServer {
				role = "C-client"
				cID, gID = client.identity(server), server.identity(client)
			}
			t.Run(mode+"/"+role, func(t *testing.T) {
				p := startCTLS(t, cServer, cID, mode)
				ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
				defer cancel()
				conn, err := AuthenticatedTLS(ctx, p.raw, !cServer, gID)
				if err != nil {
					t.Fatal(err)
				}
				if mode == "loop-ready-deadline" || mode == "loop-ready-cancel" {
					p.wait(t, 0)
					if p.out.String() != "authenticated\n" {
						t.Fatal("stalled/cancelled hello reached readiness")
					}
					conn.SetReadDeadline(time.Now().Add(time.Second))
					var one [1]byte
					_, err = conn.Read(one[:])
					if err == nil || errors.Is(err, os.ErrDeadlineExceeded) {
						t.Fatal("hello did not close failed transport:", err)
					}
					return
				}
				c, s := helloPair(t)
				h := c
				if !cServer {
					h = s
				}
				if cServer {
					_, err = rand.Read(h.msg.client[:])
				} else {
					_, err = rand.Read(h.msg.server[:])
				}
				if err != nil {
					t.Fatal(err)
				}
				decoder := NewDecoder(conn)
				err = driveInteropHelloDecoder(conn, h, false, decoder)
				if err != nil {
					t.Fatal("hello failed:", err)
				}
				if mode == "loop-ready-data" {
					kind, sequence := Request, uint64(3)
					if !cServer {
						kind, sequence = Reply, 2
					}
					header, err := EncodeHeader(Header{Kind: kind, Length: 1, Request: 1, Sequence: sequence})
					if err != nil {
						t.Fatal(err)
					}
					write := func() {
						n, err := conn.Write(append(header[:], 'x'))
						if err != nil || n != HeaderSize+1 {
							t.Fatal("post-hello write failed:", err)
						}
					}
					if cServer {
						write()
					}
					frame, err := decoder.ReadFrame()
					if err != nil || frame.Request != 1 || frame.Channel != 0 || !bytes.Equal(frame.Payload, []byte{'x'}) ||
						(cServer && (frame.Kind != Reply || frame.Sequence != 2)) || (!cServer && (frame.Kind != Request || frame.Sequence != 3)) {
						t.Fatal("post-hello sequence/bytes lost:", err)
					}
					if !cServer {
						write()
					}
				}
				p.wait(t, 0)
				if p.out.String() != "authenticated\nready\n" {
					t.Fatal("C readiness transfer failed")
				}
			})
		}
	}
}
