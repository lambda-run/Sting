package term

import (
	"os"
	"os/exec"
	"strconv"
	"syscall"
	"testing"
	"time"
	"unsafe"
)

func testPTY(t *testing.T) (master, slave *os.File) {
	t.Helper()
	m, err := os.OpenFile("/dev/ptmx", os.O_RDWR|syscall.O_NOCTTY, 0)
	if err != nil {
		t.Skip("no /dev/ptmx: ", err)
	}
	var unlock int32
	ioctl(int(m.Fd()), syscall.TIOCSPTLCK, unsafe.Pointer(&unlock))
	var n uint32
	ioctl(int(m.Fd()), syscall.TIOCGPTN, unsafe.Pointer(&n))
	s, err := os.OpenFile("/dev/pts/"+strconv.Itoa(int(n)), os.O_RDWR|syscall.O_NOCTTY, 0)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { m.Close(); s.Close() })
	return m, s
}

func isRaw(t *testing.T, fd int) bool {
	t.Helper()
	tio, err := GetTermios(fd)
	if err != nil {
		t.Fatal(err)
	}
	return tio.Lflag&(syscall.ICANON|syscall.ECHO|syscall.ISIG) == 0 && tio.Oflag&syscall.OPOST == 0
}

func TestRawModeAndRestore(t *testing.T) {
	_, s := testPTY(t)
	fd := int(s.Fd())
	if isRaw(t, fd) {
		t.Fatal("new PTY already raw")
	}
	r, err := MakeRaw(fd)
	if err != nil {
		t.Fatal(err)
	}
	if !isRaw(t, fd) {
		t.Fatal("MakeRaw did not switch modes")
	}
	ran := false
	r.OnRestore(func() { ran = true })
	r.Restore()
	r.Restore() // idempotent
	if isRaw(t, fd) || !ran {
		t.Fatal("Restore did not bring the modes back")
	}
	err = SetSize(fd, 33, 101)
	if err != nil {
		t.Fatal(err)
	}
	rows, cols, err := GetSize(fd)
	if err != nil || rows != 33 || cols != 101 {
		t.Fatalf("size %dx%d %v", rows, cols, err)
	}
}

// The child half of the restore tests: put the inherited PTY (fd 3) in raw
// mode, then die the way STING_RAW_CHILD says.
func TestMain(m *testing.M) {
	mode := os.Getenv("STING_RAW_CHILD")
	if mode == "" {
		os.Exit(m.Run())
	}
	r, err := MakeRaw(3)
	if err != nil {
		os.Exit(99)
	}
	os.Stdout.WriteString("raw\n")
	switch mode {
	case "panic":
		os.Stdin.Read(make([]byte, 1)) // parent has seen raw mode
		done := make(chan struct{})
		go func() {
			defer close(done)
			defer r.Recover()
			panic("boom")
		}()
		<-done
	case "signal":
		time.Sleep(10 * time.Second)
	}
	os.Exit(0)
}

func runRawChild(t *testing.T, mode string) {
	_, s := testPTY(t)
	exe, err := os.Executable()
	if err != nil {
		t.Fatal(err)
	}
	cmd := exec.Command(exe)
	cmd.Env = append(os.Environ(), "STING_RAW_CHILD="+mode)
	cmd.ExtraFiles = []*os.File{s}
	in, err := cmd.StdinPipe()
	if err != nil {
		t.Fatal(err)
	}
	out, err := cmd.StdoutPipe()
	if err != nil {
		t.Fatal(err)
	}
	err = cmd.Start()
	if err != nil {
		t.Fatal(err)
	}
	buf := make([]byte, 4)
	_, err = out.Read(buf)
	if err != nil || string(buf) != "raw\n" {
		t.Fatalf("child: %q %v", buf, err)
	}
	if !isRaw(t, int(s.Fd())) {
		t.Fatal("child did not enter raw mode")
	}
	in.Write([]byte("g"))
	if mode == "signal" {
		cmd.Process.Signal(syscall.SIGTERM)
	}
	err = cmd.Wait()
	ws := cmd.ProcessState.Sys().(syscall.WaitStatus)
	if mode == "signal" && ws.ExitStatus() != 128+int(syscall.SIGTERM) {
		t.Fatalf("exit after SIGTERM: %v", err)
	}
	if mode == "panic" && ws.ExitStatus() != 2 {
		t.Fatalf("exit after panic: %v", err)
	}
	if isRaw(t, int(s.Fd())) {
		t.Fatalf("terminal left raw after %s", mode)
	}
}

func TestRestoreOnSignal(t *testing.T) { runRawChild(t, "signal") }

func TestRestoreOnPanic(t *testing.T) { runRawChild(t, "panic") }
