package auth

import (
	"bufio"
	"context"
	"crypto/rand"
	"crypto/sha1"
	"crypto/tls"
	"encoding/base64"
	"encoding/binary"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/url"
	"os"
	"os/signal"
	"strings"
	"sync"
	"syscall"
	"unicode/utf8"
	"unsafe"

	"github.com/lambda-run/Sting/term"
)

const bridgeLimit = 1 << 20

// Validate against the public terminal protocol, never the private resolver API.
// Registry membership is authoritative on the host; native code keeps no copy.
func bridgeArguments(args []string) ([]string, error) {
	if len(args) == 0 || len(args) > 12 {
		return nil, errors.New("auth bridge: invalid argument count")
	}
	command := args[0]
	switch command {
	case "providers", "accounts", "login", "logout", "usage", "check":
	default:
		return nil, errors.New("auth bridge permits only providers/accounts/login/logout/usage/check")
	}
	seen := make(map[string]bool)
	provider := ""
	flags := []string{}
	for i := 1; i < len(args); i++ {
		arg := args[i]
		for _, c := range arg {
			if c < 32 || c == 127 {
				return nil, errors.New("auth bridge: control character in argument")
			}
		}
		if strings.HasPrefix(arg, "--") {
			if seen[arg] {
				return nil, errors.New("auth bridge: duplicate option")
			}
			seen[arg] = true
			switch {
			case arg == "--json":
			case arg == "--headless" && command == "login":
			case arg == "--all" && command == "logout":
			case arg == "--account" && command == "logout":
				i++
				if i >= len(args) {
					return nil, errors.New("auth bridge: missing account")
				}
				account := args[i]
				if account == "" || strings.HasPrefix(account, "-") || len(account) > 256 || strings.ContainsAny(account, "/\\") {
					return nil, errors.New("auth bridge: invalid account")
				}
				for _, c := range account {
					if c < 32 || c == 127 {
						return nil, errors.New("auth bridge: invalid account")
					}
				}
				flags = append(flags, arg, account)
				continue
			default:
				return nil, fmt.Errorf("auth bridge: nonsemantic argument %q", arg)
			}
			flags = append(flags, arg)
			continue
		}
		if provider != "" || !(command == "login" || command == "logout" || command == "accounts" || command == "check") || len(arg) > 128 || !ValidProvider(arg) || !asciiAlnum(arg[0]) {
			return nil, errors.New("auth bridge: invalid provider argument")
		}
		provider = arg
	}
	if (command == "login" || command == "logout") && provider == "" {
		return nil, errors.New("auth bridge: command requires a provider")
	}
	if seen["--all"] && seen["--account"] {
		return nil, errors.New("auth bridge: --all conflicts with --account")
	}
	argv := []string{command}
	if provider != "" {
		argv = append(argv, provider)
	}
	return append(argv, flags...), nil
}

func asciiAlnum(c byte) bool {
	return c >= 'a' && c <= 'z' || c >= 'A' && c <= 'Z' || c >= '0' && c <= '9'
}

// Each transport owns exactly one socket. Writes are serialized, bounded and
// synchronous so an unresponsive peer cannot grow an input queue.
type bridgeSocket struct {
	net.Conn
	reader *bufio.Reader
	mu     sync.Mutex
}

