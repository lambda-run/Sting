package shell

import (
	"context"
	"errors"
	osExec "os/exec"
	"strconv"
	"strings"
	"syscall"
	"time"
)

// interruptChildren leaves the pipe shell alive so its command loop can
// report the interrupted job. Use the system process enumerator, never a
// PATH-selected program or a signal to bash's entire process group.
func interruptChildren(pgid int) error {
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()
	cmd := osExec.CommandContext(ctx, "/bin/ps", "-axo", "pid=,pgid=")
	cmd.Env = []string{"LC_ALL=C", "PATH=/usr/bin:/bin"}
	out, err := cmd.Output()
	if err != nil {
		return err
	}
	var result error
	for _, line := range strings.Split(string(out), "\n") {
		fields := strings.Fields(line)
		if len(fields) != 2 {
			continue
		}
		pid, pidErr := strconv.Atoi(fields[0])
		group, groupErr := strconv.Atoi(fields[1])
		if pidErr != nil || groupErr != nil || pid <= 0 || pid == pgid || group != pgid {
			continue
		}
		// Recheck group membership after enumeration to avoid signalling a
		// process that has since left bash's group.
		current, groupErr := syscall.Getpgid(pid)
		if groupErr != nil || current != pgid {
			continue
		}
		err = syscall.Kill(pid, syscall.SIGINT)
		if err != nil && !errors.Is(err, syscall.ESRCH) {
			result = errors.Join(result, err)
		}
	}
	return result
}
