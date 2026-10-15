package auth

import (
	"context"
	"errors"
	"fmt"
	"io"
	"path/filepath"
	"syscall"
	"testing"
	"time"
)

type notifiedResolverInput struct {
	io.WriteCloser
	written chan struct{}
}

func (input *notifiedResolverInput) Write(data []byte) (int, error) {
	n, err := input.WriteCloser.Write(data)
	close(input.written)
	return n, err
}

// The real helper is stopped after warming, not replaced by a fake provider or
// credential cache. Cancellation must reap it instead of returning the prior
// still-valid access token, and the next lookup must freshly resolve state.
func TestPrivateResolverCancellationAndRecovery(t *testing.T) {
	home := isolate(t)
	bundledHelper(t)
	path := filepath.Join(home, ".claude", ".credentials.json")
	expiry := time.Now().Add(24 * time.Hour).UnixMilli()
	source := func(access string) string {
		return fmt.Sprintf(`{"claudeAiOauth":{"accessToken":%q,"refreshToken":"isolated-unused-refresh","expiresAt":%d,"accountId":"cancel-fixture"}}`, access, expiry)
	}
	writeFile(t, path, source("before-cancel"))
	resolver := isolatedResolver()
	defer resolver.Close()
	warm, stopWarm := context.WithTimeout(context.Background(), 30*time.Second)
	_, err := resolver.Get(warm, Anthropic)
	stopWarm()
	if err != nil {
		t.Fatal(err)
	}
	backend := resolver.backend
	err = backend.cmd.Process.Signal(syscall.SIGSTOP)
	if err != nil {
		t.Fatal(err)
	}
	defer backend.cmd.Process.Signal(syscall.SIGCONT)
	written := make(chan struct{})
	backend.stdin = &notifiedResolverInput{WriteCloser: backend.stdin, written: written}
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	returned := make(chan error, 1)
	go func() {
		_, getErr := resolver.Get(ctx, Anthropic)
		returned <- getErr
	}()
	select {
	case <-written:
	case <-time.After(5 * time.Second):
		t.Fatal("private resolver request was not written")
	}
	cancel()
	select {
	case err = <-returned:
	case <-time.After(5 * time.Second):
		t.Fatal("private resolver cancellation did not finish")
	}
	if !errors.Is(err, context.Canceled) {
		t.Fatalf("cancelled lookup returned a prior credential or wrong error: %v", err)
	}
	select {
	case <-backend.done:
	default:
		t.Fatal("cancelled private resolver was not reaped")
	}
	writeFile(t, path, source("after-cancel"))
	fresh, stopFresh := context.WithTimeout(context.Background(), 30*time.Second)
	defer stopFresh()
	credential, err := resolver.Get(fresh, Anthropic)
	if err != nil || credential.Token != "after-cancel" || resolver.backend == backend {
		t.Fatalf("resolver did not restart with fresh state: credential=%+v err=%v", credential, err)
	}
}
