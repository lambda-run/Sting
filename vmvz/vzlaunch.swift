// sting-vzlaunch — production no-NIC Virtualization.framework guest bootstrap.
//
// Design contract (docs/macos-backend-design.md): the Linux guest runs with
// NO virtual network interface — isolation is enforced by the absence of a
// NIC, not a firewall rule. Host↔guest control travels only over a
// virtio-socket (vsock) device; the guest exposes the broker listener and the
// host dials per-operation connections. A serial device carries the guest
// console to a host fd for bring-up/diagnostics.
//
// Usage: sting-vzlaunch --kernel <vmlinux> --initramfs <initrd>
//        [--disk <raw>] [--console-fd <fd>] [--cpus N] [--memory MiB]
//        [--vsock-port N --vsock-unix <path>]
//
// The process owns the VM for its lifetime; SIGTERM/SIGINT stop it cleanly.
import Foundation
import Virtualization

@main
struct VZLaunch {
    // vsock port for the guest→host egress forwarder; the guest's loopback
    // proxy dials VMADDR_CID_HOST:netFwdPort carrying the target host:port.
    static let netFwdPort: UInt32 = 1026

    static func main() {
        // A write/send to a socket fd whose peer already closed raises SIGPIPE,
        // which by default kills the whole launcher (launchd last-exit 13) —
        // taking down the unix listener and every bridged connection. Ignore it
        // so pump writes surface as EPIPE errors the loops already handle.
        signal(SIGPIPE, SIG_IGN)
        do {
            let cfg = try Config.parse(CommandLine.arguments)
            try VZLaunch.run(cfg)
        } catch {
            FileHandle.standardError.write("sting-vzlaunch: \(error)\n".data(using: .utf8)!)
            exit(2)
        }
    }

    struct Config {
        var kernel: URL?
        var initramfs: URL?
        var disk: URL?
        var consoleOut: FileHandle = .standardOutput
        var cpus = 2
        var memoryMiB: UInt64 = 4096
        var vsockPort: UInt32 = 1024
        var vsockUnix: String?
        var nvram: URL?
        var efi = false
        var identifier: URL = URL(fileURLWithPath:
            NSHomeDirectory() + "/.local/share/sting/vmvz/vz-identifier")
        var cmdline: String =
            // cpuidle.off=1: idle vCPUs under VZ can miss timer wakeups and
            // trip rcu_preempt stalls that freeze the guest — keep vCPUs out
            // of idle states so guest work is never descheduled mid-request.
            "console=hvc0 panic=1 oops=panic printk.devkmsg=on cpuidle.off=1 idle=poll"

        static func parse(_ argv: [String]) throws -> Config {
            var c = Config()
            var i = 1
            while i < argv.count {
                let a = argv[i]
                let val = { () throws -> String in
                    i += 1
                    guard i < argv.count else { throw Err.arg(a) }
                    return argv[i]
                }
                switch a {
                case "--kernel": c.kernel = URL(fileURLWithPath: try val())
                case "--initramfs": c.initramfs = URL(fileURLWithPath: try val())
                case "--disk": c.disk = URL(fileURLWithPath: try val())
                case "--cpus": c.cpus = Int(try val()) ?? 2
                case "--memory": c.memoryMiB = UInt64(try val()) ?? 4096
                case "--vsock-port": c.vsockPort = UInt32(try val()) ?? 1024
                case "--vsock-unix": c.vsockUnix = try val()
                case "--console-fd":
                    let fd = Int32(try val()) ?? -1
                    guard fd >= 0 else { throw Err.arg(a) }
                    c.consoleOut = FileHandle(fileDescriptor: fd, closeOnDealloc: false)
                case "--console-file":
                    let path = try val()
                    FileManager.default.createFile(atPath: path, contents: nil)
                    c.consoleOut = try FileHandle(forWritingTo: URL(fileURLWithPath: path))
                case "--cmdline": c.cmdline = try val()
                case "--efi": c.efi = true
                case "--nvram": c.nvram = URL(fileURLWithPath: try val())
                default: throw Err.arg(a)
                }
                i += 1
            }
            guard c.kernel != nil, c.initramfs != nil else {
                throw Err.arg("--kernel and --initramfs are required")
            }
            return c
        }
    }

    enum Err: Error, CustomStringConvertible {
        case arg(String), vm(String)
        var description: String {
            switch self {
            case .arg(let s): return "bad argument: \(s)"
            case .vm(let s): return s
            }
        }
    }

