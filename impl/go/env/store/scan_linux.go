package store

import (
	"syscall"
	"unsafe"
)

// dir retains the Linux dirent64 fast path, closing fd on return.
func (u *usageScan) dir(fd int, buf []byte) {
	defer syscall.Close(fd)
	for {
		n, err := syscall.Getdents(fd, buf)
		if err != nil || n <= 0 {
			return
		}
		for off := 0; off < n; {
			ino := *(*uint64)(unsafe.Pointer(&buf[off]))
			reclen := int(*(*uint16)(unsafe.Pointer(&buf[off+16])))
			name := buf[off+19 : off+reclen]
			off += reclen
			if ino == 0 || name[0] == 0 || (name[0] == '.' && (name[1] == 0 || (name[1] == '.' && name[2] == 0))) || u.known(ino) {
				continue
			}
			var st syscall.Stat_t
			_, _, e := syscall.Syscall6(sysFstatat, uintptr(fd), uintptr(unsafe.Pointer(&name[0])), uintptr(unsafe.Pointer(&st)), atSymlinkNofollw, 0, 0)
			if e != 0 || !u.count(st.Ino, st.Blocks) {
				continue
			}
			if st.Mode&syscall.S_IFMT == syscall.S_IFDIR {
				for i, c := range name {
					if c == 0 {
						name = name[:i]
						break
					}
				}
				cfd, err := syscall.Openat(fd, string(name), syscall.O_RDONLY|syscall.O_DIRECTORY|syscall.O_NOFOLLOW|syscall.O_CLOEXEC, 0)
				if err == nil {
					cb := direntPool.Get().(*[]byte)
					u.dir(cfd, *cb)
					direntPool.Put(cb)
				}
			}
		}
	}
}
