package bench

import (
	"errors"
	"math"
	"os"
	"runtime"
	"unsafe"

	"golang.org/x/sys/unix"
)

const (
	memoryRSSSource  = "proc_pidinfo PROC_PIDTASKINFO resident_size"
	memoryPeakSource = "getrusage RUSAGE_SELF ru_maxrss (bytes)"
	memoryPeakPhase  = "end of run: max(ru_maxrss, highest resident_size sampled)"
	memoryPeakKey    = "rusage_maxrss_kb"
	memoryRSSKey     = "resident_size_kb"
	memorySampleKey  = "max_sampled_resident_size_kb"
)

// Darwin sys/proc_info.h: proc_taskinfo is 96 bytes on both supported 64-bit
// ABIs, with resident_size at byte 8. XNU proc_info call PIDINFO=2, flavor=4
// copies this structure and returns its exact size. Use Darwin's own syscall
// constant (never a Linux number), with no CGO or external process dependency.
type darwinTaskInfo struct {
	Virtual, Resident uint64
	Times             [4]uint64
	Counters          [12]int32
}

func darwinResidentBytes(pid int) (uint64, error) {
	var info darwinTaskInfo
	n, _, errno := unix.Syscall6(unix.SYS_PROC_INFO, 2, uintptr(pid), 4, 0,
		uintptr(unsafe.Pointer(&info)), unsafe.Sizeof(info))
	runtime.KeepAlive(&info)
	if errno != 0 {
		return 0, errno
	}
	if n != unsafe.Sizeof(info) {
		return 0, errors.New("bench: incomplete Darwin task info")
	}
	return info.Resident, nil
}

func darwinMemoryKiB(resident uint64, peak int64) (int64, int64, error) {
	if resident < 1024 || resident > math.MaxInt64 || peak < 1024 {
		return 0, 0, errors.New("bench: invalid Darwin resident memory")
	}
	return int64(resident / 1024), peak / 1024, nil
}

// ProcStatus returns current and peak self RSS in 1024-byte units. Darwin's
// ru_maxrss is bytes, unlike Linux. Neither value is phys_footprint, a limit,
// swap accounting, or the memory of the guest/helper processes.
func ProcStatus() (int64, int64, error) {
	resident, err := darwinResidentBytes(os.Getpid())
	if err != nil {
		return 0, 0, err
	}
	var usage unix.Rusage
	err = unix.Getrusage(unix.RUSAGE_SELF, &usage)
	if err != nil {
		return 0, 0, err
	}
	return darwinMemoryKiB(resident, usage.Maxrss)
}