    static func run(_ c: Config) throws {
        let vm = VZVirtualMachineConfiguration()
        if c.efi {
            // PE32 EFI-stub kernel: boot via VZEFIBootLoader; the NVRAM store
            // persists boot state. The ESP (kernel+initrd) is a vfat dir on
            // the disk image the stub reads by its own path resolution.
            let eb = VZEFIBootLoader()
            let nv = c.nvram ?? c.kernel!
                .deletingLastPathComponent().appendingPathComponent("nvram.bin")
            if !FileManager.default.fileExists(atPath: nv.path) {
                _ = try VZEFIVariableStore(creatingVariableStoreAt: nv)
            }
            eb.variableStore = VZEFIVariableStore(url: nv)
            vm.bootLoader = eb
            // The ESP holds BOOTAA64.EFI + initramfs; attach it as the
            // EFI boot disk so the firmware loads the kernel stub.
            if let d = c.disk {
                let st = VZVirtioBlockDeviceConfiguration(
                    attachment: try VZDiskImageStorageDeviceAttachment(
                        url: d, readOnly: false))
                vm.storageDevices = [st]
            }
        } else {
            let boot = VZLinuxBootLoader(kernelURL: c.kernel!)
            boot.initialRamdiskURL = c.initramfs!
            boot.commandLine = c.cmdline
            vm.bootLoader = boot
        }
        vm.cpuCount = c.cpus
        vm.memorySize = c.memoryMiB * 1024 * 1024
        // NO VZNetworkDevice: guest↔host 127.0.0.1 is bridged over the vsock
        // NetForwardListener, not a NIC.
        vm.entropyDevices = [VZVirtioEntropyDeviceConfiguration()]

        // The VZ EFI firmware needs a platform configuration and a graphics
        // device (GOP) to run its boot path — without a display the firmware
        // never scans the ESP (Lima attaches both for headless guests too).
        let mid: VZGenericMachineIdentifier
        if let data = try? Data(contentsOf: c.identifier),
            let m = VZGenericMachineIdentifier(dataRepresentation: data) {
            mid = m
        } else {
            mid = VZGenericMachineIdentifier()
            try? mid.dataRepresentation.write(to: c.identifier)
        }
        let platform = VZGenericPlatformConfiguration()
        platform.machineIdentifier = mid
        vm.platform = platform

        let gpu = VZVirtioGraphicsDeviceConfiguration()
        gpu.scanouts = [VZVirtioGraphicsScanoutConfiguration(
            widthInPixels: 1280, heightInPixels: 800)]
        vm.graphicsDevices = [gpu]

        let serial = VZVirtioConsoleDeviceSerialPortConfiguration()
        serial.attachment = VZFileHandleSerialPortAttachment(
            fileHandleForReading: nil, fileHandleForWriting: c.consoleOut)
        vm.serialPorts = [serial]

        // virtio-socket: the only host↔guest transport.
        let sock = VZVirtioSocketDeviceConfiguration()
        vm.socketDevices = [sock]

        if let disk = c.disk, !c.efi {
            let store = VZVirtioBlockDeviceConfiguration(
                attachment: try VZDiskImageStorageDeviceAttachment(
                    url: disk, readOnly: false))
            vm.storageDevices = [store]
        }

        do { try vm.validate() } catch {
            FileHandle.standardError.write("validate: \(error)\n".data(using:.utf8)!)
            throw Err.vm("config rejected")
        }
        FileHandle.standardError.write("config ok; starting\n".data(using:.utf8)!)

        let machine = VZVirtualMachine(configuration: vm)
        let delegate = Delegate()
        machine.delegate = delegate

        // VZVirtualMachine.start's completion is a GCD main-queue block —
        // dispatchMain() must pump it; on failure exit with the error.
        machine.start { r in
            switch r {
            case .success:
                FileHandle.standardError.write("vm running\n".data(using: .utf8)!)
            case .failure(let e):
                FileHandle.standardError.write("start: \(e.localizedDescription)\n"
                    .data(using: .utf8)!)
                exit(1)
            }
        }

        // vsock bridge: the guest listens on c.vsockPort; the host dials
        // per-operation connections on demand through socketDevice.
        let socketDevice = machine.socketDevices[0] as! VZVirtioSocketDevice
        if let vsockUnix = c.vsockUnix {
            try VsockBridge(unixPath: vsockUnix, port: c.vsockPort,
                            device: socketDevice).serve()
        }
        // guest→host egress forwarder: the guest's loopback proxy dials
        // VMADDR_CID_HOST:netFwdPort carrying the target host:port; each
        // accepted connection is dialed on the host's network.
        let fwd = NetForwardListener()
        socketDevice.setSocketListener(fwd.listener, forPort: Self.netFwdPort)
        fwd.listener.delegate = fwd

        // Own the VM until a stop signal; dispatchMain pumps VZ callbacks.
        signal(SIGTERM) { _ in exit(0) }
        signal(SIGINT) { _ in exit(0) }
        func poll() {
            FileHandle.standardError.write("vm state=\(machine.state.rawValue)\n".data(using: .utf8)!)
            DispatchQueue.main.asyncAfter(deadline: .now() + 5) { poll() }
        }
        DispatchQueue.main.asyncAfter(deadline: .now() + 5) { poll() }
        dispatchMain()
    }

