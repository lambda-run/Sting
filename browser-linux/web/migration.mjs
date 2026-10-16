// Only immutable, pre-runtime RAM is reusable. Mutable ext4 is always supplied
// separately, and the bootstrap consumes this launch's seed before opening it.
export function preparePrebootRuntime(config, message, manifest) {
  const requested = message.startupMode || 'auto';
  if (!['auto', 'cold', 'resume'].includes(requested)) throw Error('Invalid Linux startup mode');
  const args = [...config.arguments];
  const incoming = args.indexOf('-incoming');
  const enabled = manifest.runtime.prebootMigration?.enabled === true;
  if (incoming >= 0 && (!enabled || args[incoming + 1] !== 'file:/pack/vm.state')) {
    throw Error('Unrecognized or unpinned Linux checkpoint');
  }
  if (requested === 'resume' && incoming < 0) throw Error('This runtime has no native preboot checkpoint');
  if (enabled !== (incoming >= 0)) throw Error('Checkpoint manifest and QEMU startup arguments disagree');
  const mode = requested === 'cold' || incoming < 0 ? 'cold' : 'resume';
  if (mode === 'cold' && incoming >= 0) args.splice(incoming, 2);
  const generation = crypto.randomUUID();
  let generationDevice = false;
  for (let index = 0; index < args.length - 1; index++) {
    if (args[index] === '-device' && args[index + 1].startsWith('vmgenid,')) {
      args[index + 1] = 'vmgenid,guid=' + generation;
      generationDevice = true;
    }
  }
  if (!generationDevice) throw Error('Fresh VM generation device is required');
  config.arguments = args;
  const seed = crypto.getRandomValues(new Uint8Array(64));
  const runtimeId = crypto.randomUUID();
  return {
    mode,
    seed,
    info: 'env: STING_BROWSER_RUNTIME_ID=' + runtimeId + '\n'
      + 'env: STING_BROWSER_STARTUP_MODE=' + mode + '\n',
    release: 'STING_PREBOOT_RELEASE\n',
  };
}
