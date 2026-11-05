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
    static func main() {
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
        var efi = false
        var nvram: URL?
        var cmdline: String =
            "console=ttyS0 panic=1 oops=panic printk.devkmsg=on quiet"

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
        // NO VZNetworkDevice — the guest has no network by construction.
        vm.entropyDevices = [VZVirtioEntropyDeviceConfiguration()]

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
        if let vsockUnix = c.vsockUnix {
            try VsockBridge(unixPath: vsockUnix, port: c.vsockPort,
                            device: machine.socketDevices[0] as! VZVirtioSocketDevice).serve()
        }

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
        guard listen(fd, 8) == 0 else { throw VZLaunch.Err.vm("listen: \(errno)") }

        DispatchQueue.global().async { [self] in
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
                    DispatchQueue.global().async {
                        defer { _ = conn }
                        // vsock and unix writes can both return short — a
                        // partial write must resume, never drop the pipe.
                        func writeAll(_ fd: Int32, _ bytes: [UInt8], _ n: Int) -> Bool {
                            var off = 0
                            while off < n {
                                let w = bytes.withUnsafeBufferPointer { bp in
                                    write(fd, bp.baseAddress! + off, n - off)
                                }
                                if w <= 0 { return false }
                                off += w
                            }
                            return true
                        }
                        var buf = [UInt8](repeating: 0, count: 1 << 15)
                        var fds = [pollfd(), pollfd()]
                        var reason = "loop"
                        var up = 0, down = 0
                        while true {
                            fds[0] = pollfd(fd: unixFD, events: Int16(POLLIN), revents: 0)
                            fds[1] = pollfd(fd: vfd, events: Int16(POLLIN), revents: 0)
                            if poll(&fds, 2, -1) <= 0 { reason = "poll \(errno)"; break }
                            if fds[0].revents & Int16(POLLIN) != 0 {
                                let n = read(unixFD, &buf, buf.count)
                                if n <= 0 { reason = "unix read \(n) e=\(errno)"; break }
                                if !writeAll(vfd, buf, n) { reason = "vsock write e=\(errno)"; break }
                                up += n
                            }
                            if fds[1].revents & Int16(POLLIN) != 0 {
                                let n = read(vfd, &buf, buf.count)
                                if n <= 0 { reason = "vsock read \(n) e=\(errno)"; break }
                                if !writeAll(unixFD, buf, n) { reason = "unix write e=\(errno)"; break }
                                down += n
                            }
                            if (fds[0].revents | fds[1].revents) & Int16(POLLHUP | POLLERR) != 0 {
                                reason = "hup u=\(fds[0].revents) v=\(fds[1].revents)"
                                break
                            }
                        }
                        FileHandle.standardError.write("vsock pump end: \(reason) up=\(up) down=\(down)\n".data(using: .utf8)!)
                        close(unixFD)
                    }
                }
            }
        }
    }

}