    final class Delegate: NSObject, VZVirtualMachineDelegate {
        func guestDidStop(_ virtualMachine: VZVirtualMachine) {
            FileHandle.standardError.write("guest stopped\n".data(using: .utf8)!)
        }
        func virtualMachine(_ virtualMachine: VZVirtualMachine, didStopWithError error: Error) {
            FileHandle.standardError.write("vm stopped: \(error)\n".data(using: .utf8)!)
        }
        func virtualMachine(_ virtualMachine: VZVirtualMachine, networkDevice: VZNetworkDevice, attachmentWasDisconnectedWithError error: Error) {
            FileHandle.standardError.write("net detach: \(error)\n".data(using: .utf8)!)
        }
    }
}

// VsockBridge accepts a Unix socket and pipes it to the guest vsock port.
// vsock and socket writes can both return short — a partial write must
// resume, never drop the pipe. On a nonblocking fd a full send buffer
// reports EAGAIN: wait for POLLOUT and retry rather than dropping bytes
// and tearing down the connection.
func writeAll(_ fd: Int32, _ bytes: [UInt8], _ n: Int) -> Bool {
    var off = 0
    while off < n {
        let w = bytes.withUnsafeBufferPointer { bp in
            write(fd, bp.baseAddress! + off, n - off)
        }
        if w > 0 { off += w; continue }
        if w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) {
            var pfd = pollfd(fd: fd, events: Int16(POLLOUT), revents: 0)
            // 30s POLLOUT budget: a busy or briefly descheduled peer must
            // not cost the connection — large transfers legitimately pause
            // the peer's reads for seconds while it drains its buffers.
            if poll(&pfd, 1, 30000) > 0 && pfd.revents & Int16(POLLOUT) != 0 { continue }
        }
        return false
    }
    return true
}

final class VsockBridge {
    let unixPath: String
    let port: UInt32
    let device: VZVirtioSocketDevice

    init(unixPath: String, port: UInt32, device: VZVirtioSocketDevice) {
        self.unixPath = unixPath; self.port = port; self.device = device
    }

    func serve() throws {
        unlink(unixPath)
        var addr = sockaddr_un()
        addr.sun_family = sa_family_t(AF_UNIX)
        addr.sun_len = UInt8(MemoryLayout<sockaddr_un>.size)
        _ = withUnsafeMutableBytes(of: &addr.sun_path) { dst in
            unixPath.withCString {
                strncpy(dst.baseAddress!.assumingMemoryBound(to: CChar.self), $0, 103)
            }
        }
        let fd = socket(AF_UNIX, SOCK_STREAM, 0)
        guard fd >= 0 else { throw VZLaunch.Err.vm("socket: \(errno)") }
        // fd is owned by the accept loop for the process lifetime — do not close.
        let len = socklen_t(MemoryLayout<sockaddr_un>.size)
        let bound = withUnsafeBytes(of: &addr) { aptr in
            bind(fd, aptr.baseAddress!.assumingMemoryBound(to: sockaddr.self), len)
        }
        guard bound == 0 else { throw VZLaunch.Err.vm("bind: \(errno)") }
        guard listen(fd, 128) == 0 else { throw VZLaunch.Err.vm("listen: \(errno)") }

        // The accept loop must not share DispatchQueue.global: blocking
        // per-connection pumps pin the pool's worker threads and can starve
        // accept until listen's backlog refuses new connections. A dedicated
        // thread keeps accept immune to pump blocking.
        Thread.detachNewThread { [self] in
            while true {
                let c = accept(fd, nil, nil)
                guard c >= 0 else { continue }
                bridge(c)
            }
        }
    }

