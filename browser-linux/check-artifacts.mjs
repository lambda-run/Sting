#!/usr/bin/env bun
import path from 'node:path';
import {nativeAddonFilename, validateAuthPackage} from './prebuilt.mjs';
const directory = path.join(import.meta.dir, 'public');
const manifest = await Bun.file(path.join(directory, 'artifacts.json')).json();
const required = ['out.js', 'qemu-system-x86_64.wasm', 'qemu-system-x86_64.data', 'kernel.bzImage', 'kernel.config', 'blank-disk.img', 'c2w-net-proxy.wasm.gzip', 'hot/sting-go', 'hot/sting-c', 'hot/sting-auth', 'hot/'+nativeAddonFilename, 'hot/sting-auth.provenance.json', 'hot/entry', 'dist/stack.js', 'dist/stack-worker.js'];
required.push('runtime-poll.js', 'runtime-poll-probe.c', 'poll-probe.js', 'poll-probe.wasm', 'poll-proof.html', 'boot-spec.json', 'boot-initconfig.json');
required.push('hot/callback-forwarder', 'hot/sting-callback.service', 'hot/memory.c', 'hot/strings.c', 'hot/code-cache.c');
required.push('guest-packages.tsv', 'licenses/guest-debian-docs.tar.gz');
required.push('qemu-jspi.patch', 'libffi-runtime.patch', 'glib-wasm-abi.patch', 'wasmfs-sdk.patch', 'runtime-execution.js', 'runtime-wasmfs.cpp', 'runtime-wasmfs.js', 'execution-proof.html', 'execution-probe.js', 'execution-probe.wasm', 'coroutine-probe.js', 'test-coroutine.wasm', 'hot/smp.c');
for (const name of required) if (!manifest.artifacts[name]) throw Error('Missing required artifact: ' + name);
if (!manifest.artifacts['qemu-runtime.patch'] || manifest.artifacts['qemu-runtime.patch'].sha256 !== manifest.runtime.qemuRuntimePatchSha256) throw Error('Pinned QEMU execution patch is missing or mismatched');
if (manifest.artifacts['runtime-poll.js']?.sha256 !== manifest.runtime.runtimePollLibrarySha256 || manifest.artifacts['runtime-poll-probe.c']?.sha256 !== manifest.runtime.runtimePollProbeSha256) throw Error('Runtime poll implementation/consumer pins mismatch');
for (const [name, key] of [['qemu-jspi.patch','qemuJspiPatchSha256'],['libffi-runtime.patch','libffiRuntimePatchSha256'],['glib-wasm-abi.patch','glibWasmAbiPatchSha256'],['wasmfs-sdk.patch','wasmFsSdkPatchSha256'],['runtime-execution.js','runtimeExecutionLibrarySha256'],['runtime-wasmfs.cpp','runtimeWasmFsNativeSha256'],['runtime-wasmfs.js','runtimeWasmFsLibrarySha256']]) {
  if (manifest.artifacts[name]?.sha256 !== manifest.runtime[key]) throw Error('Runtime backend source pin mismatch: ' + name);
}
if (manifest.artifacts['kernel.vmlinux'] || manifest.artifacts['kernel.System.map']) throw Error('Unstripped kernel diagnostics must remain outside the public runtime bundle');
for (const [name, expected] of Object.entries(manifest.artifacts)) {
  const file = Bun.file(path.join(directory, name));
  if (file.size !== expected.bytes) throw Error('Artifact length mismatch: ' + name);
  const hash = new Bun.CryptoHasher('sha256');
  for await (const chunk of file.stream()) hash.update(chunk);
  if (hash.digest('hex') !== expected.sha256) throw Error('Artifact SHA-256 mismatch: ' + name);
}
const config = await Bun.file(path.join(directory, 'kernel.config')).text();
for (const option of ['CONFIG_CGROUPS', 'CONFIG_MEMCG', 'CONFIG_SWAP', 'CONFIG_NAMESPACES', 'CONFIG_USER_NS', 'CONFIG_OVERLAY_FS', 'CONFIG_SECCOMP', 'CONFIG_SECCOMP_FILTER', 'CONFIG_SECURITY_LANDLOCK', 'CONFIG_IKCONFIG_PROC', 'CONFIG_RANDOMIZE_BASE', 'CONFIG_RANDOMIZE_MEMORY', 'CONFIG_X86_LOCAL_APIC', 'CONFIG_KERNEL_LZ4', 'CONFIG_CC_OPTIMIZE_FOR_PERFORMANCE', 'CONFIG_BASE_FULL', 'CONFIG_AUTOFS_FS', 'CONFIG_CLOCKSOURCE_WATCHDOG', 'CONFIG_RTC_CLASS', 'CONFIG_RTC_HCTOSYS', 'CONFIG_RTC_DRV_CMOS', 'CONFIG_ACPI', 'CONFIG_X86_PM_TIMER', 'CONFIG_HPET_TIMER', 'CONFIG_HW_RANDOM_VIRTIO']) {
  if (!config.split('\n').includes(option + '=y')) throw Error('Required kernel option disabled: ' + option);
}
if (['CONFIG_SLUB_DEBUG=y', 'CONFIG_DEBUG_PREEMPT=y', 'CONFIG_KERNEL_GZIP=y'].some(option => config.split('\n').includes(option))) throw Error('Obsolete allocator/preemption-debug or GZIP boot policy is enabled');
const spec = await Bun.file(path.join(directory, 'boot-spec.json')).json();
const cgroupNamespace = spec.linux.namespaces.find(namespace => namespace.type === 'cgroup');
const cgroupMount = spec.mounts.find(mount => mount.destination === '/sys/fs/cgroup');
if (spec.linux.cgroupsPath === '/' || spec.linux.cgroupsPath !== manifest.runtime.guestContainerCgroup || !cgroupNamespace || cgroupNamespace.path || cgroupMount?.type !== 'cgroup' || !cgroupMount.options.includes('rw')) throw Error('Guest must own a writable dedicated cgroup namespace, not the populated bootstrap root');
if (!spec.process.capabilities.effective.includes('CAP_SYS_ADMIN')) throw Error('Guest swap/mount operations lack the real VM-local capability');
const deviceRules = spec.linux.resources?.devices;
if (deviceRules?.length !== 1 || !deviceRules[0].allow || deviceRules[0].type || deviceRules[0].major != null || deviceRules[0].minor != null || !['r', 'w', 'm'].every(access => deviceRules[0].access.includes(access))) throw Error('VM-local autofs and sandbox devices are denied by the OCI device policy');
const argumentsFile = await Bun.file(path.join(directory, 'arg-module.js')).text();
const policy = manifest.runtime.tcg;
for (const expected of ['tcg,tb-size='+policy.tbMiB+',thread='+policy.thread, '"-machine", '+JSON.stringify(manifest.runtime.guestMachine), '"-rtc", '+JSON.stringify('base='+manifest.runtime.guestRTC.base+',clock='+manifest.runtime.guestRTC.clock), '"-m", "'+manifest.runtime.guestMemoryMiB+'M"', '"-smp", "'+manifest.runtime.guestCpuCount+',maxcpus='+manifest.runtime.guestCpuCount+',sockets=1,cores='+manifest.runtime.guestCpuCount+',threads=1"', '"-cpu", "'+manifest.runtime.guestCPU+'"']) {
  if (!argumentsFile.includes(expected)) throw Error('Generated guest execution argument mismatch: '+expected);
}
if (!argumentsFile.includes('"local,path=/runtime-bindings,mount_tag=wasi1,security_model=passthrough,id=wasi1"')) throw Error('Fresh runtime metadata/entropy must use its own writable binding directory, not the immutable pack');
if (policy.clock !== 'realtime' || manifest.runtime.guestRTC.base !== 'utc' || manifest.runtime.guestRTC.clock !== 'host' || argumentsFile.includes('"-icount"')) throw Error('Interactive Linux must use the real host-backed clock, not synthetic instruction-count time');
if (!Number.isInteger(manifest.runtime.guestCpuCount) || manifest.runtime.guestCpuCount < 1 || manifest.runtime.guestCpuCount > 4 || (manifest.runtime.guestCpuCount > 1 && policy.thread !== 'multi')) throw Error('Guest SMP must use bounded real multithreaded TCG');
if (!['asyncify', 'jspi'].includes(manifest.runtime.asyncExecution) || manifest.runtime.filesystemBackend !== 'wasmfs' || manifest.runtime.nativeLongjmp !== (manifest.runtime.asyncExecution === 'jspi')) throw Error('Incomplete coroutine/filesystem execution contract');
const prebootEnabled = manifest.runtime.prebootMigration?.enabled === true;
if (prebootEnabled !== argumentsFile.includes('"file:/pack/vm.state"')) throw Error('Checkpoint policy and actual incoming migration arguments disagree');
if (prebootEnabled) {
  const preboot = await Bun.file(path.join(directory, 'preboot.json')).json();
  if (!manifest.artifacts['preboot.json'] || preboot.schema !== 1 || preboot.kind !== 'immutable-native-preboot-not-user-persistence'
      || preboot.gate !== 'STING_PREBOOT_CHECKPOINT_V1' || preboot.migrationStatus !== 'completed'
      || preboot.sourceRunstate !== 'running' || preboot.sourceGateReleased !== false
      || preboot.capturedRuntimeBindings !== false || preboot.capturedMutableDisk !== false
      || preboot.nativePersistenceSource !== 'verified-all-zero-unformatted'
      || preboot.persistenceDeviceBytes !== manifest.runtime.persistentDiskMiB * 1024 * 1024
      || preboot.qemuCommit !== manifest.runtime.qemuWasm.commit || preboot.converterCommit !== manifest.runtime.container2wasm.commit
      || preboot.hashes?.kernel !== manifest.artifacts['kernel.bzImage'].sha256) throw Error('Native checkpoint is not independently rebound, immutable and auto-resumable');
}
const entropy = manifest.runtime.guestEntropy;
if (manifest.runtime.guestMachine !== 'pc,hpet=on' || argumentsFile.includes('acpi=off') || argumentsFile.includes('"-seed"') || entropy?.device !== 'virtio-rng-pci' || entropy.backend !== 'rng-builtin' || entropy.source !== 'platform-crypto') throw Error('Guest must discover the real reference timers and receive nondeterministic cryptographic entropy');
for (const expected of [entropy.backend+',id=sting-rng', entropy.device+',rng=sting-rng']) {
  if (!argumentsFile.includes(JSON.stringify(expected))) throw Error('Real guest entropy device is missing: '+expected);
}
const artifactPolicy = manifest.runtime.immutableArtifactShare;
if (!artifactPolicy || artifactPolicy.readOnly !== true || artifactPolicy.cache !== 'readahead' || artifactPolicy.msize !== 512000) throw Error('Immutable artifact cache policy is not the isolated read-only readahead profile');
const artifactExport = 'local,path=/hot,mount_tag='+artifactPolicy.tag+',security_model=passthrough,id='+artifactPolicy.tag+',readonly=on';
if (!argumentsFile.includes(JSON.stringify(artifactExport))) throw Error('Immutable artifact share is missing its dedicated read-only export');
if (/\b(nokaslr|noapictimer|nolapic|no_timer_check|tsc=reliable|slub_debug=)/.test(argumentsFile)) throw Error('Guest boot policy bypasses isolation/timer verification or retains allocator debug');
const helper = await Bun.file(path.join(directory, 'hot/sting-auth.provenance.json')).json();
validateAuthPackage(helper, manifest.artifacts['hot/sting-auth'].sha256,
  manifest.artifacts['hot/'+nativeAddonFilename].sha256, manifest.artifacts['hot/'+nativeAddonFilename].bytes);
console.log(JSON.stringify({artifacts: Object.keys(manifest.artifacts).length, kernel: manifest.artifacts['kernel.bzImage'], config: manifest.artifacts['kernel.config'], nativeISA: manifest.nativeISA, helperCommit: helper.commit, configuredExecutionPolicy: {tcg: policy, jitPromotionEntries: manifest.runtime.wasmJitPromotionEntries, kernelCompression: manifest.runtime.kernelCompression, qemuPatch: manifest.runtime.qemuRuntimePatchSha256, immutableArtifactShare: artifactPolicy}}, null, 2));
