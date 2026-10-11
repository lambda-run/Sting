package main

import (
	"bufio"
	"fmt"
	"io"
	"os"

	"github.com/lambda-run/Sting/codec"
	"github.com/lambda-run/Sting/codec/bzip2"
	"github.com/lambda-run/Sting/codec/xz"
	"github.com/lambda-run/Sting/codec/zstd"
)

func init() {
	register("__decode", "decompress stdin to stdout (gzip, zstd, xz, bzip2)", runDecode)
}

const decodeUsage = "usage: sting __decode gzip|zstd|xz|bzip2"

// newDecoder returns the streaming decoder for format.
func newDecoder(format string, r io.Reader) (io.Reader, bool) {
	switch format {
	case "gzip":
		return codec.NewGzipReader(r), true
	case "zstd":
		return zstd.NewReader(r), true
	case "xz":
		return xz.NewReader(r), true
	case "bzip2":
		return bzip2.NewReader(r), true
	}
	return nil, false
}

// runDecode is the decoder contract's test interface: stdin is decoded to
// stdout; on error stdout keeps what was decoded and stderr gets exactly
// one line `sting: FORMAT: MESSAGE`, exit 1. Usage errors exit 2.
func runDecode(args []string) int {
	if len(args) != 1 {
		errorf("%s", decodeUsage)
		return 2
	}
	format := args[0]
	in := bufio.NewReaderSize(os.Stdin, 256<<10)
	dec, ok := newDecoder(format, in)
	if !ok {
		errorf("%s", decodeUsage)
		return 2
	}
	out := bufio.NewWriterSize(os.Stdout, 256<<10)
	_, err := io.Copy(out, dec)
	ferr := out.Flush()
	if err != nil {
		fmt.Fprintf(os.Stderr, "sting: %s: %s\n", format, codec.Message(err))
		return 1
	}
	if ferr != nil {
		fmt.Fprintf(os.Stderr, "sting: %s: %s\n", format, ferr)
		return 1
	}
	return 0
}
