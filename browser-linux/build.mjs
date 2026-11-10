#!/usr/bin/env bun
import { cp, mkdir, readdir, rm } from 'node:fs/promises';
import path from 'node:path';
import {prepareRuntimeBackends} from './runtime-build.mjs';
import {applyPrebootMigration} from './migration/prepare.mjs';
const root = import.meta.dir;
const project = path.dirname(root);
const deps = path.join(root, '.deps');
const out = path.join(root, 'public');
const lock = await Bun.file(path.join(root, 'runtime.lock.json')).json();
if (!['emmalloc', 'dlmalloc', 'mimalloc'].includes(lock.emulatorAllocator)) throw Error('Unsupported pinned emulator allocator');
if (typeof lock.emulatorLto !== 'boolean') throw Error('Pinned emulator LTO selection must be boolean');
if (!Number.isInteger(lock.guestCpuCount) || lock.guestCpuCount < 1 || lock.guestCpuCount > 4) throw Error('Guest CPU count must remain bounded between one and four');
if (!Number.isInteger(lock.wasmPthreadPoolSize) || lock.wasmPthreadPoolSize < 0 || lock.wasmPthreadPoolSize > 12) throw Error('Invalid bounded WebAssembly thread pool');
async function run(args, cwd = root, options = {}) {
  const proc = Bun.spawn(args, {cwd, stdout:'inherit', stderr:'inherit', ...options});
  if (await proc.exited !== 0) throw new Error(`Command failed: ${args.join(' ')}`);
}
async function replace(file, from, to, count = 1) {
  const text = await Bun.file(file).text();
  const matches = text.split(from).length - 1;
  if (matches !== count) throw new Error(`Pinned source drift in ${file}: expected ${count}, found ${matches}`);
  await Bun.write(file, text.split(from).join(to));
}
await mkdir(deps, {recursive:true});
await mkdir(out, {recursive:true});
const upstream = path.join(deps, 'container2wasm');
if (!(await Bun.file(path.join(upstream, '.git/HEAD')).exists())) {
  await run(['git','clone',lock.container2wasm.repository,upstream]);
}
// Work only in a generated copy: never reset or modify anyone's checkout.
const source = path.join(deps, 'converter-source');
await run(['git','-C',upstream,'archive','--format=tar','--output='+path.join(deps,'converter.tar'),lock.container2wasm.commit]);
await rm(source,{recursive:true,force:true});
await mkdir(source,{recursive:true});
await run(['tar','xf',path.join(deps,'converter.tar'),'-C',source]);
const relaySource = path.join(source,'cmd/c2w-net/main.go');
await replace(relaySource,'"context"','"context"\n\t"crypto/subtle"');
await replace(relaySource,'http.Handle("/", websocket.Handler(func(ws *websocket.Conn) {','token := os.Getenv("STING_C2W_RELAY_TOKEN")\n\t\tif token == "" { log.Fatal("private relay capability missing") }\n\t\thttp.Handle("/", websocket.Server{Handshake: func(_ *websocket.Config, request *http.Request) error {\n\t\t\tif request.Header.Get("Origin") != "" || subtle.ConstantTimeCompare([]byte(request.Header.Get("Authorization")), []byte("Bearer "+token)) != 1 { return fmt.Errorf("private relay authorization rejected") }; return nil\n\t\t}, Handler: func(ws *websocket.Conn) {');
await replace(relaySource,'\t\t}))\n\t\tif *enableTLS','\t\t}})\n\t\tif *enableTLS');
// Origin is deliberately absent on the authenticated private hop. gvisor
// needs real net.Conn addresses; x/net's WebSocket address is Origin-based.
await replace(relaySource, 'func main() {', 'type websocketNetConn struct {\n\t*websocket.Conn\n\tlocal net.Addr\n\tremote net.Addr\n}\nfunc (c *websocketNetConn) LocalAddr() net.Addr { return c.local }\nfunc (c *websocketNetConn) RemoteAddr() net.Addr { return c.remote }\n\nfunc main() {');
await replace(relaySource, 'if err := vn.AcceptQemu(context.TODO(), ws); err != nil {', 'request := ws.Request()\n\t\t\tlocalAddr, ok := request.Context().Value(http.LocalAddrContextKey).(net.Addr)\n\t\t\tif !ok { fmt.Fprintln(os.Stderr, "relay local TCP address unavailable"); return }\n\t\t\tremoteAddr, err := net.ResolveTCPAddr("tcp", request.RemoteAddr)\n\t\t\tif err != nil { fmt.Fprintf(os.Stderr, "relay remote TCP address: %v\\n", err); return }\n\t\t\tconn := &websocketNetConn{Conn:ws, local:localAddr, remote:remoteAddr}\n\t\t\tif err := vn.AcceptQemu(request.Context(), conn); err != nil {');
if (process.argv.includes('--relay-only')) {
  await run(['make','c2w-net','VERSION='+lock.container2wasm.commit,'REVISION='+lock.container2wasm.commit,'PREFIX='+path.join(deps,'bin')],source);
  console.log('Host relay artifact ready: '+path.join(deps,'bin/c2w-net')+' ; VM/kernel/public assets unchanged.');
  process.exit(0);
}
const initSource = path.join(source,'cmd/init/main.go');
await replace(initSource, '\t\tfmt.Printf("==========") // special string not printed\n\t\tfor {', '\t\tfmt.Printf("==========") // special string not printed\n\t\tlastShareFailure := ""\n\t\treportShareFailure := func(stage string, err error) {\n\t\t\tmessage := stage + ": " + err.Error()\n\t\t\tif message != lastShareFailure {\n\t\t\t\tfmt.Fprintf(os.Stderr, "\\nSTING_BOOT_SHARE_ERROR tag=%q destination=%q stage=%s error=%v\\n", packFSTag, packFSDst, stage, err)\n\t\t\t\tlastShareFailure = message\n\t\t\t}\n\t\t}\n\t\tfirstMount := true\n\t\tfor {');
await replace(initSource, '\t\t\ttime.Sleep(time.Second) // expect a snapshot is taken', '\t\t\ttime.Sleep(time.Second) // expect a snapshot is taken\n\t\t\tif firstMount {\n\t\t\t\tfmt.Fprintf(os.Stderr, "\\nSTING_BOOT_SHARE_MOUNT tag=%q destination=%q\\n", packFSTag, packFSDst)\n\t\t\t\tfirstMount = false\n\t\t\t}');
await replace(initSource, '\t\t\t\t//return fmt.Errorf("failed mounting(pack) %q: %w", packFSTag, err)', '\t\t\t\treportShareFailure("mount", err)');
await replace(initSource, '\t\t\t} else if !errors.Is(err, os.ErrNotExist) {\n\t\t\t\treturn fmt.Errorf("failed to stat info file: %w", err)\n\t\t\t}', '\t\t\t} else {\n\t\t\t\treportShareFailure("info", err)\n\t\t\t\tif !errors.Is(err, os.ErrNotExist) {\n\t\t\t\t\treturn fmt.Errorf("failed to stat info file: %w", err)\n\t\t\t\t}\n\t\t\t}');
await replace(path.join(source,'Dockerfile'), 'git clone -b v6.1 --depth 1 https://github.com/torvalds/linux', `git clone -b ${lock.linux.tag} --depth 1 https://github.com/torvalds/linux && cd linux && test "$(git rev-parse HEAD)" = ${lock.linux.commit}`, 3);
const dockerfile = path.join(source,'Dockerfile');
await replace(dockerfile, '-sMALLOC=emmalloc', '-sMALLOC=' + lock.emulatorAllocator, 5);
await replace(dockerfile, 'RUN curl -Lks https://download.gnome.org/', 'RUN curl --fail --location --silent --show-error https://download.gnome.org/');
await replace(dockerfile, 'RUN emconfigure ./configure --prefix=/glib-emscripten/target/\n', 'RUN emconfigure ./configure --host=$CHOST --prefix=/glib-emscripten/target/ --enable-static --disable-shared\n');
await replace(dockerfile, 'RUN rm /glib-emscripten/target/lib/libpixman-1.so /glib-emscripten/target/lib/libpixman-1.so.0 /glib-emscripten/target/lib/libpixman-1.so.$PIXMAN_VERSION\n', '');
const qemuPatch = await Bun.file(path.join(root,'qemu-runtime.patch')).arrayBuffer();
if (new Bun.CryptoHasher('sha256').update(qemuPatch).digest('hex') !== lock.qemuRuntimePatchSha256) throw Error('Pinned QEMU runtime patch checksum mismatch');
await Bun.write(path.join(source,'config/qemu/sting-runtime.patch'),qemuPatch);
await replace(dockerfile,'FROM scratch AS qemu-repo\n','COPY --link --from=assets /config/qemu/sting-runtime.patch /tmp/sting-runtime.patch\nRUN cd /qemu && git apply --check /tmp/sting-runtime.patch && git apply /tmp/sting-runtime.patch\n\nFROM scratch AS qemu-repo\n');
const pollLibrary = await Bun.file(path.join(root,'runtime-poll.js')).arrayBuffer();
const pollProbe = await Bun.file(path.join(root,'runtime-probes/poll.c')).arrayBuffer();
if (new Bun.CryptoHasher('sha256').update(pollLibrary).digest('hex') !== lock.runtimePollLibrarySha256) throw Error('Pinned runtime poll library checksum mismatch');
if (new Bun.CryptoHasher('sha256').update(pollProbe).digest('hex') !== lock.runtimePollProbeSha256) throw Error('Pinned runtime poll probe checksum mismatch');
await Bun.write(path.join(source,'config/qemu/sting-runtime-poll.js'),pollLibrary);
await Bun.write(path.join(source,'config/qemu/sting-poll-probe.c'),pollProbe);
await replace(dockerfile,'FROM glib-emscripten-base AS qemu-emscripten-dev\n','FROM glib-emscripten-base AS qemu-emscripten-dev\nCOPY --link --from=assets /config/qemu/sting-runtime-poll.js /glib-emscripten/target/lib/libsting-runtime-poll.js\nCOPY --link --from=assets /config/qemu/sting-poll-probe.c /sting-poll-probe.c\n');
await replace(dockerfile,'$XTERM_PTY_CFLAGS " ; \\\n','$XTERM_PTY_CFLAGS -lsting-runtime-poll.js " ; \\\n',3);
await replace(dockerfile,'--extra-ldflags="-sEXPORTED_RUNTIME_METHODS=addFunction,removeFunction,TTY,FS" && \\\n','--extra-ldflags="-sEXPORTED_RUNTIME_METHODS=addFunction,removeFunction,TTY,FS" || { cat /qemu/build/meson-logs/meson-log.txt; exit 1; }; \\\n',3);
const pollProbeFlags = `-O3${lock.emulatorLto ? ' -flto' : ''} -g2 -Wno-error=unused-command-line-argument -Wno-error=unused-but-set-variable -matomics -mbulk-memory -msimd128 -DNDEBUG -DG_DISABLE_ASSERT -D_GNU_SOURCE -sASYNCIFY=1 -pthread -sPROXY_TO_PTHREAD=1 -sFORCE_FILESYSTEM -sALLOW_TABLE_GROWTH -DINSTANTIATE_NUM=${lock.wasmJitPromotionEntries} -sINITIAL_MEMORY=${lock.wasmMemoryMiB}MB -sMAXIMUM_MEMORY=${lock.wasmMemoryMiB}MB -sWASM_BIGINT -sMALLOC=${lock.emulatorAllocator} -sEXPORT_ES6=1 -sASYNCIFY_IMPORTS=ffi_call_js -sEXPORTED_RUNTIME_METHODS=addFunction,removeFunction,TTY,FS`;
const pollProbeCommand = 'emcc -m32 '+pollProbeFlags+' -L$TARGET/lib -lemscripten-pty.js -lsting-runtime-poll.js -sPTHREAD_POOL_SIZE=4 -sMODULARIZE=1 -sEXIT_RUNTIME=1 /sting-poll-probe.c -o /poll-proof/poll-probe.js';
await replace(dockerfile,'FROM qemu-emscripten-dev AS qemu-emscripten-dev-amd64\nARG LOAD_MODE\n','FROM qemu-emscripten-dev AS sting-poll-probe-build\nRUN mkdir -p /poll-proof && '+pollProbeCommand+'\nFROM sting-poll-probe-build AS qemu-emscripten-dev-amd64\nARG LOAD_MODE\n');
// Retain profiler names without DWARF's restriction on Binaryen optimizations.
await replace(dockerfile, 'FROM sting-poll-probe-build AS qemu-emscripten-dev-amd64\nARG LOAD_MODE\nRUN EXTRA_CFLAGS="-O3 -g ', 'FROM sting-poll-probe-build AS qemu-emscripten-dev-amd64\nARG LOAD_MODE\nRUN EXTRA_CFLAGS="-O3 -g2 ');
for (const name of ['kernel-layout.c','kernel-stopper-layout.c','kernel-layout-records.h']) {
  const filename = name.endsWith('.c') ? 'sting-'+name : name;
  await Bun.write(path.join(source,'config/qemu',filename),await Bun.file(path.join(root,'runtime-probes',name)).arrayBuffer());
}
const kernelLayoutCompiler = 'x86_64-linux-gnu-gcc -m64 -std=gnu11 -D__KERNEL__ -DKBUILD_MODNAME=\\\"sting_kernel_layout\\\" -include include/linux/kconfig.h -include include/linux/compiler_types.h -Iarch/x86/include -Iarch/x86/include/generated -Iinclude -Iarch/x86/include/uapi -Iarch/x86/include/generated/uapi -Iinclude/uapi -Iinclude/generated/uapi -O2 -fno-pie -mcmodel=kernel -fno-stack-protector';
const kernelLayoutCommand = kernelLayoutCompiler+' -c /sting-kernel-layout.c -o /out/kernel.layout.o && '+kernelLayoutCompiler+' -c /sting-kernel-stopper-layout.c -o /out/kernel.stopper-layout.o';
for (const [from,to] of [
  ['FROM ubuntu:22.04 AS','FROM '+lock.buildImages.ubuntu+' AS'],
  ['FROM golang:1.26-bookworm AS','FROM '+lock.buildImages.go+' AS'],
  ['FROM emscripten/emsdk:$EMSDK_VERSION_QEMU AS','FROM '+lock.buildImages.emscripten+' AS'],
  ['FROM gcc:14 AS','FROM '+lock.buildImages.gcc+' AS'],
]) {
  const count = (await Bun.file(dockerfile).text()).split(from).length - 1;
  await replace(dockerfile,from,to,count);
}
await replace(dockerfile,'ARG RUNC_VERSION=v1.3.0','ARG RUNC_VERSION='+lock.runc.commit);
await replace(dockerfile,'cd vmtouch && \\\n','cd vmtouch && git checkout '+lock.vmtouch.commit+' && \\\n',3);
await replace(dockerfile,'git clone -b v0.19.0 https://github.com/krallin/tini','git clone https://github.com/krallin/tini && cd tini && git checkout '+lock.tini.commit,3);
await replace(dockerfile,'FROM qemu-native-dev AS qemu-x86_64-pack','FROM '+lock.buildImages.ubuntu+' AS qemu-x86_64-pack\nCOPY --from=qemu-repo / /qemu\nRUN mkdir -p /qemu/build');
await replace(dockerfile,'RUN ../configure --static --target-list=x86_64-softmmu --cross-prefix= \\\n    --without-default-features --enable-system --with-coroutine=ucontext --enable-virtfs --enable-attr\nRUN make -j $(nproc) qemu-system-x86_64','');
await replace(dockerfile,'FROM scratch AS js-qemu-amd64-base','FROM scratch AS js-qemu-amd64-base\nCOPY --from=linux-amd64-dev-qemu /out/bzImage /kernel.bzImage\nCOPY --from=linux-amd64-dev-qemu /work-buildlinux/linux/.config /kernel.config\nCOPY --from=bundle-dev /out/oci/spec.json /boot-spec.json\nCOPY --from=bundle-dev /out/oci/initconfig.json /boot-initconfig.json\nCOPY --from=qemu-emscripten-dev-amd64 /poll-proof/ /');
await replace(path.join(source,'Dockerfile'), 'COPY --link --from=assets ./config/qemu/linux_x86_config ./.config\nRUN make ARCH=x86', 'COPY --link --from=assets ./config/qemu/linux_x86_config ./.config\nENV KBUILD_BUILD_USER=sting KBUILD_BUILD_HOST=browser SOURCE_DATE_EPOCH='+lock.buildEpoch+' KBUILD_BUILD_TIMESTAMP=\"2025-10-20 00:00:00 UTC\"\nRUN scripts/config --enable SWAP --enable BASE_FULL --enable MEMCG --enable NAMESPACES --enable USER_NS --enable OVERLAY_FS --enable SECCOMP --enable SECCOMP_FILTER --enable SECURITY --enable SECURITY_LANDLOCK --enable EXT4_FS_SECURITY --enable EXT4_FS_POSIX_ACL --enable TMPFS_POSIX_ACL --enable FHANDLE --enable AUTOFS_FS --enable IKCONFIG --enable IKCONFIG_PROC --set-str LSM \"landlock,lockdown,yama,integrity,apparmor,bpf\" && make ARCH=x86 olddefconfig\nRUN make ARCH=x86');
await replace(dockerfile,'FROM linux-amd64-dev-common AS linux-amd64-dev-qemu\nRUN apt-get install -y libelf-dev','FROM linux-amd64-dev-common AS linux-amd64-dev-qemu\nRUN apt-get install -y libelf-dev lz4');
await replace(dockerfile,'RUN scripts/config --enable SWAP','RUN scripts/config --disable KERNEL_GZIP --enable KERNEL_'+lock.kernelCompression.toUpperCase()+' --disable SLUB_DEBUG --disable DEBUG_PREEMPT --disable CC_OPTIMIZE_FOR_SIZE --enable CC_OPTIMIZE_FOR_PERFORMANCE --enable SWAP');
await replace(dockerfile,'--enable SWAP --enable BASE_FULL','--enable SWAP --enable ACPI --enable X86_PM_TIMER --enable HW_RANDOM_VIRTIO --enable BASE_FULL');
await replace(dockerfile,'mv /work-buildlinux/linux/arch/x86/boot/bzImage /out/bzImage && \\\n    make clean','cp /work-buildlinux/linux/vmlinux /out/vmlinux && \\\n    cp /work-buildlinux/linux/System.map /out/System.map && \\\n    mv /work-buildlinux/linux/arch/x86/boot/bzImage /out/bzImage && \\\n    make clean',2);
await replace(dockerfile,'FROM js-$TARGETARCH AS js','FROM linux-amd64-dev-qemu AS sting-kernel-layout-build\nCOPY --link --from=assets /config/qemu/sting-kernel-layout.c /config/qemu/sting-kernel-stopper-layout.c /config/qemu/kernel-layout-records.h /\nRUN '+kernelLayoutCommand+' && x86_64-linux-gnu-objcopy --dump-section .sting_layout=/out/kernel.layout.bin /out/kernel.layout.o && x86_64-linux-gnu-objcopy --dump-section .sting_layout=/out/kernel.stopper-layout.bin /out/kernel.stopper-layout.o\n\nFROM scratch AS sting-kernel-debug\nCOPY --from=linux-amd64-dev-qemu /out/bzImage /kernel.bzImage\nCOPY --from=linux-amd64-dev-qemu /out/vmlinux /kernel.vmlinux\nCOPY --from=linux-amd64-dev-qemu /out/System.map /kernel.System.map\nCOPY --from=linux-amd64-dev-qemu /work-buildlinux/linux/.config /kernel.config\nCOPY --from=sting-kernel-layout-build /out/kernel.layout.o /kernel.layout.o\nCOPY --from=sting-kernel-layout-build /out/kernel.layout.bin /kernel.layout.bin\nCOPY --from=sting-kernel-layout-build /out/kernel.stopper-layout.o /kernel.stopper-layout.o\nCOPY --from=sting-kernel-layout-build /out/kernel.stopper-layout.bin /kernel.stopper-layout.bin\n\nFROM js-$TARGETARCH AS js');
await replace(dockerfile,'FROM js-$TARGETARCH AS js','FROM scratch AS sting-poll-probe\nCOPY --from=sting-poll-probe-build /poll-proof/ /\n\nFROM js-$TARGETARCH AS js');
// Fixed maximum WebAssembly linear memory and a separately bounded guest RAM.
await replace(path.join(source,'Dockerfile'), '-sTOTAL_MEMORY=$((3000*1024*1024))', `-msimd128 -DINSTANTIATE_NUM=${lock.wasmJitPromotionEntries} -sINITIAL_MEMORY=${lock.wasmMemoryMiB}MB -sMAXIMUM_MEMORY=${lock.wasmMemoryMiB}MB`);
if (lock.emulatorLto) {
  await replace(dockerfile, 'ENV CFLAGS="-O2 -matomics', 'ENV CFLAGS="-O3 -flto -matomics');
  await replace(dockerfile, '-Wincompatible-function-pointer-types -O2 -matomics', '-Wincompatible-function-pointer-types -O3 -flto -matomics');
  await replace(dockerfile, 'ENV LDFLAGS="-L$TARGET/lib -O2"', 'ENV LDFLAGS="-L$TARGET/lib -O3 -flto"');
  await replace(dockerfile, 'RUN EXTRA_CFLAGS="-O3 ', 'RUN EXTRA_CFLAGS="-O3 -flto ', 3);
  await replace(dockerfile, '--extra-ldflags="-sEXPORTED_RUNTIME_METHODS=', '--extra-ldflags="-O3 -flto -sEXPORTED_RUNTIME_METHODS=', 3);
}
if (lock.wasmPthreadPoolSize) await replace(dockerfile, '-lsting-runtime-poll.js " ;', '-lsting-runtime-poll.js -sPTHREAD_POOL_SIZE=' + lock.wasmPthreadPoolSize + ' " ;', 3);
const spec = path.join(source,'cmd/create-spec/main.go');
const guestCapabilities = '[]string{'+lock.guestCapabilities.map(name=>JSON.stringify(name)).join(',')+'}';
await replace(spec, 'ctdoci.WithHostNamespace(specs.NetworkNamespace),', 'ctdoci.WithHostNamespace(specs.NetworkNamespace),\n\t\tctdoci.WithLinuxNamespace(specs.LinuxNamespace{Type:specs.CgroupNamespace}),\n\t\tctdoci.WithPrivileged,\n\t\tctdoci.WithAllDevicesAllowed,\n\t\tctdoci.WithCapabilities('+guestCapabilities+'),');
await replace(spec, '\ts.Linux.Seccomp = nil', '\ts.Linux.Seccomp = nil\n\ts.Linux.CgroupsPath = '+JSON.stringify(lock.guestContainerCgroup)+'\n\ts.Mounts = append(s.Mounts, specs.Mount{Type:"cgroup", Source:"cgroup", Destination:"/sys/fs/cgroup", Options:[]string{"rw", "nosuid", "nodev", "noexec", "relatime"}})\n\ts.Mounts = append(s.Mounts, specs.Mount{Type:"bind", Source:"/mnt/persist", Destination:"/vmstate", Options:[]string{"rbind", "rw"}})');
await replace(spec, '"/run/rootfs-upper"', '"/mnt/persist/rootfs-upper"', 2);
await replace(spec, '"/run/rootfs-work"', '"/mnt/persist/rootfs-work"', 2);
// / is the read-only bootstrap disk; /mnt is already mounted as writable tmpfs.
await replace(spec, '\trootfsMount := inittype.MountInfo{', '\tbootConfig.CmdPreRun = append(bootConfig.CmdPreRun, []string{"/bin/sh", "-ec", "echo +memory +pids > /sys/fs/cgroup/cgroup.subtree_control"})\n\tbootConfig.Mounts = append(bootConfig.Mounts, inittype.MountInfo{FSType:"ext4", Src:"/dev/vdb", Dst:"/mnt/persist", Dir:[]inittype.DirInfo{{Path:"/mnt/persist", Mode:0755}}})\n\trootfsMount := inittype.MountInfo{');
await replace(spec, '\t\tbootConfig.Mounts = append(bootConfig.Mounts, rootfsMount) // mount embedded rootfs as soon as possible', '\t\tbootConfig.PostMounts = append(bootConfig.PostMounts, rootfsMount) // persisted ext4 must mount before overlay upper');
const args = path.join(source,'config/qemu/args-x86_64.json.template');
await replace(args, '"-kernel", "/pack/bzImage",', '"-drive", "if=virtio,format=raw,file=/disk.img,cache=writeback",\n    "-kernel", "/pack/bzImage",');
await replace(args, '"-kernel", "/pack/bzImage",', '"-object", '+JSON.stringify(lock.guestEntropy.backend+',id=sting-rng')+',\n    "-device", '+JSON.stringify(lock.guestEntropy.device+',rng=sting-rng')+',\n    "-kernel", "/pack/bzImage",');
await replace(args, '"-nographic", "-m",', '"-nographic", "-machine", '+JSON.stringify(lock.guestMachine)+', "-cpu", '+JSON.stringify(lock.guestCPU)+', "-m",');
await replace(args, ' slub_debug=F', '');
await replace(args, ' acpi=off', '');
await replace(args, '"tcg,tb-size=500,thread=multi"', JSON.stringify('tcg,tb-size='+lock.tcg.tbMiB+',thread='+lock.tcg.thread));
await replace(args, '"${CORE_NUMS},sockets=${CORE_NUMS}"', '"${CORE_NUMS},maxcpus=${CORE_NUMS},sockets=1,cores=${CORE_NUMS},threads=1"');
await replace(args, '"-L", "/pack/",', '"-rtc", '+JSON.stringify('base='+lock.guestRTC.base+',clock='+lock.guestRTC.clock)+',\n    "-L", "/pack/",');
// Give immutable artifacts their own read-only superblock; never cache the
// mixed wasi0 export or the separately published wasi1 info handshake.
const artifactShare = lock.immutableArtifactShare;
const artifactMount = '/mnt/' + artifactShare.tag;
const artifactOptions = 'trans=virtio,version=9p2000.L,msize=' + artifactShare.msize + ',cache=' + artifactShare.cache;
const qemuRootMount = '\t\t// WASI-related filesystems\n\t\tfor _, tag := range []string{rootFSTag} {';
await replace(initSource, qemuRootMount,
  '\t\thotFSDst := ' + JSON.stringify(artifactMount) + '\n'
  + '\t\tif err := os.Mkdir(hotFSDst, 0755); err != nil { return err }\n'
  + '\t\tif err := syscall.Mount(' + JSON.stringify(artifactShare.tag) + ', hotFSDst, "9p", syscall.MS_RDONLY, ' + JSON.stringify(artifactOptions) + '); err != nil { return fmt.Errorf("mount immutable artifacts: %w", err) }\n\n'
  + qemuRootMount);
