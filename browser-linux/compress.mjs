import path from 'node:path';
import {readdir, rename, rm} from 'node:fs/promises';
import {assetStoreName} from './asset-store.mjs';
const directory = path.join(import.meta.dir, 'public');
async function compress(directory) {
  for (const entry of await readdir(directory, {withFileTypes: true})) {
    const filename = path.join(directory, entry.name);
    if (entry.isDirectory()) {
      if (directory !== path.join(import.meta.dir, 'public') || entry.name !== assetStoreName) await compress(filename);
      continue;
    }
    if (!entry.isFile() || entry.name.endsWith('.gzip') || entry.name.endsWith('.gz')) continue;
    if (!(/\.(wasm|data|img|node)$/.test(entry.name) || /^sting-(auth|go|c)$/.test(entry.name))) continue;
    if (Bun.file(filename).size < 1024 * 1024) {
      await rm(filename + '.gzip', {force: true});
      continue;
    }
    const temporary = filename + '.gzip.tmp-' + crypto.randomUUID();
    try {
      const child = Bun.spawn(['gzip', '-n', '-6', '-c', filename], {stdout: Bun.file(temporary), stderr: 'inherit', timeout: 120000});
      if (await child.exited !== 0) throw Error('Boot artifact compression failed: ' + entry.name);
      await rename(temporary, filename + '.gzip');
    } finally { await rm(temporary, {force: true}); }
  }
}
await compress(directory);
