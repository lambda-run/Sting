// Shared rt options: used by the Linux runtime and by platform stubs.

package rt

import (
	"io"
	"runtime"

	"golang.org/x/sys/unix"

	"github.com/lambda-run/Sting/config"
	"github.com/lambda-run/Sting/env/alpine"
	"github.com/lambda-run/Sting/env/store"
	"github.com/lambda-run/Sting/sandbox"
	"github.com/lambda-run/Sting/shell"
)

type Options struct {
	// Env is ENV of spec/env.md section 9: a ref name or an env id prefix;
	// "" is the ref default, which is built on demand (8.4).
	Env string
	// Project is the directory of the pool's key ("" = no pool).
	Project string
	// Report receives the section 7 report of an on-demand build (nil =
	// no report).
	Report io.Writer
	// Warn shows a once-per-runtime warning line (nil = stderr).
	Warn func(line string)
	// ShellOptions returns how an agent shell is started in a sandbox;
	// the pool parks sandboxes with that shell running (nil = no pool).
	ShellOptions func(sb *sandbox.Sandbox) shell.Options
}

// EnvError is a failure to build or load the env (error{code:"env"}).
type EnvError struct{ Msg string }

func (e *EnvError) Error() string { return e.Msg }

// StoreOptions converts the [env] table into the store's options.
func StoreOptions(c config.Env) store.Options {
	b, p, _ := config.ParseSize(c.RAMStoreMax) // validated by config.Load
	return store.Options{Store: c.Store, RAMStoreMaxBytes: b, RAMStoreMaxPercent: p, Keep: c.Keep, IndexTTL: c.IndexTTL, NixCache: c.NixCache, NixKeys: c.NixKeys}
}

// AlpineOptions converts the [env] table into a build's options.
func AlpineOptions(c config.Env) (alpine.Options, error) {
	arch, err := envArch()
	if err != nil {
		return alpine.Options{}, err
	}
	return alpine.Options{Arch: arch, Alpine: c.Alpine, Mirror: c.Mirror, Repositories: c.Repositories, Packages: c.Packages,
		NixCache: c.NixCache, NixKeys: c.NixKeys, Scripts: c.Scripts, IndexTTL: int64(c.IndexTTL)}, nil
}

// envArch is the arch envs build for: the Linux guest is aarch64 on
// Darwin (uname says "arm64", which the apk repositories do not spell);
// elsewhere it is the machine's own.
func envArch() (string, error) {
	if runtime.GOOS == "darwin" {
		return "aarch64", nil
	}
	return alpine.Arch(unameMachine())
}

func unameMachine() string {
	var u unix.Utsname
	err := unix.Uname(&u)
	if err != nil {
		return ""
	}
	var b []byte
	for _, c := range u.Machine {
		if c == 0 {
			break
		}
		b = append(b, byte(c))
	}
	return string(b)
}
