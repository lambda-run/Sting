package auth

import (
	"bufio"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"strings"
	"sync"
	"syscall"
	"time"
)

const maxResolverFrame = 1 << 20

type resolverProcess struct {
	cmd         *exec.Cmd
	stdin       io.WriteCloser
	stdout      io.ReadCloser
	scanner     *bufio.Scanner
	done        chan struct{}
	exitErr     error
	closeOnce   sync.Once
	path        string
	environment map[string]string
	sequence    uint32
}

type resolverRequest struct {
	ID            uint32 `json:"id"`
	Provider      string `json:"provider"`
	All           bool   `json:"all"`
	Session       string `json:"session,omitempty"`
	RejectedToken string `json:"rejected_token,omitempty"`
}

// These pipes, not any model/HTTP capability, authorize access-only credential
// resolution. No resolver endpoint exists on a public or guest-facing gateway.
func (r *Resolver) resolverBackend() (*resolverProcess, error) {
	path, err := r.HelperPath()
	if err != nil {
		return nil, err
	}
	r.mu.Lock()
	current := r.backend
	if current != nil && current.path == path && r.sameResolverEnvironment(current.environment) {
		select {
		case <-current.done:
		default:
			r.mu.Unlock()
			return current, nil
		}
	}
	r.backend = nil
	r.mu.Unlock()
	if current != nil {
		current.Close()
	}
	cmd, err := r.command(context.Background(), []string{"resolve-server", "--stdio"})
	if err != nil {
		return nil, err
	}
	cmd.SysProcAttr = &syscall.SysProcAttr{Setpgid: true}
	server := &resolverProcess{cmd: cmd, path: path, done: make(chan struct{}), environment: make(map[string]string, len(cmd.Env))}
	for _, entry := range cmd.Env {
		key, value, _ := strings.Cut(entry, "=")
		server.environment[key] = value
	}
	server.stdin, err = cmd.StdinPipe()
	if err != nil {
		return nil, err
	}
	server.stdout, err = cmd.StdoutPipe()
	if err != nil {
		server.stdin.Close()
		return nil, err
	}
	cmd.Stderr = os.Stderr
	server.scanner = bufio.NewScanner(server.stdout)
	server.scanner.Buffer(make([]byte, 64<<10), maxResolverFrame)
	err = cmd.Start()
	if err != nil {
		server.stdin.Close()
		server.stdout.Close()
		return nil, fmt.Errorf("auth: starting private resolver: %w", err)
	}
	go func() {
		server.exitErr = cmd.Wait()
		close(server.done)
	}()
	r.mu.Lock()
	r.backend = server
	r.mu.Unlock()
	return server, nil
}

func (r *Resolver) sameResolverEnvironment(snapshot map[string]string) bool {
	for key, value := range snapshot {
		if key != "STING_AUTH_IMPORT_LEGACY" && r.getenv(key) != value {
			return false
		}
	}
	for _, entry := range os.Environ() {
		key, _, _ := strings.Cut(entry, "=")
		_, known := snapshot[key]
		if key != "STING_AUTH_IMPORT_LEGACY" && !known && r.getenv(key) != "" {
			return false
		}
	}
	return true
}

func (r *Resolver) discardResolver(server *resolverProcess) {
	r.mu.Lock()
	if r.backend == server {
		r.backend = nil
	}
	r.mu.Unlock()
	server.Close()
}

func (r *Resolver) resolveIPC(ctx context.Context, request resolverRequest) (json.RawMessage, error) {
	ctx, cancel := context.WithTimeout(ctx, 2*time.Minute)
	defer cancel()
	select {
	case r.resolveGate <- struct{}{}:
	case <-ctx.Done():
		return nil, ctx.Err()
	}
	defer func() { <-r.resolveGate }()
	if ctx.Err() != nil {
		return nil, ctx.Err()
	}
	server, err := r.resolverBackend()
	if err != nil {
		return nil, err
	}
	server.sequence++
	if server.sequence == 0 {
		server.sequence++
	}
	request.ID = server.sequence
	frame, err := json.Marshal(request)
	if err != nil {
		return nil, err
	}
	if len(frame)+1 > maxResolverFrame {
		clear(frame)
		return nil, errors.New("auth: private resolver request exceeds 1 MiB")
	}
	frame = append(frame, '\n')
	type frameResult struct {
		data []byte
		err  error
	}
	response := make(chan frameResult, 1)
	go func() {
		n, writeErr := server.stdin.Write(frame)
		clear(frame)
		if writeErr != nil {
			response <- frameResult{err: writeErr}
			return
		}
		if n != len(frame) {
			response <- frameResult{err: io.ErrShortWrite}
			return
		}
		if !server.scanner.Scan() {
			readErr := server.scanner.Err()
			if readErr == nil {
				readErr = io.ErrUnexpectedEOF
			}
			response <- frameResult{err: readErr}
			return
		}
		response <- frameResult{data: server.scanner.Bytes()}
	}()
	var received frameResult
	select {
	case received = <-response:
	case <-ctx.Done():
		r.discardResolver(server)
		return nil, ctx.Err()
	}
	defer clear(received.data)
	if ctx.Err() != nil {
		r.discardResolver(server)
		return nil, ctx.Err()
	}
	if received.err != nil {
		r.discardResolver(server)
		return nil, fmt.Errorf("auth: private resolver transport: %w", received.err)
	}
	var reply struct {
		ID     uint32          `json:"id"`
		Result json.RawMessage `json:"result"`
		Error  *struct {
			Code    string `json:"code"`
			Message string `json:"message"`
		} `json:"error"`
	}
	err = json.Unmarshal(received.data, &reply)
	if err != nil || reply.ID != request.ID || (reply.Error == nil && len(reply.Result) == 0) {
		r.discardResolver(server)
		return nil, errors.New("auth: invalid private resolver response")
	}
	if reply.Error != nil {
		if reply.Error.Code == "no_credential" {
			return nil, ErrNoCredential
		}
		return nil, fmt.Errorf("auth: private resolver %s: %s", reply.Error.Code, reply.Error.Message)
	}
	if string(reply.Result) == "null" {
		return nil, ErrNoCredential
	}
	return reply.Result, nil
}

func (server *resolverProcess) Close() error {
	server.closeOnce.Do(func() {
		server.stdout.Close()
		closeHelperProcessGroup(server.cmd, server.stdin, server.done)
		clear(server.environment)
	})
	return server.exitErr
}

// Only internal pipe-owned helpers use a separate process group. Interactive
// CLI login uses Exec and retains normal foreground terminal ownership.
func closeHelperProcessGroup(cmd *exec.Cmd, input io.Closer, done <-chan struct{}) {
	input.Close()
	timer := time.NewTimer(2 * time.Second)
	defer timer.Stop()
	select {
	case <-done:
	case <-timer.C:
		syscall.Kill(-cmd.Process.Pid, syscall.SIGKILL)
		cmd.Process.Kill()
		<-done
	}
	// An extension may have left descendants after its owning helper exited.
	syscall.Kill(-cmd.Process.Pid, syscall.SIGKILL)
}