await replace(initSource, '\t\t\topts := []string{"bind"}\n\t\t\tif inst == "mr" {',
  '\t\t\topts := []string{"bind"}\n'
  + '\t\t\tmountSource := filepath.Join("/mnt/wasi0", o)\n'
  + '\t\t\tif os.Getenv("QEMU_MODE") == "1" && inst == "mr" && o == "hot" { mountSource = ' + JSON.stringify(artifactMount) + ' }\n'
  + '\t\t\tif inst == "mr" {');
await replace(initSource, '\t\t\t\tSource:      filepath.Join("/mnt/wasi0", o),', '\t\t\t\tSource:      mountSource,');
await replace(initSource, '\t\t\tlog.Printf("Prepared mount wasi0 => %q", o)', '\t\t\tlog.Printf("Prepared mount %q => %q", mountSource, o)');
await replace(args, '"-virtfs", "local,path=${WASI1_PATH},mount_tag=wasi1,security_model=passthrough,id=wasi1",',
  '"-virtfs", "local,path=${WASI1_PATH},mount_tag=wasi1,security_model=passthrough,id=wasi1",\n'
  + '    "-virtfs", "local,path=${WASI_HOT_PATH},mount_tag=' + artifactShare.tag + ',security_model=passthrough,id=' + artifactShare.tag + ',readonly=on",');
