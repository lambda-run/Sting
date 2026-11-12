//go:build darwin

// sbtest exercises the Darwin sandbox backend end-to-end: New uploads the
// host project into the guest workspace, Spawn runs commands over several
// serialized sessions against the persistent target, Diff reads the
// guest's change list back, and Close destroys the sandbox.
package main

import (
	"fmt"
	"os"
	"path/filepath"
	"time"

	"github.com/lambda-run/Sting/internal/vmwire"
	"github.com/lambda-run/Sting/proc"
	"github.com/lambda-run/Sting/sandbox"
)

func main() {
	tlsdir := os.Args[1] // vmvz/image/tls
	project := os.Args[2]

	rd := func(n string) []byte { b, _ := os.ReadFile(filepath.Join(tlsdir, n)); return b }
	var binding vmwire.Binding
	for i := range binding.Session {
		binding.Session[i] = 0x11
		binding.Incarnation[i] = 0x22
	}
	cfg := sandbox.BackendConfig{
		Sock: filepath.Join(os.Getenv("HOME"), ".local", "share", "sting", "vmvz", "vz.sock"),
		Identity: vmwire.TLSIdentity{CertificatePEM: rd("client.crt"),
			PrivateKeyPEM: rd("client.key"), PeerCertificatePEM: rd("broker.crt"),
			PeerName: "broker.sting.invalid"},
		Binding: binding,
	}
	for i := range cfg.Target {
		cfg.Target[i] = 0x33
	}
	for i := range cfg.Project {
		cfg.Project[i] = 0x44
		cfg.Environment[i] = 0x55
		cfg.Baseline[i] = 0x66
	}
	sandbox.Configure(cfg)

	sb, err := sandbox.New(project, sandbox.Options{SizeBytes: 1 << 28})
	if err != nil {
		fmt.Fprintln(os.Stderr, "sandbox.New:", err)
		os.Exit(1)
	}
	fmt.Fprintln(os.Stderr, "sandbox created + uploaded")

	spawn := func(argv ...string) {
		p, err := sb.Spawn(proc.Spec{Argv: argv, Dir: "",
			Env: []string{"PATH=/bin:/sbin"}})
		if err != nil {
			fmt.Fprintln(os.Stderr, "spawn:", err)
			os.Exit(1)
		}
		code, err := p.Wait()
		fmt.Fprintf(os.Stderr, "spawn %v → code=%d err=%v\n", argv, code, err)
	}

	spawn("/bin/echo", "hello-from-guest")
	spawn("/bin/sh", "-c", "echo second-session > out.txt")
	spawn("/bin/sh", "-c", "cat out.txt")

	time.Sleep(500 * time.Millisecond)
	changes, err := sb.Diff()
	fmt.Fprintf(os.Stderr, "diff: %v err=%v\n", changes, err)

	dest, err := os.MkdirTemp("", "sbtest-apply-")
	if err != nil {
		fmt.Fprintln(os.Stderr, "mktemp:", err)
		os.Exit(1)
	}
	defer os.RemoveAll(dest)
	n, err := sb.Apply(nil, dest)
	fmt.Fprintf(os.Stderr, "apply: n=%d err=%v\n", n, err)
	rcErr := sb.RootChanges(func(e sandbox.RootEntry, open func() (*os.File, error)) error {
		var sz int64
		if e.Type == 'f' {
			f, err := open()
			if err != nil {
				return err
			}
			st, _ := f.Stat()
			sz = st.Size()
			f.Close()
			os.Remove(f.Name())
		}
		fmt.Fprintf(os.Stderr, "rootchange: %c %o %s %q sz=%d\n", e.Type, e.Mode, e.Path, e.Target, sz)
		return nil
	})
	fmt.Fprintf(os.Stderr, "rootchanges: err=%v\n", rcErr)
	if data, err := os.ReadFile(dest + "/out.txt"); err == nil {
		fmt.Fprintf(os.Stderr, "applied out.txt=%q\n", string(data))
	}

	if err := sb.Close(); err != nil {
		fmt.Fprintln(os.Stderr, "close:", err)
		os.Exit(1)
	}
	fmt.Fprintln(os.Stderr, "destroyed")
}
