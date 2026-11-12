//go:build darwin

package sandbox

import (
	"context"
	"os"

	"github.com/lambda-run/Sting/internal/vmwire"
	"github.com/lambda-run/Sting/types"
)

// Guest env management over the wire: the guest broker owns named env
// snapshots under <workspaceRoot>/envs — ls/show/diff/verify/gc/rollback
// map to the ListEnvs and ManageEnv ops. Each call opens a throwaway
// sandbox: the ops are broker-side, but their result documents ride back
// through a provisioning exec, which needs a live target.
func envSandbox() (*Sandbox, error) {
	dir, err := os.MkdirTemp("", "sting-env")
	if err != nil {
		return nil, err
	}
	defer os.RemoveAll(dir)
	return New(dir, Options{NoNet: true})
}

// GuestEnvs lists the guest env store's named snapshots with their real
// sizes, file counts, mtimes and integrity problems.
func GuestEnvs() ([]types.EnvInfo, error) {
	sb, err := envSandbox()
	if err != nil {
		return nil, err
	}
	defer sb.Close()
	conn, err := sb.conn(context.Background())
	if err != nil {
		return nil, err
	}
	defer conn.Close()
	list, err := conn.Envs(context.Background(), sb.target)
	if err != nil {
		return nil, err
	}
	return list.Envs, nil
}

// GuestEnvInstall publishes a host-built env tree into the guest env
// store as envs/<name>, marked .sting-rootfs so the broker's Load runs it
// env-mode. The exec is unconfined — writing the broker's envs root is
// outside any confined sandbox root, like the guest build helper.
func GuestEnvInstall(tree, name string) error {
	dir, err := os.MkdirTemp("", "sting-env")
	if err != nil {
		return err
	}
	defer os.RemoveAll(dir)
	sb, err := New(dir, Options{NoNet: true, ExecUnconfined: true})
	if err != nil {
		return err
	}
	defer sb.Close()
	return sb.installEnv(context.Background(), tree, name)
}

// GuestEnvManage applies one env maintenance action — stat, diff, gc or
// rollback — against the guest env store and returns its result document.
func GuestEnvManage(action vmwire.EnvAction, name, name2 string) (*types.EnvManageResult, error) {
	sb, err := envSandbox()
	if err != nil {
		return nil, err
	}
	defer sb.Close()
	conn, err := sb.conn(context.Background())
	if err != nil {
		return nil, err
	}
	defer conn.Close()
	return conn.EnvManage(context.Background(), sb.target, action, name, name2)
}
