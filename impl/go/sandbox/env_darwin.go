//go:build darwin

package sandbox

import (
	"context"
	"encoding/hex"
	"encoding/json"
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

// sidecarError reads the reason a failed env op on target parked in its
// /var/sting/pub sidecar, cat'ed through this live sandbox's exec.
func (s *Sandbox) sidecarError(target [16]byte) string {
	path := "/var/sting/pub/env-" + hex.EncodeToString(target[:]) + ".json"
	data, err := s.guestExec([]string{"/bin/cat", path}, nil)
	if err != nil {
		return ""
	}
	res := &types.EnvManageResult{}
	if json.Unmarshal(data, res) != nil {
		return ""
	}
	return res.Error
}

// envOpError reads the reason a failed env op on target parked in its
// /var/sting/pub sidecar — the reply carries only the outcome. The cat
// execs on a throwaway sandbox's live target: the failed one never lived.
func envOpError(target [16]byte) string {
	sb, err := envSandbox()
	if err != nil {
		return ""
	}
	defer sb.Close()
	return sb.sidecarError(target)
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
	defer releaseConn(conn)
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
	defer releaseConn(conn)
	return conn.EnvManage(context.Background(), sb.target, action, name, name2)
}
