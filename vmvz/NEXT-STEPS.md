# VZ guest bring-up state (2026-11-06)

## Committed
- 2b4c144 vzlaunch bridge pump: EAGAIN-read tolerance on nonblocking
  conn.fileDescriptor + per-side EOF -> shutdown() half-close + bounded
  drain + nonblocking unixFD. Production fix for the settle hang
  (client Drained tail frames were dropped when pump died on EAGAIN).

## Blocker
- VZLinuxBootLoader is wedged system-wide: "Internal Virtualization
  error" for ANY kernel/config since ~02:52 (worked at 02:33). Not
  memory/TCC/file-path/signing. Lima vz (EFI) still works. Almost
  certainly needs a macOS reboot to clear leaked VZ state after ~60
  force-killed guests.

## EFI fallback status (works but guest never reaches userspace)
- VZEFIBootLoader + vmvz/image/esp.dmg: vm runs, but guest spins ~200%
  CPU, serial stays EMPTY, vsock :1024 -> ECONNRESET.
- virtio_console is BUILTIN in the Alpine 6.18.22-0-virt kernel (verified
  in modules.builtin on Lima sting-dev, same kernel) -> empty serial =
  kernel never reaches console init = kernel not booting (stuck in
  GRUB/stub or pre-console panic).
- Tried: stock GRUB cfg, GRUB + real arm64-efi .mod files at
  /boot/grub/arm64-efi/ (from sting-dev), direct vmlinuz-virt as
  BOOTAA64.EFI with a Python-injected .cmdline PE section
  (/tmp/BOOTAA64.EFI, patch script in shell history). All spin.
- vzclient ONCE got "invalid or unsupported session hello" (implies
  TLS+vsock connected once) -- inconclusive.
- ESP now: original GRUB at EFI/BOOT/BOOTAA64.EFI, ~33 modules in
  /boot/grub/arm64-efi/, grub.cfg (no serial lines), initramfs =
  broker-initramfs.cpio.gz.

## Pending cleanup
- Go diagnostics still in source: internal/vmwire/data2.go, windows.go,
  receive2.go, request2.go, buffered2.go, internal/vmbroker/broker.go.
  Remove all fmt.Fprintf(os.Stderr,...) prints.
- settleTimeout=4s at internal/vmbroker/broker.go:649 -- restore prod
  value (was 30s).
- Rebuild + repack esp initramfs with diagnostics-free daemon before
  finalizing (built binary: GOOS=linux GOARCH=arm64 vmbroker).

## Next steps
1. If reboot possible: VZLinuxBootLoader path is proven -- relaunch
   vzlaunch (non-EFI) and run sbtest end-to-end to verify settle fix.
2. Else: crack EFI boot -- likely needs a proper GRUB core image
   (grub-mkimage with embedded config+modules) or fix .cmdline stub.
   Lima's vz driver boots Alpine fine on this machine.
3. Then: RootChanges, Apply, baseline persistence, C parity, tests.
