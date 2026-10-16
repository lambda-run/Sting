import {chmod, cp, mkdir, rename, rm} from 'node:fs/promises';
import path from 'node:path';
const root = import.meta.dir;
const deps = path.join(root, '.deps');
const lock = await Bun.file(path.join(root, 'runtime.lock.json')).json();
const sha = bytes => new Bun.CryptoHasher('sha256').update(bytes).digest('hex');
export const nativeAddonFilename = 'pi_natives.linux-x64-baseline.node';
const nativeAddonSha256 = 'df58f7138e32d06cae0f7ab6db0cb8fe7858542db9844493c4540e77b573a0c9';
export function validateAuthPackage(provenance, executableSha256, nativeSha256, nativeBytes) {
  if (provenance.schema !== 2 || provenance.executable_sha256 !== executableSha256 || provenance.commit !== lock.authEngine.commit || provenance.target !== lock.authEngine.target || provenance.bun !== lock.authEngine.bun) throw Error('Helper executable/provenance/source/baseline runtime mismatch');
  if (provenance.bytecode !== true || provenance.format !== 'esm' || provenance.minify !== false || provenance.autoload_dotenv !== false || provenance.autoload_bunfig !== false) throw Error('Helper AOT flags do not match the pinned package');
  const native = provenance.native;
  if (!native || native.package !== '@oh-my-pi/pi-natives-linux-x64' || native.version !== '18.8.3' || native.platform !== 'linux' || native.arch !== 'x64' || native.isa !== 'baseline' || native.packaging !== 'adjacent' || native.lookup !== 'dirname(realpath(process.execPath))' || native.filename !== nativeAddonFilename) throw Error('Helper native addon package/adjacent lookup mismatch');
  if (native.source_sha256 !== nativeAddonSha256 || native.shipped_sha256 !== nativeAddonSha256 || nativeSha256 !== nativeAddonSha256 || native.bytes !== nativeBytes) throw Error('Helper native addon must exactly match the unchanged pinned upstream artifact');
  if (!Array.isArray(provenance.patches) || !provenance.patches.some(patch => patch.file === 'packages/natives/native/loader-state.js' && patch.original_sha256 === '9288d96bebda7acc59251e6ebeaddd107b2dcfc2fedd9b7fd1a2e60f70a1d3d9' && /^[a-f0-9]{64}$/.test(patch.patch_sha256))) throw Error('Missing checksum-anchored upstream adjacent-loader patch provenance');
}
async function command(args) {
  const child = Bun.spawn(args, {stdout: 'pipe', stderr: 'pipe'});
  const [stdout, stderr] = await Promise.all([new Response(child.stdout).text(), new Response(child.stderr).text()]);
  if (await child.exited !== 0) throw Error(args[0] + ' rejected prebuilt artifact: ' + stderr);
  return stdout;
}
function elf(bytes, name) {
  const header = new DataView(bytes);
  if (bytes.byteLength < 64 || header.getUint32(0, false) !== 0x7f454c46 || header.getUint8(4) !== 2 || header.getUint8(5) !== 1 || header.getUint16(18, true) !== 62 || ![2, 3].includes(header.getUint16(16, true))) {
    throw Error(name + ' must be a real little-endian Linux x86-64 ELF artifact');
  }
  if (name === 'auth_native' && header.getUint16(16, true) !== 3) throw Error('Native addon must be a real ELF shared library');
}
async function inspect(filename, role, pin) {
  const notes = await command(['readelf', '--notes', filename]);
  if ((role === 'auth' || role === 'auth_native' ? /x86-64-v[34]/ : /x86-64-v[234]/).test(notes)) throw Error(role + ' requires an ISA newer than its declared baseline target');
  const versions = await command(['readelf', '--version-info', filename]);
  for (const match of versions.matchAll(/GLIBC_(\d+)\.(\d+)/g)) {
    if (Number(match[1]) > 2 || (Number(match[1]) === 2 && Number(match[2]) > 36)) throw Error(role + ' requires newer glibc than the pinned Debian guest (2.36)');
  }
  if (role === 'auth_native' && (pin.isa !== 'baseline' || pin.package !== '@oh-my-pi/pi-natives-linux-x64' || pin.version !== '18.8.3')) throw Error('Native addon input requires exact package/version/baseline provenance');
  if (role === 'go') {
    const info = await command(['go', 'version', '-m', filename]);
    if (!/\bGOAMD64=v1\b/.test(info)) throw Error('Go binary build information must explicitly report GOAMD64=v1');
    return {elf: 'ELF64 little-endian EM_X86_64', goBuildInfo: info, notes};
  }
  if (role === 'c') {
    if (pin.isa !== 'x86-64-v1' || !Array.isArray(pin.compiler_flags) || !pin.compiler_flags.length) throw Error('C input requires parent-owned baseline compiler flag provenance');
    for (const flag of pin.compiler_flags) {
      if (typeof flag !== 'string' || (flag.startsWith('-m') && !['-m64', '-march=x86-64', '-mtune=generic', '-msse', '-msse2', '-mmmx'].includes(flag) && !flag.startsWith('-mno-'))) throw Error('C baseline ISA flag rejected: ' + flag);
    }
  }
  return {elf: 'ELF64 little-endian EM_X86_64', notes};
}
export async function installHostHelper(content, nativeContent) {
  await mkdir(deps, {recursive: true});
  const stage = path.join(deps, 'auth-package-stage-' + crypto.randomUUID());
  await mkdir(stage);
  try {
    await Bun.write(path.join(stage, nativeAddonFilename), nativeContent);
    await chmod(path.join(stage, nativeAddonFilename), 0o644);
    await Bun.write(path.join(stage, 'sting-auth'), content);
    await chmod(path.join(stage, 'sting-auth'), 0o755);
    await rename(path.join(stage, nativeAddonFilename), path.join(deps, nativeAddonFilename));
    await rename(path.join(stage, 'sting-auth'), path.join(deps, 'sting-auth'));
  } finally { await rm(stage, {recursive: true, force: true}); }
}
export async function installPrebuilt(manifestPath) {
  const manifestBytes = await Bun.file(manifestPath).arrayBuffer();
  const manifest = JSON.parse(new TextDecoder().decode(manifestBytes));
  if (manifest.schema !== 2 || !manifest.artifacts) throw Error('Unsupported prebuilt manifest schema');
  const stage = path.join(deps, 'prebuilt-stage-' + crypto.randomUUID());
  await mkdir(stage, {recursive: true});
  const evidence = {};
  try {
    for (const role of ['go', 'c', 'auth', 'auth_native']) {
      const pin = manifest.artifacts[role];
      if (!pin || !path.isAbsolute(pin.path) || !/^[a-f0-9]{64}$/.test(pin.sha256)) throw Error('Missing absolute path/SHA-256 pin for ' + role);
      const bytes = await Bun.file(pin.path).arrayBuffer();
      if (sha(bytes) !== pin.sha256) throw Error(role + ' immutable input checksum mismatch');
      elf(bytes, role);
      const staged = path.join(stage, role === 'auth_native' ? nativeAddonFilename : 'sting-' + role);
      await Bun.write(staged, bytes);
      await chmod(staged, role === 'auth_native' ? 0o644 : 0o755);
      evidence[role] = {...pin, ...await inspect(staged, role, pin)};
    }
    const pin = manifest.artifacts.auth_provenance;
    if (!pin || !path.isAbsolute(pin.path) || !/^[a-f0-9]{64}$/.test(pin.sha256)) throw Error('Missing helper provenance file pin');
    const bytes = await Bun.file(pin.path).arrayBuffer();
    if (sha(bytes) !== pin.sha256) throw Error('Helper provenance checksum mismatch');
    const provenance = JSON.parse(new TextDecoder().decode(bytes));
    validateAuthPackage(provenance, manifest.artifacts.auth.sha256, manifest.artifacts.auth_native.sha256, Bun.file(path.join(stage, nativeAddonFilename)).size);
    await Bun.write(path.join(stage, 'sting-auth.provenance.json'), bytes);
    const hot = path.join(root, 'public/hot');
    await mkdir(hot, {recursive: true});
    for (const name of ['sting-go', 'sting-c', 'sting-auth', nativeAddonFilename, 'sting-auth.provenance.json']) await cp(path.join(stage, name), path.join(hot, name));
    await installHostHelper(Bun.file(path.join(stage, 'sting-auth')), Bun.file(path.join(stage, nativeAddonFilename)));
    for (const name of ['entry', 'boot', 'save', 'smoke', 'sting-console.service', 'callback-forwarder', 'sting-callback.service']) await cp(path.join(root, 'guest', name), path.join(hot, name));
    await cp(path.join(root, 'runtime-probes/popcnt.c'), path.join(hot, 'popcnt.c'));
    await cp(path.join(root, 'runtime-probes/memory.c'), path.join(hot, 'memory.c'));
    for (const name of ['strings.c','code-cache.c','smp.c']) await cp(path.join(root,'runtime-probes',name),path.join(hot,name));
    await Bun.write(path.join(deps, 'prebuilt-installed.json'), JSON.stringify({purpose: manifest.purpose || 'candidate-runtime-proof', inputManifest: path.resolve(manifestPath), manifest_sha256: sha(manifestBytes), artifacts: evidence, authProvenance: {...pin, content: provenance}}, null, 2) + '\n');
  } finally { await rm(stage, {recursive: true, force: true}); }
}

