package nix

import (
	"bufio"
	"bytes"
	"crypto/sha256"
	"errors"
	"hash"
	"io"
	"sync"
	"sync/atomic"

	"github.com/lambda-run/Sting/codec"
	"github.com/lambda-run/Sting/codec/bzip2"
	"github.com/lambda-run/Sting/codec/xz"
	"github.com/lambda-run/Sting/codec/zstd"
	"github.com/lambda-run/Sting/env/nix/storepath"
)

// PathError is an error of one store path: `/nix/store/<base>: <detail>`.
type PathError struct {
	Path   string
	Detail string
}

func (e *PathError) Error() string { return e.Path + ": " + e.Detail }

func errPath(base, detail string) error {
	return &PathError{Path: storepath.StoreDir + "/" + base, Detail: detail}
}

// SupportedCompression reports whether c is a Compression value Sting
// decodes (section 4.2).
func SupportedCompression(c string) bool {
	switch c {
	case "none", "zstd", "xz", "bzip2":
		return true
	}
	return false
}

// decoder returns the decompressing reader of compression c.
func decoder(c string, r io.Reader) io.Reader {
	switch c {
	case "zstd":
		return zstd.NewReader(r)
	case "xz":
		return xz.NewReader(r)
	case "bzip2":
		return bzip2.NewReader(r)
	}
	return r
}

// hashCounter hashes and counts the bytes read through it.
type hashCounter struct {
	r io.Reader
	h hash.Hash
	n uint64
}

func (c *hashCounter) Read(b []byte) (int, error) {
	n, err := c.r.Read(b)
	c.h.Write(b[:n])
	c.n += uint64(n)
	return n, err
}

// errNarSizeExceeded marks a NAR stream longer than its NarSize.
var errNarSizeExceeded = errors.New("NarSize mismatch")

// narLimit passes at most NarSize decompressed bytes; when the stream has
// more, the read after the NarSize-th byte fails with errNarSizeExceeded.
// The parser therefore sees exactly the first NarSize bytes whatever the
// decoder's output granularity.
type narLimit struct {
	r    io.Reader
	left uint64
	n    uint64
}

func (l *narLimit) Read(p []byte) (int, error) {
	if l.left == 0 {
		var one [1]byte
		_, err := io.ReadFull(l.r, one[:])
		if err == nil {
			return 0, errNarSizeExceeded
		}
		if err == io.ErrUnexpectedEOF {
			err = io.EOF
		}
		return 0, err
	}
	if uint64(len(p)) > l.left {
		p = p[:l.left]
	}
	n, err := l.r.Read(p)
	l.left -= uint64(n)
	l.n += uint64(n)
	return n, err
}

// The decoded NAR travels in chunks from the decoding goroutine to the
// NarHash goroutine and the parser, so decoding, hashing and extraction
// (object hashing and writes) run in parallel.
const (
	chunkSize  = 1 << 20
	chunkQueue = 8
)

var chunkPool = sync.Pool{New: func() any {
	b := make([]byte, chunkSize)
	return &b
}}

type chunk struct {
	b    []byte
	buf  *[]byte
	refs atomic.Int32
}

func (c *chunk) release() {
	if c.refs.Add(-1) == 0 {
		chunkPool.Put(c.buf)
	}
}

// chunkReader is the parser's view of the chunk stream; err is the
// decoding goroutine's terminal error, valid once the channel is closed.
type chunkReader struct {
	c    chan *chunk
	cur  *chunk
	off  int
	err  *error
	done bool
}

func (r *chunkReader) Read(p []byte) (int, error) {
	for r.cur == nil {
		if r.done {
			if *r.err != nil {
				return 0, *r.err
			}
			return 0, io.EOF
		}
		c, ok := <-r.c
		if !ok {
			r.done = true
			continue
		}
		r.cur, r.off = c, 0
	}
	n := copy(p, r.cur.b[r.off:])
	r.off += n
	if r.off == len(r.cur.b) {
		r.cur.release()
		r.cur = nil
	}
	return n, nil
}

// discard releases every chunk still queued.
func (r *chunkReader) discard() {
	if r.cur != nil {
		r.cur.release()
		r.cur = nil
	}
	for c := range r.c {
		c.release()
	}
	r.done = true
}

// ObjectWriter stores r's content as an object with mode and returns its
// SHA-256 (store.PutObject).
type ObjectWriter func(r io.Reader, mode uint32) ([32]byte, error)

// Files up to asyncMax bytes are copied out of the stream and written by
// objectWriters goroutines, so object hashing and file creation overlap
// with parsing; larger files are written while they stream.
const (
	asyncMax      = chunkSize
	asyncSmall    = 64 << 10
	objectWriters = 4
)

type writeJob struct {
	data []byte
	pool *[]byte // the pooled buffer holding data, nil when allocated
	mode uint32
	sum  *[32]byte
}

// objectQueue writes small objects in parallel.
type objectQueue struct {
	write ObjectWriter
	jobs  chan writeJob
	wg    sync.WaitGroup
	mu    sync.Mutex
	err   error
}

func newObjectQueue(write ObjectWriter) *objectQueue {
	q := &objectQueue{write: write, jobs: make(chan writeJob, 2*objectWriters)}
	for range objectWriters {
		q.wg.Go(func() {
			for j := range q.jobs {
				q.mu.Lock()
				failed := q.err != nil
				q.mu.Unlock()
				if !failed {
					sum, err := write(bytes.NewReader(j.data), j.mode)
					*j.sum = sum
					if err != nil {
						q.mu.Lock()
						if q.err == nil {
							q.err = err
						}
						q.mu.Unlock()
					}
				}
				if j.pool != nil {
					chunkPool.Put(j.pool)
				}
			}
		})
	}
	return q
}

