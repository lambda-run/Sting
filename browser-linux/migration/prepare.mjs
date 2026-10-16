import path from 'node:path';
import {copyFile} from 'node:fs/promises';

// Run after the existing Sting source transforms, before invoking c2w. The
// integration owner retains all build/lock/manifest policy in build.mjs.
export async function applyPrebootMigration({source, replace, lock}) {
  if (lock.guestRTC.base !== 'utc' || lock.guestRTC.clock !== 'host') {
    throw Error('Native preboot requires the real host-backed UTC RTC');
  }
  const root = import.meta.dir;
  const init = path.join(source, 'cmd/init/main.go');
  const dockerfile = path.join(source, 'Dockerfile');
  const spec = path.join(source, 'cmd/create-spec/main.go');
  const args = path.join(source, 'config/qemu/args-x86_64.json.template');
  await copyFile(path.join(root, 'bootstrap.go'), path.join(source, 'cmd/init/sting-preboot.go'));
  await copyFile(path.join(root, 'native-checkpoint.go'), path.join(source, 'cmd/get-qemu-state/main.go'));
  await replace(init,
    '\t\t// QEMU snapshot can be created here\n\t\t//////////////////////////////////////////////////////////////////////\n\t\tfmt.Printf("==========") // special string not printed',
    '\t\tif err := stingPrebootWait(); err != nil { return err }');
  await replace(init,
    '\n\tif info.withNet {\n\t\tif info.mac != "" {',
    '\n\tif os.Getenv("QEMU_MODE") == "1" {\n\t\tif err := stingPrebootRebind(); err != nil { return err }\n\t}\n\n\tif info.withNet {\n\t\tif info.mac != "" {');
  // Do not capture any mounted writable-root/ext4 state. Native partition
  // probes see zeros only; bootstrap.go invalidates those buffers on release.
  await replace(spec,
    'bootConfig.Mounts = append(bootConfig.Mounts, inittype.MountInfo{FSType:"ext4", Src:"/dev/vdb", Dst:"/mnt/persist", Dir:[]inittype.DirInfo{{Path:"/mnt/persist", Mode:0755}}})',
    'bootConfig.PostMounts = append(bootConfig.PostMounts, inittype.MountInfo{FSType:"ext4", Src:"/dev/vdb", Dst:"/mnt/persist", Dir:[]inittype.DirInfo{{Path:"/mnt/persist", Mode:0755}}})');
  await replace(args, '"-kernel", "/pack/bzImage",',
    '"-device", "vmgenid,guid=auto",\n    "-kernel", "/pack/bzImage",');
  await replace(args, 'file=/pack/rootfs.bin"', 'file=/pack/rootfs.bin,readonly=on"');
  await replace(dockerfile,
    '--enable ACPI --enable X86_PM_TIMER --enable HW_RANDOM_VIRTIO',
    '--enable ACPI --enable X86_PM_TIMER --enable HW_RANDOM_VIRTIO --enable VMGENID --enable RTC_CLASS --enable RTC_INTF_DEV --enable RTC_DRV_CMOS');
  const packager = '/emsdk/upstream/emscripten/tools/file_packager.py';
  const checkpoint = lock.prebootMigration?.enabled === true;
  await replace(dockerfile,
    packager + ' qemu-system-x86_64.data --preload /pack > load.js ;',
    packager + ' qemu-base.data --preload /pack --exclude /pack/vm.state /pack/preboot.json --separate-metadata --js-output=/tmp/sting-base.js && cp /tmp/sting-base.js.metadata qemu-base.json'
      + (checkpoint ? ' && ' + packager + ' qemu-checkpoint.data --preload /pack/vm.state@/pack/vm.state --separate-metadata --js-output=/tmp/sting-checkpoint.js && cp /tmp/sting-checkpoint.js.metadata qemu-checkpoint.json' : '')
      + ' ;');
  await replace(dockerfile,
    `COPY --link --from=qemu-emscripten-dev-amd64 /qemu/build/qemu-system-x86_64.data /
COPY --link --from=qemu-emscripten-dev-amd64 /qemu/build/load.js /`,
    'COPY --link --from=qemu-emscripten-dev-amd64 /qemu/build/qemu-base.data /qemu/build/qemu-base.json /'
      + (checkpoint ? `
COPY --link --from=qemu-emscripten-dev-amd64 /qemu/build/qemu-checkpoint.data /qemu/build/qemu-checkpoint.json /` : ''));
  const argumentHeader = `WASI1_PATH=/runtime-bindings WASI_HOT_PATH=/hot envsubst > /out/args.json
RUN echo "Module['arguments'] =" > /out/arg-module.js`;
  await replace(dockerfile, argumentHeader,
    argumentHeader.replace('RUN echo "Module', 'RUN echo "var Module = {}; Module'));
  if (lock.prebootMigration?.enabled !== true) return;
  await replace(dockerfile,
    'FROM '+lock.buildImages.ubuntu+' AS qemu-x86_64-pack\nCOPY --from=qemu-repo / /qemu\nRUN mkdir -p /qemu/build',
    'FROM qemu-native-dev AS qemu-x86_64-pack\nRUN mkdir -p /qemu/build');
  await replace(dockerfile,
    'FROM qemu-native-dev AS qemu-x86_64-pack\nRUN mkdir -p /qemu/build\nWORKDIR /qemu/build/\n',
    'FROM qemu-native-dev AS qemu-x86_64-pack\nRUN mkdir -p /qemu/build\nWORKDIR /qemu/build/\n'
    + 'RUN ../configure --static --target-list=x86_64-softmmu --cross-prefix= \\\n'
    + '    --without-default-features --enable-system --with-coroutine=ucontext --enable-virtfs --enable-attr\n'
    + 'RUN make -j 4 qemu-system-x86_64\n'
    + 'RUN truncate -s '+lock.persistentDiskMiB+'M /disk.img\n');
  await replace(dockerfile,
    'FROM scratch AS js-qemu-amd64-base\n',
    'FROM scratch AS js-qemu-amd64-base\nCOPY --from=qemu-x86_64-pack /pack/preboot.json /preboot.json\n');
}