// Capture is an explicit packaging operation, not a compiler or runtime probe.
// It snapshots the parent's already compiled artifacts into content-addressed,
// read-only files; consuming --prebuilt subsequently checks every pin again.
if (process.argv[2] === '--capture') {
  const [go, c, auth, native, provenance, ...flags] = process.argv.slice(3);
  if (!go || !c || !auth || !native || !provenance || !flags.length) throw Error('Usage: bun prebuilt.mjs --capture GO_ELF C_ELF AUTH_ELF AUTH_NATIVE AUTH_PROVENANCE C_COMPILER_FLAGS...');
  const directory = path.join(deps, 'prebuilt-inputs');
  await mkdir(directory, {recursive: true});
  const manifest = {schema: 2, purpose: 'candidate-runtime-proof', artifacts: {}};
  for (const [role, source] of Object.entries({go, c, auth, auth_native: native, auth_provenance: provenance})) {
    const bytes = await Bun.file(path.resolve(source)).arrayBuffer();
    const digest = sha(bytes);
    const filename = path.join(directory, digest + '-' + path.basename(source));
    if (!await Bun.file(filename).exists()) {
      await Bun.write(filename, bytes);
      await chmod(filename, role === 'auth_provenance' || role === 'auth_native' ? 0o444 : 0o555);
    }
    manifest.artifacts[role] = {path: filename, sha256: digest};
  }
  manifest.artifacts.go.isa = 'x86-64-v1';
  manifest.artifacts.c.isa = 'x86-64-v1';
  manifest.artifacts.c.compiler_flags = flags;
  manifest.artifacts.auth.isa = 'bun-linux-x64-baseline';
  manifest.artifacts.auth_native.isa = 'baseline';
  manifest.artifacts.auth_native.package = '@oh-my-pi/pi-natives-linux-x64';
  manifest.artifacts.auth_native.version = '18.8.3';
  const filename = path.join(deps, 'prebuilt-inputs-v2.json');
  await Bun.write(filename, JSON.stringify(manifest, null, 2) + '\n');
  console.log(filename);
}
