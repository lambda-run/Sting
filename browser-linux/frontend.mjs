import {cp, mkdir, readdir} from 'node:fs/promises';
import path from 'node:path';
const root = import.meta.dir;
const deps = path.join(root, '.deps');
const source = path.join(deps, 'converter-source');
const out = path.join(root, 'public');
const lock = await Bun.file(path.join(root, 'runtime.lock.json')).json();
const provenance = lock.authEngine;
async function run(args, cwd = root, options = {}) {
  if (args[0] === 'npm' && args[1] === 'ci') {
    const installed = Bun.file(path.join(cwd, 'node_modules/.package-lock.json'));
    const requested = Bun.file(path.join(cwd, 'package-lock.json'));
    if (await installed.exists() && installed.lastModified >= requested.lastModified) return;
  }
  if (args[0] === 'npx' && args.at(-1) === 'webpack' &&
      await Bun.file(path.join(cwd, 'dist/stack.js')).exists() &&
      await Bun.file(path.join(cwd, 'dist/stack-worker.js')).exists()) return;
  const child = Bun.spawn(args, {cwd, stdout: 'inherit', stderr: 'inherit', ...options});
  if (await child.exited !== 0) throw Error('Frontend artifact command failed: ' + args.join(' '));
}
await mkdir(out, {recursive: true});
const frontend = path.join(source,'examples/emscripten/htdocs');
await run(['npm','ci','--ignore-scripts'],frontend);
await run(['npx','--no-install','webpack'],frontend);
await cp(path.join(frontend,'dist'),path.join(out,'dist'),{recursive:true});
await run(['npm','ci','--ignore-scripts'],root);
await cp(path.join(root,'node_modules/@xterm/xterm/lib/xterm.js'),path.join(out,'xterm.js'));
await cp(path.join(root,'node_modules/@xterm/xterm/css/xterm.css'),path.join(out,'xterm.css'));
await cp(path.join(root,'node_modules/xterm-pty/index.js'),path.join(out,'xterm-pty.js'));
const compressed = Bun.spawn(['gzip','-n','-c',path.join(deps,'bin/c2w-net-proxy.wasm')],{stdout:'pipe',stderr:'inherit'});
await Bun.write(path.join(out,'c2w-net-proxy.wasm.gzip'),await new Response(compressed.stdout).arrayBuffer());
if(await compressed.exited!==0) throw new Error('Network stack compression failed');
await run(['truncate','-s',lock.persistentDiskMiB+'M',path.join(out,'blank-disk.img')]);
await run(['mkfs.ext4','-F','-O','^metadata_csum_seed','-E','lazy_itable_init=0,lazy_journal_init=0,hash_seed=87654321-4321-1234-9876-123456789abc','-U','12345678-1234-4321-9876-123456789abc',path.join(out,'blank-disk.img')],root,{env:{...process.env,E2FSPROGS_FAKE_TIME:String(lock.buildEpoch)}});
for(const name of ['index.html','vm.html','vm.mjs','migration.mjs','packages.mjs','machine.mjs','machines.mjs','guest-protocol.mjs','app.mjs','auth.mjs','style.css']) await cp(path.join(root,'web',name),path.join(out,name));
await mkdir(path.join(out,'licenses'),{recursive:true});
await cp(path.join(source,'LICENSE'),path.join(out,'licenses/container2wasm.txt'));
for(const [name,filename] of [['@xterm/xterm','xterm.txt'],['xterm-pty','xterm-pty.txt']]) {
  const p=path.join(root,'node_modules',name);
  const license=(await readdir(p)).find(n=>/^license/i.test(n));
  if(license) await cp(path.join(p,license),path.join(out,'licenses',filename));
}
for (const [name,url] of [
  ['linux-GPL-2.0.txt',`https://raw.githubusercontent.com/torvalds/linux/${lock.linux.commit}/LICENSES/preferred/GPL-2.0`],
  ['linux-syscall-note.txt',`https://raw.githubusercontent.com/torvalds/linux/${lock.linux.commit}/LICENSES/exceptions/Linux-syscall-note`],
  ['qemu-COPYING.txt',`https://raw.githubusercontent.com/ktock/qemu-wasm/${lock.qemuWasm.commit}/COPYING`],
  ['qemu-COPYING.LIB.txt',`https://raw.githubusercontent.com/ktock/qemu-wasm/${lock.qemuWasm.commit}/COPYING.LIB`],
  ['oh-my-pi.txt',`https://raw.githubusercontent.com/can1357/oh-my-pi/${provenance.commit}/LICENSE`],
]) {
  const filename = path.join(out,'licenses',name);
  const digest = bytes => new Bun.CryptoHasher('sha256').update(bytes).digest('hex');
  const expected = lock.licenseHashes[name];
  if (await Bun.file(filename).exists() && digest(await Bun.file(filename).arrayBuffer()) === expected) continue;
  const response = await fetch(url,{signal:AbortSignal.timeout(30000)});
  if (!response.ok) throw Error('Pinned dependency license unavailable: '+url);
  const bytes = await response.arrayBuffer();
  if (digest(bytes) !== expected) throw Error('Pinned dependency license checksum mismatch: '+name);
  await Bun.write(filename,bytes);
}
