// The pinned SDK's file-packager metadata describes byte ranges, not a second
// filesystem. Native WasmFS adopts each immutable file before QEMU starts.
export function artifactURL(name, manifest) {
  const artifact = manifest.artifacts[name];
  if (!artifact?.url) throw Error('Runtime artifact has no immutable URL: ' + name);
  return new URL(artifact.url, import.meta.url).href;
}

export async function fetchArtifact(name, manifest, signal) {
  const expected = manifest.artifacts[name];
  if (!expected) throw Error('Runtime artifact is not in this version: ' + name);
  const response = await fetch(artifactURL(name, manifest), {signal});
  if (!response.ok) throw Error('Runtime artifact unavailable: ' + name);
  const bytes = new Uint8Array(await response.arrayBuffer());
  if (bytes.byteLength !== expected.bytes) throw Error('Runtime artifact length mismatch: ' + name);
  return bytes;
}

export async function loadRuntimePackages(mode, manifest, signal) {
  const names = mode === 'resume' ? ['qemu-base', 'qemu-checkpoint'] : ['qemu-base'];
  return Promise.all(names.map(async name => {
    const [metadataBytes, bytes] = await Promise.all([
      fetchArtifact(name + '.json', manifest, signal),
      fetchArtifact(name + '.data', manifest, signal),
    ]);
    const metadata = JSON.parse(new TextDecoder().decode(metadataBytes));
    if (metadata.remote_package_size !== bytes.length || !Array.isArray(metadata.files)) {
      throw Error('Runtime package metadata mismatch: ' + name);
    }
    let end = 0;
    for (const file of metadata.files) {
      if (!/^\/pack\/[^/]+$/.test(file.filename) || !Number.isInteger(file.start)
          || !Number.isInteger(file.end) || file.start !== end
          || file.end < file.start || file.end > bytes.length) {
        throw Error('Invalid runtime package range: ' + name);
      }
      end = file.end;
    }
    if (end !== bytes.length) throw Error('Incomplete runtime package: ' + name);
    return {files: metadata.files, bytes};
  }));
}

export function installRuntimePackages(module, packages) {
  module.stingFS.mkdir('/pack');
  for (const {files, bytes} of packages) {
    for (const file of files) {
      module.stingFS.writeFile(file.filename, bytes.subarray(file.start, file.end),
        {immutable: true, mode: 0o444});
    }
  }
  packages.length = 0;
}
