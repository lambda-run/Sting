// Native shared-memory files, descriptors and readiness for Emscripten 4.0.10.
// Linked with wasmfs-sdk.patch; no legacy JS filesystem participates in I/O.
#include "wasmfs.h"
#include "backend.h"
#include <emscripten.h>
#include <emscripten/wasmfs.h>
#include <algorithm>
#include <atomic>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstdarg>
#include <cstring>
#include <mutex>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <termios.h>
#include <unistd.h>

using namespace wasmfs;
extern "C" {
int sting_poll_wait(struct pollfd*, unsigned, int);
int sting_file_wait(uintptr_t, int);
void sting_fs_notify();
int sting_socket_op(int, int, uintptr_t, size_t);
int sting_tty_op(int, uintptr_t, size_t);
int sting_lazy_request(int, uintptr_t);
}

namespace {
class BufferFile : public DataFile {
protected:
  uint8_t* bytes;
  size_t size;
  bool immutable;
  int open(oflags_t flags) override {
    return immutable && ((flags & O_ACCMODE) != O_RDONLY || (flags & O_TRUNC)) ? -EROFS : 0;
  }
  int close() override { return 0; }
  off_t getSize() override { return size; }
  int setSize(off_t next) override {
    if (immutable) return -EROFS;
    if (next < 0 || uint64_t(next) > SIZE_MAX) return -EFBIG;
    if (size_t(next) == size) return 0;
    auto* replacement = static_cast<uint8_t*>(realloc(bytes, std::max<size_t>(next, 1)));
    if (!replacement) return -ENOMEM;
    if (size_t(next) > size) memset(replacement + size, 0, size_t(next) - size);
    bytes = replacement;
    size = next;
    return 0;
  }
  ssize_t read(uint8_t* dst, size_t len, off_t offset) override {
    if (offset < 0) return -EINVAL;
    if (uint64_t(offset) >= size) return 0;
    len = std::min(len, size - size_t(offset));
    memcpy(dst, bytes + offset, len);
    return len;
  }
  ssize_t write(const uint8_t* src, size_t len, off_t offset) override {
    if (immutable) return -EROFS;
    if (offset < 0 || uint64_t(offset) + len > SIZE_MAX) return -EFBIG;
    if (size_t(offset) + len > size) {
      int error = setSize(size_t(offset) + len);
      if (error) return error;
    }
    memcpy(bytes + offset, src, len);
    return len;
  }
  int flush() override { return 0; }
public:
  BufferFile(mode_t mode, wasmfs::backend_t backend, uint8_t* bytes, size_t size, bool immutable)
    : DataFile(mode, backend), bytes(bytes), size(size), immutable(immutable) {}
  ~BufferFile() override { free(bytes); }
  uint8_t* data() { return bytes; }
};

class BufferBackend final : public wasmfs::Backend {
public:
  uint8_t* pending = nullptr;
  size_t length = 0;
  bool immutable = false;
  std::shared_ptr<BufferFile> created;
  std::shared_ptr<DataFile> createFile(mode_t mode) override {
    created = std::make_shared<BufferFile>(mode, this, pending, length, immutable);
    pending = nullptr;
    return created;
  }
  std::shared_ptr<Directory> createDirectory(mode_t) override { return nullptr; }
  std::shared_ptr<Symlink> createSymlink(std::string) override { return nullptr; }
};
BufferBackend* bufferBackend() {
  static auto* backend = static_cast<BufferBackend*>(wasmFS.addBackend(std::make_unique<BufferBackend>()));
  return backend;
}

class LazyFile final : public BufferFile {
  enum { Unloaded = 0, Loading = 1, Loaded = 2 };
  std::atomic<int> state{Unloaded};
  int source;
  // A single in-flight fetch keeps this node alive even after unlink. Moving
  // the lease into finish avoids a registry allocation or a completion lock.
  std::shared_ptr<LazyFile> pending;
  int open(oflags_t flags) override {
    if ((flags & O_ACCMODE) != O_RDONLY || (flags & O_TRUNC)) return -EROFS;
    if (!armed) return 0; // The factory's temporary creation descriptor.
    if (int error = begin()) return error;
    for (;;) {
      int value = state.load(std::memory_order_acquire);
      if (value != Loading) return value == Loaded ? 0 : value;
      int result = sting_file_wait(uintptr_t(this), POLLIN);
      if (result < 0) return result;
    }
  }
public:
  bool armed = false;
  // JS metadata owns this native token until close, even after guest unlink.
  std::shared_ptr<LazyFile> owner;
  LazyFile(mode_t mode, wasmfs::backend_t backend, size_t size, int source)
    : BufferFile(mode, backend, nullptr, size, true), source(source) {}
  int begin() {
    int previous = Unloaded;
    if (!state.compare_exchange_strong(previous, Loading, std::memory_order_acq_rel)) {
      return previous < 0 ? previous : 0;
    }
    pending = std::static_pointer_cast<LazyFile>(shared_from_this());
    int error = sting_lazy_request(source, uintptr_t(this));
    if (error < 0) return finish(nullptr, 0, error);
    return 0;
  }
  int finish(uint8_t* data, size_t length, int error) {
    auto lease = std::move(pending);
    if (!lease) { free(data); return -EALREADY; }
    // The opener holds WasmFS's file mutex until descriptor publication.
    // Completion publishes bytes without taking that mutex or an OFD lock.
    if (!error && length != size) error = -EIO;
    if (error < 0) free(data);
    else bytes = data;
    state.store(error < 0 ? error : Loaded, std::memory_order_release);
    sting_fs_notify();
    return error;
  }
  int poll(oflags_t) override {
    int value = state.load(std::memory_order_acquire);
    return value == Loaded ? POLLIN | POLLOUT : value < 0 ? POLLERR : 0;
  }
};


class LazyBackend final : public wasmfs::Backend {
public:
  size_t length = 0;
  int source = 0;
  std::shared_ptr<LazyFile> created;
  std::shared_ptr<DataFile> createFile(mode_t mode) override {
    created = std::make_shared<LazyFile>(mode, this, length, source);
    return created;
  }
  std::shared_ptr<Directory> createDirectory(mode_t) override { return nullptr; }
  std::shared_ptr<Symlink> createSymlink(std::string) override { return nullptr; }
};
LazyBackend* lazyBackend() {
  static auto* backend = static_cast<LazyBackend*>(wasmFS.addBackend(std::make_unique<LazyBackend>()));
  return backend;
}

class SocketFile final : public DataFile {
  int id;
  std::atomic<bool> nonblock{false};
  int open(oflags_t flags) override { descriptorFlags(flags); return 0; }
  int close() override { return sting_socket_op(id, 3, 0, 0); }
  off_t getSize() override { return 0; }
  int setSize(off_t) override { return -EINVAL; }
  int flush() override { return 0; }
  ssize_t read(uint8_t* p, size_t n, off_t) override {
    if (!n) return 0;
    for (;;) {
      int result = sting_socket_op(id, 0, uintptr_t(p), n);
      if (result != -EAGAIN || nonblock) return result;
      result = sting_file_wait(uintptr_t(this), POLLIN);
      if (result < 0) return result;
    }
  }
  ssize_t write(const uint8_t* p, size_t n, off_t) override { return sting_socket_op(id, 1, uintptr_t(p), n); }
public:
  SocketFile(int id) : DataFile(0666, NullBackend, S_IFSOCK), id(id) { seekable = false; }
  int poll(oflags_t) override {
    int mask = sting_socket_op(id, 2, 0, 0);
    return mask < 0 ? POLLNVAL : mask;
  }
  int ioctl(int request, uintptr_t arg) override { return sting_socket_op(id, request, arg, 0); }
  int socketId() override { return id; }
  void descriptorFlags(oflags_t flags) override { nonblock = flags & O_NONBLOCK; }
};

class TerminalFile final : public DataFile {
  std::atomic<bool> nonblock{false};
  int open(oflags_t flags) override { descriptorFlags(flags); return 0; }
  int close() override { return 0; }
  off_t getSize() override { return 0; }
  int setSize(off_t) override { return -EINVAL; }
  int flush() override { return 0; }
  ssize_t read(uint8_t* p, size_t n, off_t) override {
    if (!n) return 0;
    for (;;) {
      int result = sting_tty_op(0, uintptr_t(p), n);
      if (result != -EAGAIN || nonblock) return result;
      result = sting_file_wait(uintptr_t(this), POLLIN);
      if (result < 0) return result;
    }
  }
  ssize_t write(const uint8_t* p, size_t n, off_t) override {
    for (;;) {
      int result = sting_tty_op(1, uintptr_t(p), n);
      if (result != -EAGAIN || nonblock) return result;
      result = sting_file_wait(uintptr_t(this), POLLOUT);
      if (result < 0) return result;
    }
  }
public:
  TerminalFile(int) : DataFile(0666, NullBackend, S_IFCHR) { seekable = false; }
  int poll(oflags_t) override { return sting_tty_op(2, 0, 0); }
  int ioctl(int request, uintptr_t arg) override { return sting_tty_op(request, arg, 0); }
  void descriptorFlags(oflags_t flags) override { nonblock = flags & O_NONBLOCK; }
};

struct PipeData {
  std::mutex mutex;
  std::array<uint8_t, 65536> bytes;
  size_t begin = 0, used = 0;
  unsigned readers = 0, writers = 0;
};
class PipeFile final : public DataFile {
  std::shared_ptr<PipeData> data;
  bool reader;
  std::atomic<bool> nonblock{false};
  int open(oflags_t flags) override {
    nonblock = flags & O_NONBLOCK;
    std::lock_guard<std::mutex> lock(data->mutex);
    (reader ? data->readers : data->writers)++;
    return 0;
  }
  int close() override {
    { std::lock_guard<std::mutex> lock(data->mutex); (reader ? data->readers : data->writers)--; }
    sting_fs_notify();
    return 0;
  }
  off_t getSize() override { std::lock_guard<std::mutex> lock(data->mutex); return data->used; }
  int setSize(off_t) override { return -EINVAL; }
  int flush() override { return 0; }
  ssize_t read(uint8_t* dst, size_t len, off_t) override {
    if (!reader) return -EBADF;
    if (!len) return 0;
    for (;;) {
      {
        std::lock_guard<std::mutex> lock(data->mutex);
        if (data->used) {
          len = std::min(len, data->used);
          size_t first = std::min(len, data->bytes.size() - data->begin);
          memcpy(dst, data->bytes.data() + data->begin, first);
          memcpy(dst + first, data->bytes.data(), len - first);
          data->begin = (data->begin + len) % data->bytes.size();
          data->used -= len;
          sting_fs_notify();
          return len;
        }
        if (!data->writers) return 0;
      }
      if (nonblock) return -EAGAIN;
      int result = sting_file_wait(uintptr_t(this), POLLIN);
      if (result < 0) return result;
    }
  }
  ssize_t write(const uint8_t* src, size_t len, off_t) override {
    if (reader) return -EBADF;
    size_t done = 0;
    while (done < len) {
      {
        std::lock_guard<std::mutex> lock(data->mutex);
        if (!data->readers) return done ? done : -EPIPE;
        size_t space = data->bytes.size() - data->used;
        // Writes no larger than PIPE_BUF remain atomic.
        if (space && (len > 4096 || space >= len)) {
          size_t count = std::min(len - done, space);
          size_t end = (data->begin + data->used) % data->bytes.size();
          size_t first = std::min(count, data->bytes.size() - end);
          memcpy(data->bytes.data() + end, src + done, first);
          memcpy(data->bytes.data(), src + done + first, count - first);
          data->used += count;
          done += count;
          sting_fs_notify();
          if (done == len) return done;
        }
      }
      if (nonblock) return done ? done : -EAGAIN;
      int result = sting_file_wait(uintptr_t(this), POLLOUT);
      if (result < 0) return done ? done : result;
    }
    return done;
  }
public:
  PipeFile(std::shared_ptr<PipeData> data, bool reader)
    : DataFile(0666, NullBackend, S_IFIFO), data(data), reader(reader) { seekable = false; }
  void descriptorFlags(oflags_t flags) override { nonblock = flags & O_NONBLOCK; }
  int poll(oflags_t) override {
    std::lock_guard<std::mutex> lock(data->mutex);
    if (reader) return (data->used ? POLLIN : 0) | (!data->writers ? POLLHUP : 0);
    return (data->bytes.size() - data->used >= 4096 ? POLLOUT : 0) | (!data->readers ? POLLERR : 0);
  }
  int ioctl(int request, uintptr_t arg) override {
    if (request != FIONREAD) return -ENOTTY;
    std::lock_guard<std::mutex> lock(data->mutex);
    *reinterpret_cast<int*>(arg) = data->used;
    return 0;
  }
};
int addFile(std::shared_ptr<DataFile> file, oflags_t flags) {
  std::shared_ptr<OpenFileState> state;
  int error = OpenFileState::create(file, flags, state);
  if (error) return error;
  return wasmFS.getFileTable().locked().addEntry(state);
}
}

