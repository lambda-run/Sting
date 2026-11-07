package h1

import (
	"context"
	"errors"
	"io"
	"strings"
	"testing"
)

type cancelEOFReader struct{ cancel context.CancelFunc }

func (r cancelEOFReader) Read([]byte) (int, error) {
	r.cancel()
	return 0, io.EOF
}

func TestBodyCancellationIsNotEOF(t *testing.T) {
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	body := &closer{ctx: ctx, r: cancelEOFReader{cancel: cancel}}
	_, err := body.Read(make([]byte, 1))
	if !errors.Is(err, context.Canceled) {
		t.Fatalf("cancellation during read = %v", err)
	}
	body.r = strings.NewReader("buffered")
	n, err := body.Read(make([]byte, 1))
	if n != 0 || !errors.Is(err, context.Canceled) {
		t.Fatalf("read after cancellation = %d, %v", n, err)
	}
	body = &closer{ctx: context.Background(), r: strings.NewReader("")}
	_, err = body.Read(make([]byte, 1))
	if err != io.EOF {
		t.Fatalf("uncanceled EOF = %v", err)
	}
}
