import path from 'node:path';
import {mkdir} from 'node:fs/promises';
const root = import.meta.dir;
async function digest(filename) {
  const hash = new Bun.CryptoHasher('sha256');
  for await (const chunk of Bun.file(filename).stream()) hash.update(chunk);
  return hash.digest('hex');
}
export async function exportKernelDebug({source, dockerfile, context, compilerCommand}) {
  const directory = path.join(root, '.deps/debug-current');
  const lock = await Bun.file(path.join(root, 'runtime.lock.json')).json();
  await mkdir(directory, {recursive: true});
  const child = Bun.spawn(['docker', 'buildx', 'build', '--platform=linux/amd64', '--target', 'sting-kernel-debug', '--build-context', 'assets=' + source, '--file', dockerfile, '--output', 'type=local,dest=' + directory, context], {stdout: 'inherit', stderr: 'inherit'});
  if (await child.exited !== 0) throw Error('Matching kernel diagnostic artifact export failed');
  const kernelSha256 = await digest(path.join(directory, 'kernel.bzImage'));
  if (kernelSha256 !== await digest(path.join(root, 'public/kernel.bzImage'))) throw Error('Diagnostic kernel does not match the published runtime kernel');
  const provenance = {
    debugOnly: true, linuxCommit: lock.linux.commit, kernelSha256,
    configSha256: await digest(path.join(directory, 'kernel.config')),
    vmlinuxSha256: await digest(path.join(directory, 'kernel.vmlinux')),
    systemMapSha256: await digest(path.join(directory, 'kernel.System.map')),
    wasmSha256: await digest(path.join(root, 'public/qemu-system-x86_64.wasm')),
  };
  await Bun.write(path.join(directory, 'provenance.json'), JSON.stringify(provenance, null, 2) + '\n');
  const fields = {};
  const decoder = new TextDecoder();
  for (const filename of ['kernel.layout.bin','kernel.stopper-layout.bin']) {
    const binary = await Bun.file(path.join(directory, filename)).arrayBuffer();
    const view = new DataView(binary);
    const bytes = new Uint8Array(binary);
    if (binary.byteLength % 56) throw Error('Invalid compiled kernel layout record size: '+filename);
    for (let offset = 0; offset < binary.byteLength; offset += 56) {
      const name = decoder.decode(bytes.subarray(offset, offset + 48)).split('\0')[0];
      const value = view.getBigUint64(offset + 48, true);
      if (!name || value > BigInt(Number.MAX_SAFE_INTEGER) || Object.hasOwn(fields,name)) throw Error('Invalid or duplicate compiled kernel layout record: '+name);
      fields[name] = Number(value);
    }
  }
  if (fields.schema !== 1 || fields.entry_size !== 56 || fields.pointer_size !== 8) throw Error('Unexpected compiled kernel layout ABI');
  const wanted = new Set(['init_task', '__per_cpu_offset', '__per_cpu_start', '__per_cpu_load', 'pcpu_hot', 'cpu_stopper', 'stop_machine_initialized', 'stop_cpus_in_progress', 'cpu_stop_threads', '_stext', '_etext', 'kernel_init_freeable', 'sched_init_smp', 'workqueue_init_topology', 'padata_init']);
  const symbols = {};
  for (const line of (await Bun.file(path.join(directory, 'kernel.System.map')).text()).split('\n')) {
    const [address, type, name] = line.trim().split(/\s+/);
    if (wanted.has(name)) symbols[name] = '0x' + address;
  }
  for (const name of ['init_task', '__per_cpu_offset', 'pcpu_hot']) if (!symbols[name]) throw Error('Missing matched kernel symbol: ' + name);
  await Bun.write(path.join(directory, 'kernel-layout.json'), JSON.stringify({
    compileOnly: true, neverLinkedIntoGuest: true, ...provenance,
    layoutSourceSha256: await digest(path.join(root, 'runtime-probes/kernel-layout.c')),
    layoutObjectSha256: await digest(path.join(directory, 'kernel.layout.o')),
    stopperLayoutSourceSha256: await digest(path.join(root, 'runtime-probes/kernel-stopper-layout.c')),
    layoutRecordHeaderSha256: await digest(path.join(root, 'runtime-probes/kernel-layout-records.h')),
    stopperLayoutObjectSha256: await digest(path.join(directory, 'kernel.stopper-layout.o')),
    privateDefinitions: 'Includes actual kernel/stop_machine.c from linuxCommit; diagnostic function bodies are never linked or executed.',
    compilerCommand, fields, symbols,
    addressing: 'Add the independently observed KASLR slide to normal linked virtual symbols. pcpu_hot is a per-CPU-relative symbol; current task is at read_u64(slid(__per_cpu_offset)+8*cpu)+pcpu_hot+pcpu_current_task. Follow task_tasks as a circular list from slid(init_task).',
  }, null, 2) + '\n');
  return directory;
}
