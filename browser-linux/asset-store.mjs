import path from 'node:path';
import {constants} from 'node:fs';
import {copyFile, mkdir, readdir, rename, rm} from 'node:fs/promises';

export const assetStoreName = '.asset-store';
const hashPattern = /^[a-f0-9]{64}$/;
export const assetBundlePrefix = sha256 => `/assets/${sha256}/`;
const storePath = (directory, ...parts) => path.join(directory, assetStoreName, ...parts);

export async function digestFile(filename) {
  const hash = new Bun.CryptoHasher('sha256');
  for await (const chunk of Bun.file(filename).stream()) hash.update(chunk);
  return hash.digest('hex');
}

export async function artifactFiles(directory, prefix = '') {
  const result = [];
  for (const entry of (await readdir(directory, {withFileTypes: true})).sort((a, b) => a.name.localeCompare(b.name))) {
    if (!prefix && (entry.name === assetStoreName || entry.name === 'artifacts.json')) continue;
    if (/\.tmp-[a-f0-9-]{36}$/.test(entry.name)) continue;
    const name = prefix + entry.name;
    if (entry.isDirectory()) result.push(...await artifactFiles(path.join(directory, entry.name), name + '/'));
    else if (entry.isFile()) result.push(name);
  }
  return result;
}

export function assetBlobPath(directory, sha256) {
  if (!hashPattern.test(sha256)) throw Error('Invalid asset digest');
  return storePath(directory, 'blobs', sha256);
}

async function atomicWrite(filename, bytes) {
  const temporary = filename + '.tmp-' + crypto.randomUUID();
  try {
    await Bun.write(temporary, bytes);
    await rename(temporary, filename);
  } finally { await rm(temporary, {force: true}); }
}

export async function publishAssetBundle(directory, manifest) {
  await mkdir(storePath(directory, 'blobs'), {recursive: true});
  await mkdir(storePath(directory, 'versions'), {recursive: true});
  await mkdir(storePath(directory, 'resources'), {recursive: true});
  for (const name of await artifactFiles(directory)) {
    const temporary = storePath(directory, 'blobs', '.tmp-' + crypto.randomUUID());
    try {
      // A reflink/copy has its own inode: later producer writes cannot change a
      // published blob. Hash the snapshot, never the mutable producer pathname.
      await copyFile(path.join(directory, name), temporary, constants.COPYFILE_FICLONE);
      const sha256 = await digestFile(temporary);
      const bytes = Bun.file(temporary).size;
      const blob = assetBlobPath(directory, sha256);
      if (!await Bun.file(blob).exists()) await rename(temporary, blob);
      manifest.artifacts[name] = {bytes, sha256};
    } finally { await rm(temporary, {force: true}); }
  }
  const representation = ({bytes, sha256}) => ({bytes, sha256});
  for (const [name, artifact] of Object.entries(manifest.artifacts)) {
    const compressed = manifest.artifacts[name + '.gzip'];
    const resource = {
      name, type: Bun.file(name).type, identity: representation(artifact),
      ...(compressed ? {gzip: representation(compressed)} : {}),
    };
    const bytes = JSON.stringify(resource);
    const sha256 = new Bun.CryptoHasher('sha256').update(bytes).digest('hex');
    await atomicWrite(storePath(directory, 'resources', sha256 + '.json'), bytes + '\n');
    artifact.url = `/assets/resource/${sha256}/${name.split('/').map(encodeURIComponent).join('/')}`;
  }
  // Hash the complete manifest preimage before adding its self-reference.
  const sha256 = new Bun.CryptoHasher('sha256').update(JSON.stringify(manifest)).digest('hex');
  manifest.assetBundle = {sha256, prefix: assetBundlePrefix(sha256)};
  const bytes = JSON.stringify(manifest, null, 2) + '\n';
  // Publish all immutable bytes before switching the mutable current pointer.
  await atomicWrite(storePath(directory, 'versions', sha256 + '.json'), bytes);
  await atomicWrite(path.join(directory, 'artifacts.json'), bytes);
}

export async function readAssetBundle(directory, sha256) {
  if (!hashPattern.test(sha256)) return null;
  const file = Bun.file(storePath(directory, 'versions', sha256 + '.json'));
  if (!await file.exists()) return null;
  const manifest = await file.json();
  if (manifest.assetBundle?.sha256 !== sha256 || manifest.assetBundle.prefix !== assetBundlePrefix(sha256)) throw Error('Asset bundle identity mismatch');
  return {file, manifest};
}

export async function readAssetResource(directory, sha256) {
  if (!hashPattern.test(sha256)) return null;
  const file = Bun.file(storePath(directory, 'resources', sha256 + '.json'));
  return await file.exists() ? await file.json() : null;
}