    // Bridge one accepted Unix fd to the guest vsock port. The socket
    // connection is a plain fd — read/write it directly; a DispatchSource
    // drives both directions until either side closes.
    func bridge(_ unixFD: Int32) {
        FileHandle.standardError.write("vsock connect issued port=\(port)\n".data(using: .utf8)!)
        // VZ requires every device call on the VM's dispatch queue — the
        // main queue for the default init. Called off-queue, connect's
        // completion never fires.
        DispatchQueue.main.async { [self] in
            device.connect(toPort: port) { result in
                switch result {
                case .failure(let err):
                    FileHandle.standardError.write("vsock connect: \(err)\n".data(using: .utf8)!)
                    close(unixFD)
                case .success(let conn):
                    FileHandle.standardError.write("vsock connected port=\(self.port)\n".data(using: .utf8)!)
                    let vfd = conn.fileDescriptor
                    // conn owns vfd; keep the object alive for the bridge lifetime.
                    // VZ's connection fd is BLOCKING despite the pump's EAGAIN
                    // handling below — a blocking write() wedges the pump thread
                    // inside the kernel with no POLLOUT escape, serializing both
                    // directions behind one stuck send. Force nonblocking so
                    // writeAll's EAGAIN+POLLOUT retry actually runs.
                    _ = fcntl(vfd, F_SETFL, fcntl(vfd, F_GETFL) | O_NONBLOCK)
                    // The blocking pump runs on a dedicated thread so a wedged
                    // connection cannot exhaust the global pool and starve accept.
                    Thread.detachNewThread {
                        defer { _ = conn }
                        // The client end is made nonblocking so a stalled
                        // reader cannot wedge its pump inside write;
                        // reads then report EAGAIN and writes take writeAll's
                        // POLLOUT wait like the vsock side.
                        let flags = fcntl(unixFD, F_GETFL)
                        _ = fcntl(unixFD, F_SETFL, flags | O_NONBLOCK)
                        var up = 0, down = 0
                        var reasonUp = "loop", reasonDown = "loop"
                        let downDone = DispatchSemaphore(value: 0)
                        // Teardown flag shared with the down thread: the join
                        // below sets it so a thread parked in poll wakes on
                        // its tick and never writes into a closed unixFD —
                        // the number could be reused by a later accept.
                        let dieLock = NSLock()
                        var dyingBox = false
                        let isDying = { () -> Bool in
                            dieLock.lock(); defer { dieLock.unlock() }
                            return dyingBox
                        }
                        let setDying = { dieLock.lock(); dyingBox = true; dieLock.unlock() }
                        // Each direction gets its own thread: a single-threaded
                        // pump parked in writeAll starves inbound reads, and
                        // under full-duplex exec load (a stdin flood answered
                        // by a stdout flood) the peer's unread output wedges
                        // both directions at once. EOF on a side half-closes
                        // the peer's write end so in-flight bytes still drain
                        // and the guest sees a clean request-loop EOF; a
                        // shutdown failure is not fatal — a dead peer ends the
                        // other direction on its own.
                        Thread.detachNewThread {
                            var buf = [UInt8](repeating: 0, count: 1 << 15)
                            while true {
                                if isDying() { reasonDown = "dead"; break }
                                var pfd = pollfd(fd: vfd, events: Int16(POLLIN), revents: 0)
                                if poll(&pfd, 1, 1000) < 0 { reasonDown = "poll \(errno)"; break }
                                if pfd.revents & Int16(POLLERR | POLLNVAL) != 0 {
                                    reasonDown = "err r=\(pfd.revents)"
                                    _ = shutdown(unixFD, SHUT_RD) // wake the up poll: conn is dead
                                    break
                                }
                                if pfd.revents & Int16(POLLIN | POLLHUP) == 0 { continue }
                                let n = read(vfd, &buf, buf.count)
                                // Re-check after the read: if the up side's
                                // join already timed out and flagged teardown,
                                // unixFD may be closed and reused — never
                                // write guest bytes into a recycled fd.
                                if n > 0 {
                                    if isDying() { reasonDown = "dead"; break }
                                    if !writeAll(unixFD, buf, n) {
                                        reasonDown = "unix write e=\(errno)"
                                        _ = shutdown(unixFD, SHUT_RD)
                                        break
                                    }
                                    down += n
                                } else if n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK) {
                                    _ = shutdown(unixFD, SHUT_WR)
                                    reasonDown = "eof"
                                    break
                                }
                            }
                            downDone.signal()
                        }
                        var buf = [UInt8](repeating: 0, count: 1 << 15)
                        while true {
                            var pfd = pollfd(fd: unixFD, events: Int16(POLLIN), revents: 0)
                            if poll(&pfd, 1, -1) < 0 { reasonUp = "poll \(errno)"; break }
                            if pfd.revents & Int16(POLLERR | POLLNVAL) != 0 {
                                reasonUp = "err r=\(pfd.revents)"; break
                            }
                            if pfd.revents & Int16(POLLIN | POLLHUP) == 0 { continue }
                            let n = read(unixFD, &buf, buf.count)
                            if n > 0 {
                                if !writeAll(vfd, buf, n) { reasonUp = "vsock write e=\(errno)"; break }
                                up += n
                            } else if n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK) {
                                _ = shutdown(vfd, SHUT_WR)
                                reasonUp = "eof"
                                break
                            }
                        }
                        // Bound the surviving direction's drain — a peer that
                        // never closes back cannot pin the pump open. If it
                        // is still running, flag teardown and shut the client
                        // end so a write in flight fails, then join again:
                        // the down thread must not outlive the close or it
                        // could write into a reused descriptor.
                        if downDone.wait(timeout: .now() + 2) == .timedOut {
                            setDying()
                            _ = shutdown(unixFD, SHUT_RDWR)
                            _ = downDone.wait(timeout: .now() + 2)
                        }
                        FileHandle.standardError.write("vsock pump end: \(reasonUp)/\(reasonDown) up=\(up) down=\(down)\n".data(using: .utf8)!)
                        close(unixFD)
                    }
                }
            }
        }
    }

}

