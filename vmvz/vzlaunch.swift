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

        let sem = DispatchSemaphore(value: 0)
        var startErr: Error?
        DispatchQueue.global().async {
            machine.start { r in
                if case .failure(let e) = r { startErr = e }
                sem.signal()
            }
        }
        // run the main loop so VZ's completion/delegate callbacks can fire
        for _ in 0..<600 {
            if sem.wait(timeout: .now() + 0.1) == .success { break }
            RunLoop.current.run(mode: .default, before: .now + 0.05)
        }
        if let e = startErr { throw Err.vm("start: \(e.localizedDescription)") }
        FileHandle.standardError.write("vm running\n".data(using:.utf8)!)

        // vsock bridge: the guest listens on c.vsockPort; the host dials
        // per-operation connections on demand through socketDevice.
        if let vsockUnix = c.vsockUnix {
            try VsockBridge(unixPath: vsockUnix, port: c.vsockPort,
                            device: machine.socketDevices[0] as! VZVirtioSocketDevice).serve()
        }

        // Own the VM until a stop signal.
        signal(SIGTERM) { _ in exit(0) }
        signal(SIGINT) { _ in exit(0) }
        while true { RunLoop.current.run(mode: .default, before: .now + 1) }
    }

    final class Delegate: NSObject, VZVirtualMachineDelegate {}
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
        defer { close(fd) }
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
        device.connect(toPort: port) { result in
            guard case .success(let conn) = result else { close(unixFD); return }
            let vfd = conn.fileDescriptor
            DispatchQueue.global().async {
                var buf = [UInt8](repeating: 0, count: 1 << 15)
                var fds = [pollfd(), pollfd()]
                while true {
                    fds[0] = pollfd(fd: unixFD, events: Int16(POLLIN), revents: 0)
                    fds[1] = pollfd(fd: vfd, events: Int16(POLLIN), revents: 0)
                    if poll(&fds, 2, -1) <= 0 { break }
                    if fds[0].revents & Int16(POLLIN) != 0 {
                        let n = read(unixFD, &buf, buf.count)
                        if n <= 0 { break }
                        if write(vfd, buf, n) != n { break }
                    }
                    if fds[1].revents & Int16(POLLIN) != 0 {
                        let n = read(vfd, &buf, buf.count)
                        if n <= 0 { break }
                        if write(unixFD, buf, n) != n { break }
                    }
                    if fds[0].revents|fds[1].revents & Int16(POLLHUP|POLLERR) != 0 { break }
                }
                close(unixFD)
            }
        }
    }

}
