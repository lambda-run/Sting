// Package session hosts a multiplayer Sting session on a Unix socket
// (spec/protocol.md §3). Humans and agents connect, say hello, and from
// then on exchange Envelopes as JSON Lines: everything published on the
// actor bus is broadcast to every member through a bounded per-member
// queue, and every envelope a member sends is stamped with that member's
// principal and routed to the addressed actor (default "ui").
package session

import (
	"bufio"
	"context"
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"syscall"
	"time"

	"github.com/lambda-run/Sting/actor"
	"github.com/lambda-run/Sting/types"
)

// Version is the protocol version sent in hello.
const Version = "1"

// DefaultTarget receives inbound envelopes that name no actor.
const DefaultTarget = "ui"

// queueLen is the per-member broadcast queue (spec default 4096) and
// slowGrace how long a dropped slow consumer's in-flight write may take.
var (
	queueLen  = 4096
	slowGrace = 2 * time.Second
)

const (
	helloTimeout = 10 * time.Second
	readChunk    = 64 << 10
)

// SocketPath returns $XDG_RUNTIME_DIR/sting/<session>.sock, or
// /tmp/sting-<uid>/<session>.sock when XDG_RUNTIME_DIR is unset.
func SocketPath(session string) string {
	dir := os.Getenv("XDG_RUNTIME_DIR")
	if dir != "" {
		return filepath.Join(dir, "sting", session+".sock")
	}
	return filepath.Join(os.TempDir(), "sting-"+strconv.Itoa(os.Getuid()), session+".sock")
}

// Authorize is the peer check of the owner's Unix socket: only the uid
// that owns the session may connect.
func Authorize(peerUID, ownerUID uint32) error {
	if peerUID != ownerUID {
		return fmt.Errorf("session: peer uid %d is not the session owner (uid %d)", peerUID, ownerUID)
	}
	return nil
}

// ValidPrincipal checks the "human:<name>" / "agent:<name>" form.
func ValidPrincipal(p string) error {
	kind, name, ok := strings.Cut(p, ":")
	if !ok || (kind != "human" && kind != "agent") || name == "" {
		return fmt.Errorf("session: principal %q must be human:<name> or agent:<name>", p)
	}
	for _, r := range name {
		if r < 0x20 || r == 0x7f {
			return fmt.Errorf("session: principal %q contains control characters", p)
		}
	}
	return nil
}

// inbound lists what a member may submit; everything else (stream output,
// verdicts, membership events) only ever comes from the session itself.
var inbound = map[types.Kind]bool{
	types.KindInput:    true,
	types.KindAsk:      true,
	types.KindSpawn:    true,
	types.KindDiff:     true,
	types.KindApply:    true,
	types.KindControl:  true,
	types.KindJudgeReq: true,
	types.KindPTYInput: true,
	types.KindResize:   true,
}

type member struct {
	info types.Member
	conn *net.UnixConn
	q    chan types.Envelope
	kick chan struct{} // closed when the member must go
	once sync.Once
	slow bool // set before kick when the queue overflowed
}

// disconnect makes the member go. A slow consumer's in-flight write gets
// slowGrace to complete before it fails, so a peer that never reads
// cannot pin the writer.
func (m *member) disconnect(slow bool) {
	m.once.Do(func() {
		m.slow = slow
		if slow {
			m.conn.SetWriteDeadline(time.Now().Add(slowGrace))
		}
		close(m.kick)
	})
}

type server struct {
	sys     *actor.System
	session string
	cwd     string
	local   string // principal of the in-process terminal; "" when headless
	owner   uint32
	userNS  string // readlink /proc/self/ns/user
	self    types.Address

	mu      sync.Mutex
	members map[*member]struct{}
	wg      sync.WaitGroup
}