const x86ShareConfig = [
  'COPY --link --from=assets /config/qemu/args-x86_64.json.template /args.json.template',
  'RUN MIGRATION_FLAGS= ; \\',
  '    if test "${QEMU_MIGRATION}" = "true"  ; then \\',
  "      MIGRATION_FLAGS='\"-incoming\", \"file:/pack/vm.state\",' ; \\",
  '    fi && \\',
  '    cat /args.json.template | LOGLEVEL=$LINUX_LOGLEVEL MEMORY_SIZE=$VM_MEMORY_SIZE_MB CORE_NUMS=$VM_CORE_NUMS MIGRATION="" WASI0_PATH=/tmp/wasi0 WASI1_PATH=/tmp/wasi1 envsubst > /out/args-before-cp.json && \\',
  '    cat /args.json.template | LOGLEVEL=$LINUX_LOGLEVEL MEMORY_SIZE=$VM_MEMORY_SIZE_MB CORE_NUMS=$VM_CORE_NUMS MIGRATION=$MIGRATION_FLAGS WASI0_PATH=/ WASI1_PATH=/pack envsubst > /out/args.json',
].join('\n');
await replace(dockerfile, x86ShareConfig, x86ShareConfig
  .replace('WASI1_PATH=/tmp/wasi1 envsubst', 'WASI1_PATH=/tmp/wasi1 WASI_HOT_PATH=/tmp/wasi0/hot envsubst')
  .replace('WASI1_PATH=/pack envsubst', 'WASI1_PATH=/runtime-bindings WASI_HOT_PATH=/hot envsubst'));