func dialBridge(ctx context.Context, endpoint, token string) (*bridgeSocket, error) {
	u, err := url.Parse(endpoint)
	if err != nil || (u.Scheme != "ws" && u.Scheme != "wss") || u.Hostname() == "" || u.User != nil || u.Fragment != "" || len(endpoint) > 4096 {
		return nil, errors.New("auth bridge: invalid ws(s) URL")
	}
	if len(token) < 24 || len(token) > 4096 {
		return nil, errors.New("auth bridge: capability must contain 24..4096 bytes")
	}
	for _, c := range token {
		if c <= 32 || c == 127 {
			return nil, errors.New("auth bridge: invalid capability")
		}
	}
	port := u.Port()
	if port == "" {
		if u.Scheme == "wss" {
			port = "443"
		} else {
			port = "80"
		}
	}
	conn, err := (&net.Dialer{}).DialContext(ctx, "tcp", net.JoinHostPort(u.Hostname(), port))
	if err != nil {
		return nil, err
	}
	rawConn := conn
	stop := context.AfterFunc(ctx, func() { rawConn.Close() })
	ok := false
	defer func() {
		stop()
		if !ok {
			conn.Close()
		}
	}()
	if u.Scheme == "wss" {
		t := tls.Client(conn, &tls.Config{ServerName: u.Hostname(), MinVersion: tls.VersionTLS12})
		{
			err := t.HandshakeContext(ctx)
			if err != nil {
				return nil, err
			}
		}
		conn = t
	}
	var nonce [16]byte
	{
		_, err := rand.Read(nonce[:])
		if err != nil {
			return nil, err
		}
	}
	key := base64.StdEncoding.EncodeToString(nonce[:])
	req := &http.Request{Method: "GET", URL: u, Host: u.Host, Header: http.Header{"Upgrade": {"websocket"}, "Connection": {"Upgrade"}, "Sec-Websocket-Version": {"13"}, "Sec-Websocket-Key": {key}, "Authorization": {"Bearer " + token}}}
	{
		err := req.Write(conn)
		if err != nil {
			return nil, err
		}
	}
	reader := bufio.NewReaderSize(conn, 32768)
	// Bound the entire upgrade response independently of buffered frame bytes.
	head := make([]byte, 0, 1024)
	for len(head) < 32768 {
		b, e := reader.ReadByte()
		if e != nil {
			return nil, e
		}
		head = append(head, b)
		if len(head) >= 4 && string(head[len(head)-4:]) == "\r\n\r\n" {
			break
		}
	}
	if !strings.HasSuffix(string(head), "\r\n\r\n") {
		return nil, errors.New("auth bridge: oversized upgrade response")
	}
	response, err := http.ReadResponse(bufio.NewReader(strings.NewReader(string(head))), req)
	if err != nil {
		return nil, err
	}
	digest := sha1.Sum([]byte(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"))
	if response.StatusCode != 101 || !strings.EqualFold(response.Header.Get("Upgrade"), "websocket") || !headerToken(response.Header.Get("Connection"), "upgrade") || response.Header.Get("Sec-WebSocket-Accept") != base64.StdEncoding.EncodeToString(digest[:]) || response.Header.Get("Sec-WebSocket-Extensions") != "" || response.Header.Get("Sec-WebSocket-Protocol") != "" {
		return nil, errors.New("auth bridge: rejected or invalid WebSocket upgrade")
	}
	ok = true
	return &bridgeSocket{Conn: conn, reader: reader}, nil
}

func headerToken(value, token string) bool {
	for _, s := range strings.Split(value, ",") {
		if strings.EqualFold(strings.TrimSpace(s), token) {
			return true
		}
	}
	return false
}

func (s *bridgeSocket) frame(op byte, data []byte) error {
	s.mu.Lock()
	defer s.mu.Unlock()
	if len(data) > bridgeLimit {
		return errors.New("auth bridge: oversized outgoing frame")
	}
	var header [14]byte
	header[0] = 0x80 | op
	n := 2
	if len(data) < 126 {
		header[1] = 0x80 | byte(len(data))
	} else if len(data) <= 65535 {
		header[1] = 0xfe
		binary.BigEndian.PutUint16(header[2:4], uint16(len(data)))
		n = 4
	} else {
		header[1] = 0xff
		binary.BigEndian.PutUint64(header[2:10], uint64(len(data)))
		n = 10
	}
	{
		_, err := rand.Read(header[n : n+4])
		if err != nil {
			return err
		}
	}
	// Payloads are owned JSON or ping buffers; mask in place, without a copy.
	for i := range data {
		data[i] ^= header[n+i%4]
	}
	{
		err := bridgeWrite(s.Conn, header[:n+4])
		if err != nil {
			return err
		}
	}
	return bridgeWrite(s.Conn, data)
}

func bridgeWrite(w io.Writer, data []byte) error {
	for len(data) > 0 {
		n, e := w.Write(data)
		if e != nil {
			return e
		}
		if n == 0 {
			return io.ErrShortWrite
		}
		data = data[n:]
	}
	return nil
}
func (s *bridgeSocket) send(value any) error {
	data, err := json.Marshal(value)
	if err != nil {
		return err
	}
	return s.frame(1, data)
}

func (s *bridgeSocket) message() ([]byte, error) {
	var message []byte
	fragmented := false
	for {
		var h [2]byte
		{
			_, err := io.ReadFull(s.reader, h[:])
			if err != nil {
				return nil, err
			}
		}
		op := h[0] & 15
		final := h[0]&128 != 0
		n := uint64(h[1] & 127)
		if h[0]&0x70 != 0 || h[1]&128 != 0 {
			return nil, errors.New("auth bridge: invalid server frame")
		}
		if n == 126 {
			var b [2]byte
			{
				_, err := io.ReadFull(s.reader, b[:])
				if err != nil {
					return nil, err
				}
			}
			n = uint64(binary.BigEndian.Uint16(b[:]))
			if n < 126 {
				return nil, errors.New("auth bridge: noncanonical length")
			}
		} else if n == 127 {
			var b [8]byte
			{
				_, err := io.ReadFull(s.reader, b[:])
				if err != nil {
					return nil, err
				}
			}
			n = binary.BigEndian.Uint64(b[:])
			if n <= 65535 {
				return nil, errors.New("auth bridge: noncanonical length")
			}
		}
		if n > bridgeLimit || op < 8 && n > uint64(bridgeLimit-len(message)) || op >= 8 && (!final || n > 125) {
			return nil, errors.New("auth bridge: frame exceeds protocol bounds")
		}
		payload := make([]byte, int(n))
		{
			_, err := io.ReadFull(s.reader, payload)
			if err != nil {
				return nil, err
			}
		}
		switch op {
		case 8:
			if len(payload) == 1 {
				return nil, errors.New("auth bridge: invalid close frame")
			}
			if len(payload) >= 2 {
				code := binary.BigEndian.Uint16(payload)
				if code < 1000 || code >= 5000 || code == 1004 || code == 1005 || code == 1006 || code == 1015 || code >= 1016 && code < 3000 || !utf8.Valid(payload[2:]) {
					return nil, errors.New("auth bridge: invalid close frame")
				}
			}
			return nil, errors.New("auth bridge closed before command completion")
		case 9:
			{
				err := s.frame(10, payload)
				if err != nil {
					return nil, err
				}
			}
			continue
		case 10:
			continue
		case 1:
			if fragmented {
				return nil, errors.New("auth bridge: nested fragmented message")
			}
			fragmented = true
		case 0:
			if !fragmented {
				return nil, errors.New("auth bridge: unexpected continuation")
			}
		default:
			return nil, errors.New("auth bridge: unsupported frame opcode")
		}
		if message == nil {
			message = payload
		} else {
			message = append(message, payload...)
		}
		if final {
			if !utf8.Valid(message) {
				return nil, errors.New("auth bridge: invalid UTF-8")
			}
			return message, nil
		}
	}
}

// poll does not change the caller's descriptor flags or close caller-owned IO.
// Its short wait makes signal/context cancellation interrupt backpressure too.
func bridgePoll(ctx context.Context, fd int, events int16) error {
	p := struct {
		fd              int32
		events, revents int16
	}{fd: int32(fd), events: events}
	for {
		{
			err := ctx.Err()
			if err != nil {
				return err
			}
		}
		n, _, e := syscall.Syscall(syscall.SYS_POLL, uintptr(unsafe.Pointer(&p)), 1, 50)
		if e == syscall.EINTR {
			continue
		}
		if e != 0 {
			return e
		}
		if n != 0 {
			if p.revents&32 != 0 {
				return syscall.EBADF
			}
			return nil
		}
	}
}

func bridgeOutput(ctx context.Context, out io.Writer, data []byte) error {
	{
		f, ok := out.(*os.File)
		if ok {
			for len(data) > 0 {
				{
					err := bridgePoll(ctx, int(f.Fd()), 4)
					if err != nil {
						return err
					}
				}
				n := len(data)
				if n > 4096 {
					n = 4096
				}
				count, err := syscall.Write(int(f.Fd()), data[:n])
				if err == syscall.EINTR {
					continue
				}
				if err != nil {
					return err
				}
				if count == 0 {
					return io.ErrShortWrite
				}
				data = data[count:]
			}
			return nil
		}
	}
	return bridgeWrite(out, data)
}

func bridgeSize(out io.Writer) (int, int) {
	{
		f, ok := out.(*os.File)
		if ok {
			rows, cols, err := term.GetSize(int(f.Fd()))
			if err == nil && rows != 0 && cols != 0 {
				return int(cols), int(rows)
			}
		}
	}
	return 80, 24
}

type bridgeSignal syscall.Signal

func (s bridgeSignal) Error() string { return "auth bridge interrupted" }

func (r *Resolver) runBridge(parent context.Context, args []string, in io.Reader, out, diagnostic io.Writer) int {
	ctx, cancel := context.WithCancelCause(parent)
	defer cancel(nil)
	signals := make(chan os.Signal, 4)
	signal.Notify(signals, syscall.SIGINT, syscall.SIGTERM, syscall.SIGWINCH)
	defer signal.Stop(signals)
	resize := make(chan struct{}, 1)
	watchDone := make(chan struct{})
	defer func() { cancel(nil); <-watchDone }()
	go func() {
		defer close(watchDone)
		for {
			select {
			case <-ctx.Done():
				return
			case sig := <-signals:
				if sig == syscall.SIGWINCH {
					select {
					case resize <- struct{}{}:
					default:
					}
				} else {
					cancel(bridgeSignal(sig.(syscall.Signal)))
					return
				}
			}
		}
	}()
	code, err := r.bridgeSession(ctx, args, in, out, resize)
	var sig bridgeSignal
	if errors.As(context.Cause(ctx), &sig) {
		return 128 + int(sig)
	}
	if parent.Err() != nil {
		return 130
	}
	if err != nil {
		fmt.Fprintln(diagnostic, "sting-auth:", err)
		return 1
	}
	return code
}

func (r *Resolver) bridgeSession(ctx context.Context, args []string, in io.Reader, out io.Writer, resize <-chan struct{}) (int, error) {
	argv, err := bridgeArguments(args)
	if err != nil {
		return 1, err
	}
	socket, err := dialBridge(ctx, r.getenv("STING_AUTH_BRIDGE_URL"), r.getenv("STING_AUTH_BRIDGE_TOKEN"))
	if err != nil {
		return 1, err
	}
	ctx, cancel := context.WithCancel(ctx)
	stop := context.AfterFunc(ctx, func() { socket.Close() })
	var workers sync.WaitGroup
	var restore func()
	defer func() {
		cancel()
		socket.Close()
		stop()
		workers.Wait()
		if restore != nil {
			restore()
		}
	}()
	cols, rows := bridgeSize(out)
	{
		err := socket.send(struct {
			Type string   `json:"type"`
			Argv []string `json:"argv"`
			Cols int      `json:"cols"`
			Rows int      `json:"rows"`
		}{"start", argv, cols, rows})
		if err != nil {
			return 1, err
		}
	}
	{
		f, ok := in.(*os.File)
		if ok {
			{
				original, err := term.GetTermios(int(f.Fd()))
				if err == nil {
					raw := term.RawMode(*original)
					{
						err := term.SetTermios(int(f.Fd()), &raw)
						if err != nil {
							return 1, err
						}
					}
					restore = func() {
						for {
							if term.SetTermios(int(f.Fd()), original) != syscall.EINTR {
								return
							}
						}
					}
				}
			}
		}
	}
	inputErr := make(chan error, 1)
	workers.Add(1)
	go func() {
		defer workers.Done()
		if in == nil {
			return
		}
		buffer := make([]byte, 4096)
		for {
			if ctx.Err() != nil {
				return
			}
			{
				f, ok := in.(*os.File)
				if ok {
					{
						err := bridgePoll(ctx, int(f.Fd()), 1)
						if err != nil {
							return
						}
					}
				} else {
					_, ok := in.(interface{ Len() int })
					if !ok {
						inputErr <- errors.New("auth bridge: input must be a file or bounded memory reader")
						return
					}
				}
			}
			n, err := in.Read(buffer)
			if n > 0 {
				{
					err := socket.send(struct {
						Type string `json:"type"`
						Data string `json:"data"`
					}{"stdin", base64.StdEncoding.EncodeToString(buffer[:n])})
					if err != nil {
						inputErr <- err
						return
					}
				}
			}
			if err == io.EOF {
				return
			}
			if err != nil {
				inputErr <- err
				return
			}
			if n == 0 {
				return
			}
		}
	}()
	type result struct {
		data []byte
		err  error
	}
	messages := make(chan result)
	workers.Add(1)
	go func() {
		defer workers.Done()
		for {
			data, err := socket.message()
			select {
			case messages <- result{data, err}:
			case <-ctx.Done():
				return
			}
			if err != nil {
				return
			}
		}
	}()
	for {
		select {
		case <-ctx.Done():
			return 1, ctx.Err()
		case err := <-inputErr:
			return 1, err
		case <-resize:
			cols, rows := bridgeSize(out)
			{
				err := socket.send(struct {
					Type string `json:"type"`
					Cols int    `json:"cols"`
					Rows int    `json:"rows"`
				}{"resize", cols, rows})
				if err != nil {
					return 1, err
				}
			}
		case result := <-messages:
			if result.err != nil {
				return 1, result.err
			}
			var message struct {
				Type    string  `json:"type"`
				Data    *string `json:"data"`
				Code    *int    `json:"code"`
				Message string  `json:"message"`
			}
			{
				err := json.Unmarshal(result.data, &message)
				if err != nil {
					return 1, err
				}
			}
			switch message.Type {
			case "stdout":
				if message.Data == nil {
					return 1, errors.New("auth bridge: missing stdout data")
				}
				data, err := base64.StdEncoding.Strict().DecodeString(*message.Data)
				if err != nil {
					return 1, err
				}
				{
					err := bridgeOutput(ctx, out, data)
					if err != nil {
						return 1, err
					}
				}
			case "exit":
				if message.Code == nil || *message.Code < 0 || *message.Code > 255 {
					return 1, errors.New("auth bridge: invalid exit status")
				}
				return *message.Code, nil
			case "error":
				if message.Message == "" {
					message.Message = "host auth bridge failed"
				}
				return 1, errors.New(message.Message)
			default:
				return 1, errors.New("auth bridge: unknown terminal message")
			}
		}
	}
}