// Serve hosts session on a Unix socket at path until ctx is done. local is
// the principal of the terminal running in this process ("" when there is
// none): it is listed as a member and counts as taken when principals are
// assigned. The socket directory is created 0700 (an existing one must be
// a directory owned by this uid with no group/other access); a stale
// socket is replaced, a live one is an error.
func Serve(ctx context.Context, sys *actor.System, path, session, cwd, local string) error {
	ownNS, err := UserNamespace(os.Getpid())
	if err != nil {
		return err
	}
	ln, err := listen(path)
	if err != nil {
		return err
	}
	s := &server{
		sys:     sys,
		session: session,
		cwd:     cwd,
		local:   local,
		owner:   uint32(os.Getuid()),
		userNS:  ownNS,
		self:    types.Address{Actor: "session"},
		members: map[*member]struct{}{},
	}
	stop := make(chan struct{})
	s.wg.Add(1)
	go s.fanout(stop)
	go func() {
		<-ctx.Done()
		ln.Close()
	}()
	for {
		conn, err := ln.AcceptUnix()
		if err != nil {
			break
		}
		s.wg.Add(1)
		go s.handle(conn)
	}
	os.Remove(path)
	close(stop)
	s.mu.Lock()
	for m := range s.members {
		m.disconnect(false)
	}
	s.mu.Unlock()
	s.wg.Wait()
	if ctx.Err() != nil {
		return nil
	}
	return errors.New("session: listener closed")
}

func listen(path string) (*net.UnixListener, error) {
	dir := filepath.Dir(path)
	err := os.MkdirAll(dir, 0o700)
	if err != nil {
		return nil, err
	}
	fi, err := os.Lstat(dir)
	if err != nil {
		return nil, err
	}
	st, ok := fi.Sys().(*syscall.Stat_t)
	if !fi.IsDir() || !ok || st.Uid != uint32(os.Getuid()) || fi.Mode().Perm()&0o077 != 0 {
		return nil, fmt.Errorf("session: socket directory %s must be a directory owned by uid %d with mode 0700", dir, os.Getuid())
	}
	_, err = os.Lstat(path)
	if err == nil {
		c, derr := net.DialTimeout("unix", path, time.Second)
		if derr == nil {
			c.Close()
			return nil, fmt.Errorf("session: %s is already being served", path)
		}
		err = os.Remove(path)
		if err != nil {
			return nil, err
		}
	}
	return net.ListenUnix("unix", &net.UnixAddr{Name: path, Net: "unix"})
}

// fanout copies the actor bus into every member's queue without blocking.
func (s *server) fanout(stop <-chan struct{}) {
	defer s.wg.Done()
	for {
		events, cancel := s.sys.Subscribe(queueLen, nil)
		lost := false
		for !lost {
			select {
			case env, ok := <-events:
				if !ok {
					lost = true
					break
				}
				s.broadcast(env)
			case <-stop:
				cancel()
				return
			}
		}
		cancel()
		s.broadcast(types.New(s.self, types.Address{}, "", types.Error{
			Code: "overflow", Message: "session bus subscription overflowed; events were lost", Retryable: true,
		}))
	}
}

// broadcast queues env for every member; a member whose queue is full is
// disconnected as a slow consumer.
func (s *server) broadcast(env types.Envelope) {
	s.mu.Lock()
	defer s.mu.Unlock()
	for m := range s.members {
		select {
		case m.q <- env:
		default:
			m.disconnect(true)
		}
	}
}

func (s *server) handle(conn *net.UnixConn) {
	defer s.wg.Done()
	defer conn.Close()
	peer, err := PeerCred(conn)
	if err == nil {
		defer peer.Close()
		err = Authorize(peer.UID, s.owner)
	}
	if err != nil {
		writeOne(conn, types.New(s.self, types.Address{}, "", types.Error{Code: "denied", Message: err.Error()}))
		return
	}
	err = s.sameNamespace(peer)
	if err != nil {
		writeOne(conn, types.New(s.self, types.Address{}, "", types.Error{Code: "foreign_namespace", Message: err.Error()}))
		return
	}
	r := bufio.NewReaderSize(conn, readChunk)
	conn.SetReadDeadline(time.Now().Add(helloTimeout))
	first, err := ReadEnvelope(r)
	if err != nil {
		writeOne(conn, types.New(s.self, types.Address{}, "", types.Error{Code: "bad_hello", Message: err.Error()}))
		return
	}
	hello, ok := first.Body.(types.Hello)
	if !ok {
		writeOne(conn, types.New(s.self, types.Address{}, "", types.Error{Code: "bad_hello", Message: "first envelope must be hello, got " + string(first.Kind)}))
		return
	}
	err = ValidPrincipal(hello.Principal)
	if err != nil {
		writeOne(conn, types.New(s.self, types.Address{}, "", types.Error{Code: "bad_hello", Message: err.Error()}))
		return
	}
	conn.SetReadDeadline(time.Time{})

	s.mu.Lock()
	m := &member{
		info: types.Member{Principal: s.unique(hello.Principal), Client: hello.Client},
		conn: conn,
		q:    make(chan types.Envelope, queueLen),
		kick: make(chan struct{}),
	}
	members := make([]types.Member, 0, len(s.members)+2)
	if s.local != "" {
		members = append(members, types.Member{Principal: s.local, Client: "sting/tty"})
	}
	for x := range s.members {
		members = append(members, x.info)
	}
	members = append(members, m.info)
	welcome := types.New(s.self, types.Address{Actor: m.info.Principal}, first.Op, types.Welcome{Session: s.session, Cwd: s.cwd, Members: members, Principal: m.info.Principal})
	welcome.Cause = first.ID
	m.q <- welcome
	s.members[m] = struct{}{}
	s.mu.Unlock()
	s.sys.Publish(types.New(s.self, types.Address{}, "", types.MemberEvent{Member: m.info, Joined: true}))

	done := make(chan struct{})
	go func() {
		s.write(m)
		close(done)
	}()
	s.read(m, r)
	m.disconnect(false)
	<-done
	s.mu.Lock()
	delete(s.members, m)
	s.mu.Unlock()
	s.sys.Publish(types.New(s.self, types.Address{}, "", types.MemberEvent{Member: m.info, Joined: false}))
}