// MARK: - guest→host egress forwarder
// The guest runs a loopback proxy bound to 127.0.0.1 on its ephemeral range;
// each accepted connection is bridged over vsock to VZLaunch.netFwdPort. The
// guest sends one ASCII line, "host:port\n" (IPv6 literals bracketed), and
// this listener resolves and connect()s that target on the host's network —
// DNS happens host-side because the no-NIC guest has none — then pumps both
// directions. Net-enabled sandboxes opt into this egress; no-net sandboxes
// get no proxy env and cannot reach the listener.
final class NetForwardListener: NSObject, VZVirtioSocketListenerDelegate {
    let listener = VZVirtioSocketListener()

    func listener(_ listener: VZVirtioSocketListener,
                  shouldAcceptNewConnection connection: VZVirtioSocketConnection,
                  from socketDevice: VZVirtioSocketDevice) -> Bool {
        let fd = connection.fileDescriptor
        Thread.detachNewThread {
            defer { _ = connection } // keep conn alive for the bridge
            self.bridge(fd)
        }
        return true
    }

    // readTarget consumes the "host:port\n" preamble, bounded at 512 bytes
    // and 30s idle: a conn that opens but never sends its target must not
    // pin a bridge thread on a blocking read forever.
    func readTarget(_ vfd: Int32) -> (host: String, port: String)? {
        var line = [UInt8]()
        var one = [UInt8](repeating: 0, count: 1)
        while line.count < 512 {
            var pfd = pollfd(fd: vfd, events: Int16(POLLIN), revents: 0)
            if poll(&pfd, 1, 30000) <= 0 { return nil }
            let n = read(vfd, &one, 1)
            if n <= 0 { return nil }
            if one[0] == 0x0a { break }
            line.append(one[0])
        }
        guard line.count < 512,
              let text = String(bytes: line, encoding: .utf8) else { return nil }
        var host = text, port = ""
        if text.hasPrefix("["), let end = text.firstIndex(of: "]") {
            host = String(text[text.index(after: text.startIndex)..<end])
            let rest = text[text.index(after: end)...]
            guard rest.hasPrefix(":") else { return nil }
            port = String(rest.dropFirst())
        } else if let colon = text.lastIndex(of: ":") {
            host = String(text[..<colon])
            port = String(text[text.index(after: colon)...])
        } else {
            return nil
        }
        guard !host.isEmpty, Int(port) != nil, (1...65535).contains(Int(port)!) else { return nil }
        return (host, port)
    }

