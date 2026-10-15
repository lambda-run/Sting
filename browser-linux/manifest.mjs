import path from 'node:path';
import {readdir} from 'node:fs/promises';
const root = import.meta.dir;
const out = path.join(root, 'public');
const lock = await Bun.file(path.join(root, 'runtime.lock.json')).json();
await Bun.write(path.join(out, 'runtime.lock.json'), JSON.stringify(lock, null, 2) + '\n');
async function digest(filename) {
  const hash = new Bun.CryptoHasher('sha256');
  for await (const chunk of Bun.file(filename).stream()) hash.update(chunk);
  return hash.digest('hex');
}
async function files(directory, prefix = '') {
  const result = [];
  for (const entry of (await readdir(directory, {withFileTypes: true})).sort((a, b) => a.name.localeCompare(b.name))) {
    const name = prefix + entry.name;
    if (entry.isDirectory()) result.push(...await files(path.join(directory, entry.name), name + '/'));
    else if (entry.isFile()) result.push(name);
  }
  return result;
}
const prebuiltFile = Bun.file(path.join(root, '.deps/prebuilt-installed.json'));
const prebuilt = await prebuiltFile.exists() ? await prebuiltFile.json() : null;
const manifest = {
  runtime: lock,
  nativeISA: {go: 'GOAMD64=v1', c: '-O2; no -march=native', authHelper: 'bun-linux-x64-baseline', authNative: 'pi-natives-linux-x64@18.8.3 baseline'},
  generatedAt: new Date().toISOString(),
  sourceTrees: {},
  nativeArtifactInputs: prebuilt,
  artifacts: {},
};
for (const name of prebuilt ? [] : ['go', 'c', 'spec']) {
  const base = path.join(root, '.deps/guest-context', name);
  const tree = new Bun.CryptoHasher('sha256');
  for (const file of await files(base)) tree.update(file + '\0' + await digest(path.join(base, file)) + '\n');
  manifest.sourceTrees[name] = tree.digest('hex');
}
for (const name of await files(out)) {
  if (name === 'artifacts.json') continue;
  const file = Bun.file(path.join(out, name));
  manifest.artifacts[name] = {bytes: file.size, sha256: await digest(path.join(out, name))};
}
await Bun.write(path.join(out, 'artifacts.json'), JSON.stringify(manifest, null, 2) + '\n');