// unique returns p, or p#N with the smallest N ≥ 2 that neither a member
// nor the local terminal uses. Callers hold s.mu.
func (s *server) unique(p string) string {
	taken := func(q string) bool {
		if q == s.local {
			return true
		}
		for m := range s.members {
			if m.info.Principal == q {
				return true
			}
		}
		return false
	}
	q := p
	for n := 2; taken(q); n++ {
		q = p + "#" + strconv.Itoa(n)
	}
	return q
}

// read routes the member's envelopes until EOF or disconnect.
func (s *server) read(m *member, r *bufio.Reader) {
	for {
		env, err := ReadEnvelope(r)
		if err != nil {
			var bad *BadLineError
			if errors.As(err, &bad) {
				s.reply(m, env, "bad_envelope", err.Error(), false)
				continue
			}
			return
		}
		if !inbound[env.Kind] {
			s.reply(m, env, "denied", fmt.Sprintf("members may not submit %s", env.Kind), false)
			continue
		}
		env.Principal = m.info.Principal
		env.From = types.Address{Actor: m.info.Principal}
		if env.To.Actor == "" {
			env.To = types.Address{Actor: DefaultTarget}
		}
		err = s.sys.Send(env)
		switch {
		case err == nil:
		case errors.Is(err, actor.ErrFull):
			s.reply(m, env, "full", err.Error(), true)
		case errors.Is(err, actor.ErrStale):
			// The actor system already published error{stale}.
		case errors.Is(err, actor.ErrNoActor):
			s.reply(m, env, "no_actor", err.Error(), false)
		default:
			s.reply(m, env, "rejected", err.Error(), false)
		}
	}
}

// reply queues an error for one member only.
func (s *server) reply(m *member, cause types.Envelope, code, msg string, retryable bool) {
	e := types.New(s.self, types.Address{Actor: m.info.Principal}, cause.Op, types.Error{Code: code, Message: msg, Retryable: retryable})
	e.Cause = cause.ID
	select {
	case m.q <- e:
	default:
		m.disconnect(true)
	}
}

// write drains the member's queue onto the socket, flushing whenever the
// queue runs empty. On a slow-consumer kick it gives the peer a short
// grace period to finish the line in flight, then sends
// error{slow_consumer} and hangs up.
func (s *server) write(m *member) {
	w := bufio.NewWriterSize(m.conn, readChunk)
	defer m.conn.Close()
	for {
		select {
		case <-m.kick:
			s.hangup(m, w)
			return
		default:
		}
		select {
		case env := <-m.q:
			line, err := types.Encode(env)
			if err != nil {
				continue
			}
			_, err = w.Write(line)
			if err == nil && len(m.q) == 0 {
				err = w.Flush()
			}
			if err != nil {
				m.disconnect(false)
				return
			}
		case <-m.kick:
			s.hangup(m, w)
			return
		}
	}
}