namespace wasmfs::SpecialFiles {
std::shared_ptr<DataFile> getStdin() { static auto f = std::make_shared<TerminalFile>(0); return f; }
std::shared_ptr<DataFile> getStdout() { static auto f = std::make_shared<TerminalFile>(1); return f; }
std::shared_ptr<DataFile> getStderr() { static auto f = std::make_shared<TerminalFile>(2); return f; }
}

extern "C" {
EMSCRIPTEN_KEEPALIVE uintptr_t sting_poll_cell() { thread_local int cell; return uintptr_t(&cell); }
EMSCRIPTEN_KEEPALIVE int sting_socket_fd(int id, int flags) { return addFile(std::make_shared<SocketFile>(id), O_RDWR | (flags & O_NONBLOCK)); }
EMSCRIPTEN_KEEPALIVE int sting_socket_id(int fd) {
  auto state = wasmFS.getFileTable().locked().getEntry(fd);
  if (!state) return -EBADF;
  return state->locked().getFile()->socketId();
}
EMSCRIPTEN_KEEPALIVE int sting_file_poll(uintptr_t file, int events) {
  return reinterpret_cast<File*>(file)->poll(0) & (events | POLLERR | POLLHUP | POLLNVAL);
}
EMSCRIPTEN_KEEPALIVE int sting_poll_scan(struct pollfd* fds, unsigned count) {
  int ready = 0;
  for (unsigned i = 0; i < count; ++i) {
    auto& fd = fds[i];
    fd.revents = 0;
    if (fd.fd < 0) continue;
    auto state = wasmFS.getFileTable().locked().getEntry(fd.fd);
    int mask = POLLNVAL;
    if (state) {
      std::shared_ptr<File> file;
      oflags_t flags;
      { auto locked = state->locked(); file = locked.getFile(); flags = locked.getFlags(); }
      mask = file->poll(flags);
    }
    if (mask & POLLIN) mask |= POLLRDNORM;
    if (mask & POLLOUT) mask |= POLLWRNORM;
    fd.revents = mask & (fd.events | POLLERR | POLLHUP | POLLNVAL);
    ready += fd.revents != 0;
  }
  return ready;
}
int __syscall_poll(intptr_t fds, int count, int timeout) { return sting_poll_wait(reinterpret_cast<struct pollfd*>(fds), count, timeout); }
int __syscall_pipe(intptr_t p) {
  if (!p) return -EFAULT;
  auto data = std::make_shared<PipeData>();
  auto* fds = reinterpret_cast<int*>(p);
  fds[0] = addFile(std::make_shared<PipeFile>(data, true), O_RDONLY);
  if (fds[0] < 0) return fds[0];
  fds[1] = addFile(std::make_shared<PipeFile>(data, false), O_WRONLY);
  if (fds[1] < 0) { close(fds[0]); return fds[1]; }
  return 0;
}
int __syscall_ioctl(int fd, int request, ...) {
  va_list arguments;
  va_start(arguments, request);
  uintptr_t arg = va_arg(arguments, uintptr_t);
  va_end(arguments);
  auto state = wasmFS.getFileTable().locked().getEntry(fd);
  if (!state) return -EBADF;
  return state->locked().getFile()->ioctl(request, arg);
}
int __syscall__newselect(int nfds, intptr_t r, intptr_t w, intptr_t e, intptr_t t) {
  if (nfds < 0 || nfds > FD_SETSIZE) return -EINVAL;
  auto* reads = reinterpret_cast<fd_set*>(r);
  auto* writes = reinterpret_cast<fd_set*>(w);
  auto* errors = reinterpret_cast<fd_set*>(e);
  auto* timeout = reinterpret_cast<timeval*>(t);
  if (timeout && (timeout->tv_sec < 0 || timeout->tv_usec < 0 || timeout->tv_usec >= 1000000)) return -EINVAL;
  thread_local std::array<struct pollfd, FD_SETSIZE> fds;
  unsigned count = 0;
  for (int fd = 0; fd < nfds; ++fd) {
    short events = 0;
    if (reads && FD_ISSET(fd, reads)) events |= POLLIN;
    if (writes && FD_ISSET(fd, writes)) events |= POLLOUT;
    if (errors && FD_ISSET(fd, errors)) events |= POLLPRI;
    if (events) fds[count++] = {fd, events, 0};
  }
  int ms = timeout ? std::min<int64_t>(INT32_MAX, int64_t(timeout->tv_sec) * 1000 + (timeout->tv_usec + 999) / 1000) : -1;
  double start = emscripten_get_now();
  int result = sting_poll_wait(fds.data(), count, ms);
  if (timeout) {
    int64_t left = std::max<int64_t>(0, int64_t(ms) * 1000 - int64_t((emscripten_get_now() - start) * 1000));
    timeout->tv_sec = left / 1000000; timeout->tv_usec = left % 1000000;
  }
  if (result < 0) return result;
  for (unsigned i = 0; i < count; ++i) if (fds[i].revents & POLLNVAL) return -EBADF;
  if (reads) FD_ZERO(reads);
  if (writes) FD_ZERO(writes);
  if (errors) FD_ZERO(errors);
  result = 0;
  for (unsigned i = 0; i < count; ++i) {
    auto fd = fds[i];
    if (reads && (fd.events & POLLIN) && (fd.revents & (POLLIN | POLLHUP | POLLERR))) { FD_SET(fd.fd, reads); ++result; }
    if (writes && (fd.events & POLLOUT) && (fd.revents & (POLLOUT | POLLERR))) { FD_SET(fd.fd, writes); ++result; }
    if (errors && (fd.events & POLLPRI) && (fd.revents & POLLPRI)) { FD_SET(fd.fd, errors); ++result; }
  }
  return result;
}
EMSCRIPTEN_KEEPALIVE int sting_fs_install(const char* path, uint8_t* bytes, size_t length, int mode, int immutable) {
  auto* backend = bufferBackend();
  if (unlink(path) && errno != ENOENT) { free(bytes); return -errno; }
  backend->pending = bytes; backend->length = length; backend->immutable = immutable;
  int fd = wasmfs_create_file(path, mode, reinterpret_cast<::backend_t>(backend));
  if (backend->pending) { free(backend->pending); backend->pending = nullptr; }
  backend->created.reset();
  if (fd < 0) return fd;
  return close(fd) ? -errno : 0;
}
EMSCRIPTEN_KEEPALIVE uintptr_t sting_fs_lazy_install(const char* path, size_t length, int mode, int source) {
  if (unlink(path) && errno != ENOENT) return 0;
  auto* backend = lazyBackend();
  backend->length = length;
  backend->source = source;
  int fd = wasmfs_create_file(path, mode, reinterpret_cast<::backend_t>(backend));
  auto file = std::move(backend->created);
  if (fd < 0 || !file) return 0;
  if (close(fd)) return 0;
  file->owner = file;
  file->armed = true;
  return uintptr_t(file.get());
}
EMSCRIPTEN_KEEPALIVE int sting_fs_lazy_begin(uintptr_t token) {
  return reinterpret_cast<LazyFile*>(token)->begin();
}
EMSCRIPTEN_KEEPALIVE void sting_fs_lazy_release(uintptr_t token) {
  auto owner = std::move(reinterpret_cast<LazyFile*>(token)->owner);
}
EMSCRIPTEN_KEEPALIVE int sting_fs_lazy_complete(uintptr_t token, uint8_t* bytes, size_t length, int error) {
  return reinterpret_cast<LazyFile*>(token)->finish(bytes, length, error);
}
EMSCRIPTEN_KEEPALIVE int sting_fs_open(const char* path) { int fd = open(path, O_RDONLY); return fd < 0 ? -errno : fd; }
EMSCRIPTEN_KEEPALIVE int sting_fs_close(int fd) { return close(fd) ? -errno : 0; }
EMSCRIPTEN_KEEPALIVE int sting_fs_mkdir(const char* path, int mode) { return mkdir(path, mode) ? -errno : 0; }
EMSCRIPTEN_KEEPALIVE int sting_fs_chmod(const char* path, int mode) { return chmod(path, mode) ? -errno : 0; }
EMSCRIPTEN_KEEPALIVE int sting_fs_unlink(const char* path) { return unlink(path) ? -errno : 0; }
EMSCRIPTEN_KEEPALIVE int sting_fs_size(int fd) { struct stat st; return fstat(fd, &st) ? -errno : st.st_size > INT32_MAX ? -EFBIG : int(st.st_size); }
EMSCRIPTEN_KEEPALIVE uintptr_t sting_fs_buffer(int fd) {
  auto state = wasmFS.getFileTable().locked().getEntry(fd);
  if (!state) return 0;
  auto file = state->locked().getFile();
  auto* backend = file->getBackend();
  if (backend != bufferBackend() && backend != lazyBackend()) return 0;
  return uintptr_t(static_cast<BufferFile*>(file.get())->data());
}
EMSCRIPTEN_KEEPALIVE int sting_fs_read(int fd, void* p, size_t n) { ssize_t got = read(fd, p, n); return got < 0 ? -errno : got; }
}