// put is the PutFile of the queue.
func (q *objectQueue) put(r io.Reader, size int64, mode uint32, sum *[32]byte) error {
	if size > asyncMax {
		s, err := q.write(r, mode)
		*sum = s
		return err
	}
	j := writeJob{mode: mode, sum: sum}
	if size <= asyncSmall {
		j.data = make([]byte, size)
	} else {
		j.pool = chunkPool.Get().(*[]byte)
		j.data = (*j.pool)[:size]
	}
	_, err := io.ReadFull(r, j.data)
	if err != nil {
		if j.pool != nil {
			chunkPool.Put(j.pool)
		}
		return err
	}
	q.jobs <- j
	return nil
}

// wait ends the queue and returns the first write error.
func (q *objectQueue) wait() error {
	close(q.jobs)
	q.wg.Wait()
	return q.err
}

// Unpacked is the result of unpacking one NAR.
type Unpacked struct {
	Entries []Entry
	// FileBytes is the number of compressed bytes read.
	FileBytes uint64
}

// Unpack streams the compressed NAR body of info through decoding,
// verification and parsing into entries under `nix/store/<base>`, storing
// every regular file as an object through write. Errors are `/nix/store/<base>: <detail>`
// and are checked in this order:
//
//  1. while streaming, the parser sees exactly the first NarSize
//     decompressed bytes: a decoder error is `corrupt NAR (<FORMAT>:
//     <MESSAGE>)`; a NAR grammar violation is `corrupt NAR (<detail>)`;
//     reading past NarSize bytes when the stream has more is `NarSize
//     mismatch`; other errors of body or put are returned as they are;
//  2. after the root node, the rest of the decompressed stream is read to
//     its end (errors as in 1), then the rest of the body;
//  3. `file size mismatch`, `file hash mismatch` (when the narinfo has
//     FileSize / FileHash), `NarSize mismatch`, `NarHash mismatch`, then
//     `corrupt NAR (trailing data)` when the NAR had bytes after its root
//     node.
func Unpack(body io.Reader, info *NarInfo, write ObjectWriter) (*Unpacked, error) {
	base := info.Base()
	file := &hashCounter{r: body, h: sha256.New()}
	nar := &narLimit{r: decoder(info.Compression, file), left: info.NarSize}
	narHash := sha256.New()

	toParser := make(chan *chunk, chunkQueue)
	toHash := make(chan *chunk, chunkQueue)
	quit := make(chan struct{})
	var decodeErr error
	var wg sync.WaitGroup
	// Decoding (and FileHash) goroutine.
	wg.Go(func() {
		defer close(toParser)
		defer close(toHash)
		for {
			buf := chunkPool.Get().(*[]byte)
			n, err := io.ReadFull(nar, *buf)
			if n == 0 {
				chunkPool.Put(buf)
			} else {
				c := &chunk{b: (*buf)[:n], buf: buf}
				c.refs.Store(2)
				select {
				case toHash <- c:
				case <-quit:
					c.release()
					c.release()
					return
				}
				select {
				case toParser <- c:
				case <-quit:
					c.release()
					return
				}
			}
			if err == io.EOF || err == io.ErrUnexpectedEOF {
				_, decodeErr = io.Copy(io.Discard, file)
				return
			}
			if err != nil {
				decodeErr = err
				return
			}
		}
	})
	// NarHash goroutine.
	wg.Go(func() {
		for c := range toHash {
			narHash.Write(c.b)
			c.release()
		}
	})
	cr := &chunkReader{c: toParser, err: &decodeErr}
	q := newObjectQueue(write)
	finish := func() error {
		close(quit)
		cr.discard()
		wg.Wait()
		return q.wait()
	}

	br := bufio.NewReaderSize(cr, 256<<10)
	entries, perr := ParseNAR(br, "nix/store/"+base, q.put)
	trailing := errors.Is(perr, errNarTrailing)
	if perr != nil && !trailing {
		werr := finish()
		if werr != nil && !IsNARError(perr) {
			return nil, werr
		}
		return nil, unpackError(base, info.Compression, perr)
	}
	_, err := io.Copy(io.Discard, br)
	werr := finish()
	if err != nil {
		return nil, unpackError(base, info.Compression, err)
	}
	if werr != nil {
		return nil, werr
	}
	if info.HasFileSize && file.n != info.FileSize {
		return nil, errPath(base, "file size mismatch")
	}
	if info.HasFileHash && [32]byte(file.h.Sum(nil)) != info.FileHash {
		return nil, errPath(base, "file hash mismatch")
	}
	if nar.n != info.NarSize {
		return nil, errPath(base, "NarSize mismatch")
	}
	if [32]byte(narHash.Sum(nil)) != info.NarSHA256 {
		return nil, errPath(base, "NarHash mismatch")
	}
	if trailing {
		return nil, errPath(base, "corrupt NAR (trailing data)")
	}
	out := make([]Entry, len(entries))
	for i, e := range entries {
		out[i] = *e
	}
	return &Unpacked{Entries: out, FileBytes: file.n}, nil
}

// unpackError maps an error met while streaming a NAR: a decoder's
// contract error (codec.Error) becomes `corrupt NAR (<FORMAT>: <MESSAGE>)`;
// other errors of the body pass through unchanged.
func unpackError(base, compression string, err error) error {
	var ce codec.Error
	switch {
	case errors.Is(err, errNarSizeExceeded):
		return errPath(base, "NarSize mismatch")
	case compression != "none" && errors.As(err, &ce):
		return errPath(base, "corrupt NAR ("+compression+": "+string(ce)+")")
	case IsNARError(err):
		return errPath(base, "corrupt NAR ("+err.Error()+")")
	}
	return err
}
