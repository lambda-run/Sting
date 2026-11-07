package store

import (
	"os"
	"syscall"
)

// Use Go's native directory decoder rather than reinterpreting Darwin
// entries as Linux dirent64. Every stat/open remains descriptor-relative.
func (u *usageScan) dir(fd int, _ []byte) {
	file := os.NewFile(uintptr(fd), "store scan")
	defer file.Close()
	for {
		names, err := file.Readdirnames(256)
		for _, name := range names {
			var st syscall.Stat_t
			if fstatat(fd, name, &st) != nil || !u.count(st.Ino, st.Blocks) {
				continue
			}
			if st.Mode&syscall.S_IFMT == syscall.S_IFDIR {
				child, openErr := openat(fd, name, syscall.O_RDONLY|syscall.O_DIRECTORY|syscall.O_NOFOLLOW|syscall.O_CLOEXEC, 0)
				if openErr == nil {
					u.dir(child, nil)
				}
			}
		}
		if err != nil || len(names) == 0 {
			return
		}
	}
}
