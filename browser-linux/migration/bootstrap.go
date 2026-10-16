// Copied into the pinned converter's cmd/init package by prepare.mjs.
package main

import (
	"bufio"
	"encoding/binary"
	"fmt"
	"os"
	"syscall"
	"time"
	"unsafe"
)

const stingPrebootMarker = "STING_PREBOOT_CHECKPOINT_V1\n"

// This point has no mounted 9p exports, no DHCP state, no OCI processes, and no
// open mutable filesystem. Only a browser launch may release it. The native
// checkpoint creator never writes to the serial input.
func stingPrebootWait() error {
	fmt.Print(stingPrebootMarker)
	input := bufio.NewReaderSize(os.Stdin, 128)
	line, err := input.ReadString('\n')
	if err != nil {
		return fmt.Errorf("preboot release: %w", err)
	}
	if line != "STING_PREBOOT_RELEASE\n" {
		return fmt.Errorf("invalid preboot release")
	}
	return nil
}

// Use Linux's real entropy and RTC APIs, before DHCP, the writable disk,
// machine-id generation, or any user process. No saved timestamp or PRNG
// output is accepted as a replacement for the destination platform sources.
func stingPrebootRebind() error {
	seedPath := "/mnt/wasi1/runtime-seed"
	seed, err := os.ReadFile(seedPath)
	if err != nil {
		return fmt.Errorf("fresh platform entropy: %w", err)
	}
	defer func() { clear(seed) }()
	if len(seed) != 64 {
		return fmt.Errorf("fresh platform entropy must contain 64 bytes")
	}
	err = os.Remove(seedPath)
	if err != nil {
		return fmt.Errorf("consume platform entropy: %w", err)
	}
	random, err := os.OpenFile("/dev/random", os.O_RDWR, 0)
	if err != nil {
		return err
	}
	defer random.Close()
	var pool [72]byte
	defer func() { clear(pool[:]) }()
	binary.LittleEndian.PutUint32(pool[0:4], 512)
	binary.LittleEndian.PutUint32(pool[4:8], uint32(len(seed)))
	copy(pool[8:], seed)
	const rndAddEntropy = 0x40085203
	const rndReseedCRNG = 0x5207
	_, _, errno := syscall.Syscall(syscall.SYS_IOCTL, random.Fd(), rndAddEntropy, uintptr(unsafe.Pointer(&pool[0])))
	if errno != 0 {
		return fmt.Errorf("credit destination platform entropy: %w", errno)
	}
	_, _, errno = syscall.Syscall(syscall.SYS_IOCTL, random.Fd(), rndReseedCRNG, 0)
	if errno != 0 {
		return fmt.Errorf("reseed destination kernel CRNG: %w", errno)
	}
	rtc, err := os.Open("/dev/rtc0")
	if err != nil {
		return fmt.Errorf("open real-time clock: %w", err)
	}
	defer rtc.Close()
	// Linux struct rtc_time, RTC_RD_TIME from linux/rtc.h on x86-64.
	var date [9]int32
	const rtcReadTime = 0x80247009
	_, _, errno = syscall.Syscall(syscall.SYS_IOCTL, rtc.Fd(), rtcReadTime, uintptr(unsafe.Pointer(&date[0])))
	if errno != 0 {
		return fmt.Errorf("read destination RTC: %w", errno)
	}
	if date[0] < 0 || date[0] > 59 || date[1] < 0 || date[1] > 59 || date[2] < 0 || date[2] > 23 || date[3] < 1 || date[3] > 31 || date[4] < 0 || date[4] > 11 {
		return fmt.Errorf("invalid destination RTC calendar")
	}
	current := time.Date(int(date[5])+1900, time.Month(date[4]+1), int(date[3]), int(date[2]), int(date[1]), int(date[0]), 0, time.UTC)
	wall := syscall.Timeval{Sec: current.Unix()}
	err = syscall.Settimeofday(&wall)
	if err != nil {
		return fmt.Errorf("restore wall clock from destination RTC: %w", err)
	}
	// The native source attaches only an unformatted all-zero device of the
	// same geometry. Discard partition-probe pages before the destination's
	// independently supplied ext4 image can be mounted.
	disk, err := os.OpenFile("/dev/vdb", os.O_RDWR, 0)
	if err != nil {
		return fmt.Errorf("open destination persistence device: %w", err)
	}
	defer disk.Close()
	const blockFlushBuffers = 0x1261
	_, _, errno = syscall.Syscall(syscall.SYS_IOCTL, disk.Fd(), blockFlushBuffers, 0)
	if errno != 0 {
		return fmt.Errorf("invalidate native disk probe cache: %w", errno)
	}
	fmt.Printf("STING_PREBOOT_REBOUND entropy=platform-512 rtc=utc\n")
	return nil
}
