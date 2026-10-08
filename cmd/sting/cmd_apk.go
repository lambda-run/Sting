package main

import (
	"errors"
	"fmt"
	"os"

	"github.com/lambda-run/Sting/env/alpine"
)

func init() {
	register("__apk-version", "apk-tools version_test_one on each stdin line", runApkVersion)
	register("__apk-test", "run one apk-tools solver test file", runApkTest)
}

// runApkVersion checks stdin lines in the format of apk-tools'
// test/unit/version.data (spec/env.md 3.5).
func runApkVersion(args []string) int {
	if len(args) != 0 {
		errorf("usage: sting __apk-version < version.data")
		return 2
	}
	ok, err := alpine.RunVersionTest(os.Stdin, os.Stdout)
	if err != nil {
		errorf("__apk-version: %s", err)
		return 2
	}
	if !ok {
		return 1
	}
	return 0
}

// runApkTest prints what apk prints for one test/solver/*.test file
// (spec/env.md 3.5).
func runApkTest(args []string) int {
	if len(args) != 1 {
		errorf("usage: sting __apk-test FILE")
		return 2
	}
	out, ok, err := alpine.RunApkTest(args[0])
	if err != nil {
		var te *alpine.TestError
		if errors.As(err, &te) {
			errorf("__apk-test: %s", te.Msg)
		} else {
			errorf("__apk-test: %s", err)
		}
		return 2
	}
	_, werr := os.Stdout.Write(out)
	if werr != nil {
		fmt.Fprintf(os.Stderr, "sting: __apk-test: %s\n", werr)
		return 2
	}
	if !ok {
		return 1
	}
	return 0
}
