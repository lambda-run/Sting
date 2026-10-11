// Package codec holds what Sting's native decompressors share: the error
// messages of the decoder contract (local env-design "Decoder contract",
// `sting __decode FORMAT`) and the gzip reader, which frames RFC 1952
// members itself over the standard library's DEFLATE decoder.
//
// The zstd, xz and bzip2 decoders live in the subpackages codec/zstd,
// codec/xz and codec/bzip2. Every decoder is a streaming io.Reader: it
// never buffers the whole input or output, and a decoding error is
// returned only after every byte decoded before it (at the granularity the
// format's decoder documents) has been returned by Read.
package codec

import (
	"errors"
	"io"
)

// Error is a contract error: its text is the MESSAGE of the one stderr line
// `sting: FORMAT: MESSAGE`. Errors that are not of this type (a failing
// underlying reader) are passed through unchanged.
type Error string

func (e Error) Error() string { return string(e) }

// The contract's messages.
const (
	// ErrUnexpectedEOF: the input ended inside a member, frame or stream,
	// including empty input.
	ErrUnexpectedEOF Error = "unexpected end of input"
	// ErrChecksum: a stored CRC or hash does not match the data it covers.
	ErrChecksum Error = "checksum mismatch"
	// ErrCorrupt: anything else malformed, including trailing bytes that do
	// not start a valid member, frame or stream.
	ErrCorrupt Error = "corrupt input"
	// ErrUnsupportedDictionary: a zstd frame names a dictionary.
	ErrUnsupportedDictionary Error = "unsupported dictionary"
	// ErrUnsupportedWindowSize: a zstd frame needs a window over 2^27 bytes.
	ErrUnsupportedWindowSize Error = "unsupported window size"
	// ErrUnsupportedDictionarySize: an xz LZMA2 dictionary over 2^30 bytes.
	ErrUnsupportedDictionarySize Error = "unsupported dictionary size"
	// ErrUnsupportedFilter: an xz filter id the xz file format does not define.
	ErrUnsupportedFilter Error = "unsupported filter"
	// ErrUnsupportedCheck: an xz check id other than 0x00, 0x01, 0x04, 0x0A.
	ErrUnsupportedCheck Error = "unsupported check"
)

// ReadFull reads exactly len(buf) bytes. An input that ends early is
// ErrUnexpectedEOF; other read errors are returned as they are.
func ReadFull(r io.Reader, buf []byte) error {
	_, err := io.ReadFull(r, buf)
	if err == io.EOF || err == io.ErrUnexpectedEOF {
		return ErrUnexpectedEOF
	}
	return err
}

// Message is the text printed after `sting: FORMAT: ` for err.
func Message(err error) string {
	var e Error
	if errors.As(err, &e) {
		return string(e)
	}
	return err.Error()
}