await replace(dockerfile, 'COPY --link --from=qemu-config-dev-amd64 /out/args-before-cp.json /\nRUN mkdir -p /tmp/wasi0 /tmp/wasi1\n',
  'COPY --link --from=qemu-config-dev-amd64 /out/args-before-cp.json /\nRUN mkdir -p /tmp/wasi0/hot /tmp/wasi1\n');
// Bound compiler parallelism even on hosts advertising hundreds of cores.
await replace(path.join(source,'Dockerfile'), '$(nproc)', '4', (await Bun.file(path.join(source,'Dockerfile')).text()).split('$(nproc)').length - 1);
const runtimeBackend = await prepareRuntimeBackends({root, source, replace, lock, advise: process.argv.includes('--asyncify-advise')});
await applyPrebootMigration({source, replace, lock});
if (process.argv.includes('--kernel-layout-only')) {
  const {exportKernelDebug} = await import('./kernel-debug.mjs');
  const directory = await exportKernelDebug({source,dockerfile,context:source,compilerCommand:kernelLayoutCommand});
  console.log('Compile-only matched kernel task layout ready: '+path.join(directory,'kernel-layout.json')+' ; VM artifacts/flags unchanged.');
  process.exit(0);
}
if (process.argv.includes('--poll-probe-only')) {
  await run(['docker','buildx','build','--platform=linux/amd64','--target','sting-poll-probe','--build-context','assets='+source,'--file',dockerfile,'--output','type=local,dest='+out,source]);
  await cp(path.join(root,'runtime-probes/poll.html'),path.join(out,'poll-proof.html'));
  for (const name of ['poll-probe.js','poll-probe.wasm','poll-probe.worker.js']) await rm(path.join(out,name+'.gzip'),{force:true});
  await Bun.write(path.join(out,'poll-probe-build.json'),JSON.stringify({sdk:lock.buildImages.emscripten,compilerCommand:runtimeBackend.pollCommand,executionCommand:runtimeBackend.executionCommand,execution:lock.asyncExecution,filesystem:lock.filesystemBackend,pollLibrarySha256:lock.runtimePollLibrarySha256,consumerSha256:lock.runtimePollProbeSha256,scope:'real-host-poll-consumer-not-Linux-VM-acceptance'},null,2)+'\n');
  console.log('Real poll consumer artifact ready: http://127.0.0.1:8788/poll-proof.html ; production VM assets/manifest unchanged.');
  process.exit(0);
}
if (process.argv.includes('--execution-probes-only')) {
  await run(['docker','buildx','build','--platform=linux/amd64','--target','sting-execution-probes','--build-context','assets='+source,'--file',dockerfile,'--output','type=local,dest='+out,source]);
  await cp(path.join(root,'runtime-probes/execution.html'),path.join(out,'execution-proof.html'));
  await cp(path.join(root,'runtime-probes/poll.html'),path.join(out,'poll-proof.html'));
  for (const name of ['poll-probe.js','poll-probe.wasm','poll-probe.worker.js','execution-probe.js','execution-probe.wasm','execution-probe.worker.js','coroutine-probe.js','test-coroutine.wasm','test-coroutine.worker.js']) await rm(path.join(out,name+'.gzip'),{force:true});
  await Bun.write(path.join(out,'execution-probe-build.json'),JSON.stringify({sdk:lock.buildImages.emscripten,execution:lock.asyncExecution,nativeLongjmp:lock.nativeLongjmp,compilerCommand:runtimeBackend.executionCommand,pollCommand:runtimeBackend.pollCommand},null,2)+'\n');
  console.log('Real coroutine/FFI/poll consumers ready; production VM artifacts unchanged.');
  process.exit(0);
}
const prebuiltIndex = process.argv.indexOf('--prebuilt');
const prebuiltManifest = prebuiltIndex === -1 ? null : process.argv[prebuiltIndex + 1];
if (prebuiltIndex !== -1 && (!prebuiltManifest || prebuiltManifest.startsWith('--'))) throw Error('--prebuilt requires a pinned input manifest');
const rebuildRuntime = process.argv.includes('--rebuild-runtime');
if (rebuildRuntime && (!prebuiltManifest || process.argv.includes('--refresh-native'))) throw Error('--rebuild-runtime requires immutable --prebuilt inputs and cannot rebuild native sources');
if (prebuiltManifest && !rebuildRuntime || process.argv.includes('--refresh-native')) {
  const previousFile = Bun.file(path.join(out, 'artifacts.json'));
  if (!await previousFile.exists()) throw Error('Native-only refresh requires an existing split-package runtime; build the complete runtime first.');
  const previous = await previousFile.json();
  const previousCore = {...previous.runtime}, expectedCore = {...lock};
  delete previousCore.authEngine;
  delete expectedCore.authEngine;
  if (!previous.artifacts?.['qemu-base.data'] || !previous.artifacts?.['qemu-base.json']
      || !Bun.deepEquals(previousCore, expectedCore)) {
    throw Error('Native-only refresh cannot replace the emulator/package ABI; run a complete build or --prebuilt FILE --rebuild-runtime first.');
  }
}
if (prebuiltManifest && !rebuildRuntime) {
  await run(['make','c2w-net','VERSION='+lock.container2wasm.commit,'REVISION='+lock.container2wasm.commit,'PREFIX='+path.join(deps,'bin')],source);
  const {installPrebuilt} = await import('./prebuilt.mjs');
  await installPrebuilt(path.resolve(prebuiltManifest));
  await import('./frontend.mjs');
  await import('./compress.mjs');
  await import('./manifest.mjs');
  console.log('Pinned prebuilt candidate installed; native source trees and kernel/QEMU were not rebuilt.');
  if (process.argv.includes('--serve')) {
    await import('./serve.mjs');
    await new Promise(() => {});
  }
  process.exit(0);
}
if (!prebuiltManifest) await rm(path.join(deps,'prebuilt-installed.json'),{force:true});
const context = path.join(deps,'guest-context');
await rm(context,{recursive:true,force:true});
await mkdir(context,{recursive:true});
async function stage(from,to) {
  await mkdir(to,{recursive:true});
  for (const entry of await readdir(from,{withFileTypes:true})) {
    if (['.git','reference','bin','build','node_modules','.deps','authengine','sting-auth','sting-auth.provenance.json'].includes(entry.name)) continue;
    const a=path.join(from,entry.name), b=path.join(to,entry.name);
    if (entry.isDirectory()) await stage(a,b);
    else if (entry.isFile()) await cp(a,b);
  }
}
if (!prebuiltManifest) {
  await stage(path.join(project,'impl/go'),path.join(context,'go'));
  await stage(path.join(project,'impl/c'),path.join(context,'c'));
  await stage(path.join(project,'spec'),path.join(context,'spec'));
}
await cp(path.join(root,'guest'),path.join(context,'guest'),{recursive:true});
await cp(path.join(root,'Guest.Dockerfile'),path.join(context,'Dockerfile'));
await cp(path.join(root,'runtime-curl-build.py'),path.join(context,'runtime-curl-build.py'));
await Bun.write(path.join(context,'runtime.lock.json'),JSON.stringify({guestCurl:lock.guestCurl},null,2)+'\n');
await mkdir(path.join(out,'hot'),{recursive:true});
async function exportGuestArtifacts(image, copyNative) {
  const container = 'sting-browser-export-'+crypto.randomUUID();
  await run(['docker','create','--name',container,image]);
  try {
    if (copyNative) for (const name of ['sting-go','sting-c']) await run(['docker','cp',container+':/usr/local/bin/'+name,path.join(out,'hot',name)]);
    await run(['docker','cp',container+':/usr/local/lib/sting-browser/packages.tsv',path.join(out,'guest-packages.tsv')]);
  } finally { await run(['docker','rm',container]); }
  await mkdir(path.join(out,'licenses'),{recursive:true});
  const legal = Bun.spawn(['docker','run','--rm','--entrypoint','tar',image,'-czf','-','-C','/','usr/share/doc','usr/share/common-licenses'],{stdout:Bun.file(path.join(out,'licenses/guest-debian-docs.tar.gz')),stderr:'inherit',timeout:120000});
  if (await legal.exited !== 0) throw Error('Guest dependency license packaging failed');
}
async function refreshNative() {
  await run(['docker','build','--platform=linux/amd64','--target','guest','-t','sting-browser-guest:locked',context]);
  await exportGuestArtifacts('sting-browser-guest:locked', true);
}
if (prebuiltManifest) {
  const {installPrebuilt} = await import('./prebuilt.mjs');
  await installPrebuilt(path.resolve(prebuiltManifest));
} else {
  const helperSource = process.env.STING_AUTH_HELPER_SOURCE || path.join(project,'bin/sting-auth');
  if (!process.env.STING_AUTH_HELPER_SOURCE || !await Bun.file(helperSource).exists()) await run([path.join(project,'authengine/build.sh'),'--output',helperSource]);
  const provenance = await Bun.file(helperSource+'.provenance.json').json();
  const helperBytes = await Bun.file(helperSource).arrayBuffer();
  const {installHostHelper, nativeAddonFilename, validateAuthPackage} = await import('./prebuilt.mjs');
  const nativeSource = path.join(path.dirname(helperSource), nativeAddonFilename);
  const nativeBytes = await Bun.file(nativeSource).arrayBuffer();
  validateAuthPackage(provenance,
    new Bun.CryptoHasher('sha256').update(helperBytes).digest('hex'),
    new Bun.CryptoHasher('sha256').update(nativeBytes).digest('hex'), nativeBytes.byteLength);
  await installHostHelper(helperBytes, nativeBytes);
  await cp(helperSource,path.join(out,'hot/sting-auth'));
  await cp(nativeSource,path.join(out,'hot',nativeAddonFilename));
  await cp(helperSource+'.provenance.json',path.join(out,'hot/sting-auth.provenance.json'));
  for (const name of ['entry','boot','save','smoke','sting-console.service','callback-forwarder','sting-callback.service']) await cp(path.join(root,'guest',name),path.join(out,'hot',name));
  await cp(path.join(root,'runtime-probes/popcnt.c'),path.join(out,'hot/popcnt.c'));
  await cp(path.join(root,'runtime-probes/memory.c'),path.join(out,'hot/memory.c'));
  for (const name of ['strings.c','code-cache.c','smp.c']) await cp(path.join(root,'runtime-probes',name),path.join(out,'hot',name));
}
if (process.argv.includes('--refresh-native')) {
  await run(['make','c2w-net','VERSION='+lock.container2wasm.commit,'REVISION='+lock.container2wasm.commit,'PREFIX='+path.join(deps,'bin')],source);
  await refreshNative();
  for (const name of ['index.html','vm.html','vm.mjs','migration.mjs','packages.mjs','machine.mjs','machines.mjs','guest-protocol.mjs','app.mjs','auth.mjs','style.css']) await cp(path.join(root,'web',name),path.join(out,name));
  await import('./compress.mjs');
  await import('./manifest.mjs');
  console.log('Final baseline native binaries/helper refreshed; kernel/QEMU unchanged.');
  process.exit(0);
}
await run(['make','c2w','c2w-net','c2w-net-proxy.wasm','VERSION='+lock.container2wasm.commit,'REVISION='+lock.container2wasm.commit,'PREFIX='+path.join(deps,'bin')],source);
await run(['docker','build','--platform=linux/amd64','--target','runtime','-t','sting-browser-runtime:locked',context]);
if (prebuiltManifest) await exportGuestArtifacts('sting-browser-runtime:locked', false);
await run([path.join(deps,'bin/c2w'),'--to-js','--target-arch=amd64','--assets',source,'--dockerfile',dockerfile,'--build-arg','SOURCE_REPO_VERSION='+lock.container2wasm.commit,'--build-arg','VM_MEMORY_SIZE_MB='+lock.guestMemoryMiB,'--build-arg','VM_CORE_NUMS='+lock.guestCpuCount,'--build-arg','QEMU_MIGRATION='+lock.prebootMigration.enabled,'--build-arg','LOAD_MODE=single','--build-arg','NO_BINFMT=1','--build-arg','NO_VMTOUCH=1','--build-arg','INIT_DEBUG=false','--build-arg','LINUX_LOGLEVEL=5','sting-browser-runtime:locked',out+'/']);
const {exportKernelDebug} = await import('./kernel-debug.mjs');
await exportKernelDebug({source,dockerfile,context,compilerCommand:kernelLayoutCommand});
for (const name of ['load.js', 'load.js.gzip', 'qemu-system-x86_64.data', 'qemu-system-x86_64.data.gzip']) await rm(path.join(out, name), {force: true});
await Bun.write(path.join(out,'qemu-runtime.patch'),qemuPatch);
await Bun.write(path.join(out,'runtime-poll.js'),pollLibrary);
await Bun.write(path.join(out,'runtime-poll-probe.c'),pollProbe);
await cp(path.join(root,'runtime-probes/poll.html'),path.join(out,'poll-proof.html'));
await cp(path.join(root,'runtime-probes/execution.html'),path.join(out,'execution-proof.html'));
for (const name of ['qemu-jspi.patch','libffi-runtime.patch','glib-wasm-abi.patch','wasmfs-sdk.patch','runtime-execution.js','runtime-wasmfs.js','runtime-wasmfs.cpp','qemu-cold-cc.py']) await cp(path.join(root,name),path.join(out,name));
for (const name of ['libffi-jspi.patch','asyncify-pthread.patch']) await rm(path.join(out,name),{force:true});
await import('./frontend.mjs');
if (!prebuiltManifest) await refreshNative();
await import('./compress.mjs');
await import('./manifest.mjs');
console.log('Browser artifacts ready. Serve: bun browser-linux/serve.mjs; URL http://127.0.0.1:8788/');
if(process.argv.includes('--serve')) await import('./serve.mjs');
