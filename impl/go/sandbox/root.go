package sandbox

import (
	"io/fs"
	"os"
)

// Root is the sandbox's project-rooted file view. On Linux it is an os.Root
// over the sandbox's merged filesystem; on Darwin the guest workspace is the
// working tree, so it is backed by guest execs over the wire — writes never
// touch the host lower until Apply.
type Root interface {
	Open(name string) (fs.File, error)
	OpenFile(name string, flag int, perm fs.FileMode) (fs.File, error)
	ReadFile(name string) ([]byte, error)
	WriteFile(name string, data []byte, perm fs.FileMode) error
	Stat(name string) (fs.FileInfo, error)
	Lstat(name string) (fs.FileInfo, error)
	Mkdir(path string, perm fs.FileMode) error
	MkdirAll(path string, perm fs.FileMode) error
	Remove(name string) error
	RemoveAll(path string) error
	Rename(oldname, newname string) error
	Chmod(name string, mode fs.FileMode) error
	Symlink(oldname, newname string) error
	Link(oldname, newname string) error
	Readlink(name string) (string, error)
	OpenRoot(name string) (Root, error)
	Name() string
	FS() fs.FS
	Close() error
}

// osRoot adapts a host *os.Root to Root where the sandbox's merged tree is a
// real host filesystem (Linux).
type osRoot struct{ *os.Root }

// OpenRoot returns the host path as a Root (noSandbox workspaces).
func OpenRoot(path string) (Root, error) {
	r, err := os.OpenRoot(path)
	if err != nil {
		return nil, err
	}
	return osRoot{r}, nil
}

// Open returns the file as an fs.File.
func (r osRoot) Open(name string) (fs.File, error) { return r.Root.Open(name) }

// OpenFile returns the file as an fs.File.
func (r osRoot) OpenFile(name string, flag int, perm fs.FileMode) (fs.File, error) {
	return r.Root.OpenFile(name, flag, perm)
}

// OpenRoot returns a subroot with the Root interface.
func (r osRoot) OpenRoot(name string) (Root, error) {
	sub, err := r.Root.OpenRoot(name)
	if err != nil {
		return nil, err
	}
	return osRoot{sub}, nil
}
