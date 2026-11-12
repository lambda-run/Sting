//go:build !darwin

package sandbox

import (
	"errors"

	"github.com/lambda-run/Sting/internal/vmwire"
	"github.com/lambda-run/Sting/types"
)

var errGuestEnvs = errors.New("sandbox: guest env management needs the Darwin guest backend")

// GuestEnvs lists the guest env store's named snapshots; only the Darwin
// guest backend has one.
func GuestEnvs() ([]types.EnvInfo, error) { return nil, errGuestEnvs }

// GuestEnvInstall publishes an env tree into the guest env store; only the
// Darwin guest backend has one.
func GuestEnvInstall(tree, name string) error { return errGuestEnvs }

// GuestEnvManage applies one env maintenance action; only the Darwin
// guest backend has a guest env store.
func GuestEnvManage(action vmwire.EnvAction, name, name2 string) (*types.EnvManageResult, error) {
	return nil, errGuestEnvs
}