// hangup tells a slow consumer why it is being dropped (within the grace
// deadline set by disconnect); queued envelopes are discarded.
func (s *server) hangup(m *member, w *bufio.Writer) {
	if !m.slow {
		return
	}
	msg := fmt.Sprintf("disconnected: more than %d envelopes queued", queueLen)
	line, err := types.Encode(types.New(s.self, types.Address{Actor: m.info.Principal}, "", types.Error{Code: "slow_consumer", Message: msg}))
	if err != nil {
		return
	}
	_, err = w.Write(line)
	if err == nil {
		w.Flush()
	}
}

func writeOne(conn net.Conn, env types.Envelope) {
	line, err := types.Encode(env)
	if err != nil {
		return
	}
	conn.SetWriteDeadline(time.Now().Add(time.Second))
	conn.Write(line)
}

// BadLineError is a line that was read completely but did not decode; the
// stream itself is still in sync.
type BadLineError struct{ Err error }

func (e *BadLineError) Error() string { return e.Err.Error() }
func (e *BadLineError) Unwrap() error { return e.Err }

// ReadEnvelope reads one JSON line (at most types.MaxLine bytes; longer
// lines are skipped and rejected without being parsed) and decodes it.
func ReadEnvelope(r *bufio.Reader) (types.Envelope, error) {
	var line []byte
	tooLong := false
	for {
		chunk, err := r.ReadSlice('\n')
		if !tooLong {
			if len(line)+len(chunk) > types.MaxLine+1 {
				tooLong, line = true, nil
			} else {
				line = append(line, chunk...)
			}
		}
		if err == nil {
			break
		}
		if errors.Is(err, bufio.ErrBufferFull) {
			continue
		}
		if err == io.EOF && len(line) > 0 && !tooLong {
			return types.Envelope{}, io.ErrUnexpectedEOF
		}
		return types.Envelope{}, err
	}
	if tooLong {
		return types.Envelope{}, &BadLineError{fmt.Errorf("session: line longer than %d bytes", types.MaxLine)}
	}
	env, err := types.Decode(line)
	if err != nil {
		return types.Envelope{}, &BadLineError{err}
	}
	return env, nil
}

// Client is a connected session member.
type Client struct {
	conn *net.UnixConn
	r    *bufio.Reader
	wmu  sync.Mutex
	self types.Address
}

// Dial connects to the session at path and performs the hello/welcome
// handshake.
func Dial(path string, hello types.Hello) (*Client, types.Welcome, error) {
	if hello.Version == "" {
		hello.Version = Version
	}
	conn, err := net.DialUnix("unix", nil, &net.UnixAddr{Name: path, Net: "unix"})
	if err != nil {
		return nil, types.Welcome{}, err
	}
	c := &Client{conn: conn, r: bufio.NewReaderSize(conn, readChunk), self: types.Address{Actor: hello.Principal}}
	// The server may refuse (denied, foreign_namespace) before reading
	// hello and close the socket, failing this write with EPIPE; its
	// refusal is still readable, so read the reply either way.
	sendErr := c.Send(types.New(c.self, types.Address{Actor: "session"}, "", hello))
	conn.SetReadDeadline(time.Now().Add(helloTimeout))
	env, err := c.Recv()
	conn.SetReadDeadline(time.Time{})
	if err == nil {
		b, refused := env.Body.(types.Error)
		if refused {
			conn.Close()
			return nil, types.Welcome{}, fmt.Errorf("session: refused: %s: %s", b.Code, b.Message)
		}
	}
	if sendErr != nil {
		conn.Close()
		return nil, types.Welcome{}, fmt.Errorf("session: hello: %w", sendErr)
	}
	if err != nil {
		conn.Close()
		return nil, types.Welcome{}, fmt.Errorf("session: handshake: %w", err)
	}
	w, ok := env.Body.(types.Welcome)
	if ok {
		if w.Principal != "" {
			c.self = types.Address{Actor: w.Principal}
		}
		return c, w, nil
	}
	conn.Close()
	return nil, types.Welcome{}, fmt.Errorf("session: handshake: unexpected %s", env.Kind)
}

// Send writes one envelope. Principal and From are stamped by the server.
func (c *Client) Send(env types.Envelope) error {
	line, err := types.Encode(env)
	if err != nil {
		return err
	}
	c.wmu.Lock()
	defer c.wmu.Unlock()
	_, err = c.conn.Write(line)
	return err
}

// Recv reads the next envelope. It must be called from one goroutine.
func (c *Client) Recv() (types.Envelope, error) {
	return ReadEnvelope(c.r)
}

// Close hangs up.
func (c *Client) Close() error {
	return c.conn.Close()
}
