package bench

import (
	"math"
	"os"
	"testing"
	"unsafe"

	"golang.org/x/sys/unix"
)

func TestDarwinMemoryABIAndUnits(t *testing.T) {
	var info darwinTaskInfo
	if unsafe.Sizeof(info) != 96 || unsafe.Offsetof(info.Resident) != 8 {
		t.Fatal("wrong Darwin taskinfo ABI")
	}
	rss, peak, err := darwinMemoryKiB(12345, 67890)
	if err != nil || rss != 12 || peak != 66 {
		t.Fatalf("%d %d %v", rss, peak, err)
	}
	for _, pair := range [][2]uint64{{0, 1024}, {1024, 0}, {1023, 1024}, {math.MaxUint64, 1024}, {1024, math.MaxUint64}} {
		_, _, err = darwinMemoryKiB(pair[0], int64(pair[1]))
		if err == nil {
			t.Fatalf("accepted invalid memory values %v", pair)
		}
	}
	_, err = darwinResidentBytes(-1)
	if err == nil {
		t.Fatal("accepted invalid PID")
	}
	resident, err := darwinResidentBytes(os.Getpid())
	if err != nil || resident == 0 {
		t.Fatalf("resident bytes: %d %v", resident, err)
	}
	var usage unix.Rusage
	err = unix.Getrusage(unix.RUSAGE_SELF, &usage)
	if err != nil {
		t.Fatal(err)
	}
	rss, peak, err = ProcStatus()
	if err != nil {
		t.Fatal(err)
	}
	// Independent raw-byte samples bracket an ordinary test process, allowing
	// a few MiB of runtime activity, but not bytes-versus-KiB confusion.
	if rss < int64(resident/1024)-8192 || rss > int64(resident/1024)+8192 || peak < usage.Maxrss/1024-8192 || peak > usage.Maxrss/1024+8192 {
		t.Fatalf("units changed: rss=%d peak=%d raw resident=%d raw peak=%d", rss, peak, resident, usage.Maxrss)
	}
}