    // dial resolves and connects with a 15s budget; a guest must never pin a
    // forward thread on a dead address.
    func dial(_ host: String, _ port: String) -> Int32? {
        var hints = addrinfo()
        hints.ai_socktype = SOCK_STREAM
        var res: UnsafeMutablePointer<addrinfo>?
        guard getaddrinfo(host, port, &hints, &res) == 0, let head = res else { return nil }
        defer { freeaddrinfo(head) }
        for ai in sequence(first: head, next: { $0.pointee.ai_next }) {
            let s = socket(ai.pointee.ai_family, ai.pointee.ai_socktype, ai.pointee.ai_protocol)
            if s < 0 { continue }
            let flags = fcntl(s, F_GETFL)
            _ = fcntl(s, F_SETFL, flags | O_NONBLOCK)
            let c = connect(s, ai.pointee.ai_addr, ai.pointee.ai_addrlen)
            if c == 0 || errno == EINPROGRESS {
                var pfd = pollfd(fd: s, events: Int16(POLLOUT), revents: 0)
                if poll(&pfd, 1, 15000) > 0 {
                    var soerr: Int32 = 0
                    var slen = socklen_t(MemoryLayout<Int32>.size)
                    getsockopt(s, SOL_SOCKET, SO_ERROR, &soerr, &slen)
                    if soerr == 0 {
                        _ = fcntl(s, F_SETFL, flags)
                        return s
                    }
                }
            }
            close(s)
        }
        return nil
    }

    // Same two-thread shape as the vsock bridge: one thread per direction
    // on nonblocking fds, so a stalled write can never starve the opposite
    // direction's reads (a big download answered by a full guest buffer
    // used to wedge the single pump inside write() and serialize both).
    func bridge(_ vfd: Int32) {
        guard let (host, port) = readTarget(vfd),
              let h = dial(host, port) else { close(vfd); return }
        _ = fcntl(vfd, F_SETFL, fcntl(vfd, F_GETFL) | O_NONBLOCK)
        _ = fcntl(h, F_SETFL, fcntl(h, F_GETFL) | O_NONBLOCK)
        let downDone = DispatchSemaphore(value: 0)
        let dieLock = NSLock()
        var dyingBox = false
        let isDying = { () -> Bool in
            dieLock.lock(); defer { dieLock.unlock() }
            return dyingBox
        }
        let setDying = { dieLock.lock(); dyingBox = true; dieLock.unlock() }
        // guest → host
        Thread.detachNewThread {
            var buf = [UInt8](repeating: 0, count: 1 << 15)
            while true {
                if isDying() { break }
                var pfd = pollfd(fd: vfd, events: Int16(POLLIN), revents: 0)
                if poll(&pfd, 1, 1000) < 0 { break }
                if pfd.revents & Int16(POLLERR | POLLNVAL) != 0 {
                    _ = shutdown(h, SHUT_RD)
                    break
                }
                if pfd.revents & Int16(POLLIN | POLLHUP) == 0 { continue }
                let n = read(vfd, &buf, buf.count)
                if n > 0 {
                    if isDying() || !writeAll(h, buf, n) {
                        _ = shutdown(h, SHUT_RD)
                        break
                    }
                } else if n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK) {
                    _ = shutdown(h, SHUT_WR)
                    break
                }
            }
            downDone.signal()
        }
        // host → guest
        var buf = [UInt8](repeating: 0, count: 1 << 15)
        while true {
            var pfd = pollfd(fd: h, events: Int16(POLLIN), revents: 0)
            if poll(&pfd, 1, -1) < 0 { break }
            if pfd.revents & Int16(POLLERR | POLLNVAL) != 0 { break }
            if pfd.revents & Int16(POLLIN | POLLHUP) == 0 { continue }
            let n = read(h, &buf, buf.count)
            if n > 0 {
                if !writeAll(vfd, buf, n) { break }
            } else if n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK) {
                _ = shutdown(vfd, SHUT_WR)
                break
            }
        }
        // Same join discipline as the vsock pump: the surviving direction
        // must not outlive the close or it could write into a reused fd.
        if downDone.wait(timeout: .now() + 2) == .timedOut {
            setDying()
            _ = shutdown(vfd, SHUT_RDWR)
            _ = downDone.wait(timeout: .now() + 2)
        }
        close(h); close(vfd)
    }
}
