package auth

import (
	"context"
	"errors"
	"os"
	"testing"
	"time"

	"golang.org/x/sys/unix"
)

func TestBridgePollReadinessCancellationAndOwnership(t *testing.T) {
	r, w, err := os.Pipe()
	if err != nil {
		t.Fatal(err)
	}
	defer r.Close()
	defer w.Close()
	fd := int(r.Fd())
	flags, err := unix.FcntlInt(uintptr(fd), unix.F_GETFL, 0)
	if err != nil {
		t.Fatal(err)
	}
	ctx, cancel := context.WithTimeout(context.Background(), 75*time.Millisecond)
	defer cancel()
	err = bridgePoll(ctx, fd, unix.POLLIN)
	if !errors.Is(err, context.DeadlineExceeded) {
		t.Fatalf("empty pipe: %v", err)
	}
	_, err = w.Write([]byte{'x'})
	if err != nil {
		t.Fatal(err)
	}
	ctx, stop := context.WithTimeout(context.Background(), time.Second)
	defer stop()
	err = bridgePoll(ctx, fd, unix.POLLIN)
	if err != nil {
		t.Fatal(err)
	}
	after, err := unix.FcntlInt(uintptr(fd), unix.F_GETFL, 0)
	if err != nil || after != flags {
		t.Fatalf("descriptor flags changed: %d -> %d (%v)", flags, after, err)
	}
	var data [1]byte
	_, err = r.Read(data[:])
	if err != nil || data[0] != 'x' {
		t.Fatalf("caller IO not preserved: %q (%v)", data, err)
	}
	// A large, nonnegative descriptor cannot alias a newly allocated test fd.
	err = bridgePoll(ctx, 1<<30, unix.POLLIN)
	if !errors.Is(err, unix.EBADF) {
		t.Fatalf("invalid fd: %v", err)
	}
}
