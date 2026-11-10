import {createMachine} from './machine.mjs';
import {hostMachine, saveMachine} from './machines.mjs';
const element = id => document.getElementById(id);
const diskPattern = /^sting-disk-[a-f0-9]{8}-[a-f0-9]{4}-[a-f0-9]{4}-[a-f0-9]{4}-[a-f0-9]{12}\.img$/;
const lockName = 'sting-browser-disk';
// `host` is the single source of truth for what the page may do next. `vm`,
// `action` and `snapshot` are the resources owned while in a given state.
let vm = null;
let action = null;
let snapshot = null;
let recoveryView = null;
const rejected = [];
const host = createMachine(hostMachine, {
  onTransition: record => { announce(record); controls(); },
  onReject: record => {
    rejected.push(record);
    if (rejected.length > 64) rejected.shift();
    console.debug('host: ignored ' + record.event + ' in ' + record.from);
  },
});
function announce(record) {
  document.body.dataset.state = record.to;
  window.dispatchEvent(new CustomEvent('sting:state', {detail: record}));
}
const status = message => { element('status').textContent = message; };
const saveNotes = {
  saving: 'Save owns the terminal and disk transaction until acknowledgement and guest thaw. Stop waits for it.',
  idle: 'Top-level Bash is idle. Save is available. A running VM can still make unsaved background writes after any snapshot.',
  foreground: 'Save requires an idle top-level Bash prompt. Finish, exit, or Ctrl-C the foreground command/login first; no save command is sent to its stdin.',
  stopped: 'The last committed disk is retained until an explicit discard. Recovery never automatically selects an uncommitted image.',
};
function controls() {
  const state = host.state;
  const running = !!vm;
  element('cancel').disabled = !host.in('foreground', 'idle');
  element('stop').disabled = !running && !host.in('starting') || host.in('stopping');
  element('save').disabled = !host.in('idle');
  for (const id of ['start', 'transport', 'auth-mode', 'callback-port', 'discard', 'recovery-open', 'recovery-refresh', 'recovery-use']) {
    element(id).disabled = !host.in('stopped');
  }
  const saveState = host.in('saving') ? 'saving' : host.in('idle') ? 'idle' : running ? 'foreground' : 'stopped';
  element('save-status').dataset.state = saveState;
  element('save-status').textContent = saveNotes[saveState];
  element('state').textContent = state + (snapshot ? ' · save ' + snapshot.machine.state : '');
}
function claim(kind, event) {
  if (action || !host.can(event)) return null;
  let finish;
  const operation = {kind, controller: new AbortController(), done: new Promise(resolve => { finish = resolve; }), finish: () => finish()};
  action = operation;
  host.send(event);
  return operation;
}
function release(operation, event) {
  if (action === operation) action = null;
  operation.finish();
  if (event) host.send(event);
  controls();
}
function checkSignal(signal) {
  if (signal.aborted) throw signal.reason || Error('Disk operation cancelled');
}
async function diskLock(operation, callback) {
  if (!navigator.storage?.getDirectory) throw Error('OPFS unavailable; use a secure Chromium origin');
  if (!navigator.locks?.request) throw Error('Origin-wide Web Locks are required for safe disk storage');
  const signal = operation.controller.signal;
  const timeout = setTimeout(() => operation.controller.abort(Error('Another tab owns the saved disk. Retry after its operation finishes.')), 30000);
  try {
    return await navigator.locks.request(lockName, {mode: 'exclusive', signal}, async () => {
      clearTimeout(timeout);
      checkSignal(signal);
      return callback(await navigator.storage.getDirectory());
    });
  } finally {
    clearTimeout(timeout);
  }
}
function recoveryError(message) {
  const error = Error(message);
  error.recovery = true;
  return error;
}
async function pointerState(directory) {
  let file;
  try { file = await (await directory.getFileHandle('sting-current.json')).getFile(); }
  catch (error) {
    if (error.name === 'NotFoundError') return {token: null, pointer: null, problem: null};
    throw error;
  }
  const token = await file.text();
  let pointer;
  try { pointer = JSON.parse(token); }
  catch { return {token, pointer: null, problem: 'Saved disk metadata is malformed JSON. Images have been preserved.'}; }
  if (pointer?.file === null && pointer.bytes === 0 && /^[a-f0-9-]{36}$/.test(pointer.generation || '')
      && typeof pointer.savedAt === 'string' && Number.isFinite(Date.parse(pointer.savedAt))) {
    return {token, pointer: null, problem: null};
  }
  if (!pointer || typeof pointer.file !== 'string' || !diskPattern.test(pointer.file) || !Number.isSafeInteger(pointer.bytes)
      || pointer.bytes < 2048 || typeof pointer.savedAt !== 'string' || !Number.isFinite(Date.parse(pointer.savedAt))) {
    return {token, pointer: null, problem: 'Saved disk metadata has an invalid image name, length, or timestamp. Images have been preserved.'};
  }
  return {token, pointer, problem: null};
}
function validateExt4(header, bytes) {
  if (header.byteLength < 1024) throw Error('Disk is too short to contain an ext4 superblock');
  const view = new DataView(header.buffer, header.byteOffset, header.byteLength);
  const logBlockSize = view.getUint32(0x18, true);
  if (view.getUint16(0x38, true) !== 0xef53 || logBlockSize > 6) throw Error('Disk has no valid ext4 superblock');
  const high = (view.getUint32(0x60, true) & 0x80) ? view.getUint32(0x150, true) : 0;
  const blocks = (BigInt(high) << 32n) | BigInt(view.getUint32(0x04, true));
  if (blocks * (1024n << BigInt(logBlockSize)) !== BigInt(bytes)) throw Error('Disk length does not match its ext4 filesystem size');
}
async function imageFile(directory, name, bytes) {
  const file = await (await directory.getFileHandle(name)).getFile();
  if (bytes !== undefined && file.size !== bytes) throw Error('Saved disk length does not match its committed metadata');
  validateExt4(new Uint8Array(await file.slice(1024, 2048).arrayBuffer()), file.size);
  return file;
}
async function committedDisk(directory) {
  const state = await pointerState(directory);
  if (state.problem) throw recoveryError(state.problem);
  if (!state.pointer) {
    for await (const [name] of directory.entries()) {
      if (name.startsWith('sting-disk-')) throw recoveryError('Saved disk metadata is missing, but disk images remain. Choose an image explicitly in recovery or discard them explicitly.');
    }
    return {...state, disk: null};
  }
  try { return {...state, disk: await imageFile(directory, state.pointer.file, state.pointer.bytes)}; }
  catch (error) { throw recoveryError('Committed disk cannot be restored: ' + error.message + '. All other images have been preserved.'); }
}
async function writeFile(directory, name, value, signal) {
  checkSignal(signal);
  const handle = await directory.getFileHandle(name, {create: true});
  checkSignal(signal);
  const stream = await handle.createWritable();
  const abort = () => { stream.abort(signal.reason).catch(() => {}); };
  signal.addEventListener('abort', abort, {once: true});
  try {
    checkSignal(signal);
    await stream.write(value);
    checkSignal(signal);
    // close() is the atomic commit point. Keep the lock until it settles, even on cancellation.
    await stream.close();
  } catch (error) {
    try { await stream.abort(); } catch { /* It may already be closed or aborted. */ }
    throw error;
  } finally {
    signal.removeEventListener('abort', abort);
  }
}
async function persistSnapshot(directory, transaction, bytes, previous) {
  const signal = transaction.operation.controller.signal;
  if (!(bytes instanceof ArrayBuffer) || bytes.byteLength < 2048) throw Error('Invalid frozen disk buffer');
  validateExt4(new Uint8Array(bytes, 1024, 1024), bytes.byteLength);
  const name = 'sting-disk-' + crypto.randomUUID() + '.img';
  let completeImage = false;
  try {
    await writeFile(directory, name, bytes, signal);
    await imageFile(directory, name, bytes.byteLength);
    completeImage = true;
    checkSignal(signal);
    const pointer = {file: name, bytes: bytes.byteLength, savedAt: new Date().toISOString()};
    const token = JSON.stringify(pointer);
    await writeFile(directory, 'sting-current.json', token, signal);
    transaction.machine.send('commit');
    transaction.owner.loadedToken = token;
    // Validate the committed pointer and image before deleting even the previous image.
    const committed = await committedDisk(directory);
    if (committed.token !== token) throw Error('Committed metadata changed unexpectedly; images retained for recovery');
    if (previous.pointer && previous.pointer.file !== name) {
      try { await directory.removeEntry(previous.pointer.file); }
      catch { /* The new commit is valid; retaining an old image is safe. */ }
    }
  } catch (error) {
    if (!completeImage) {
      try { await directory.removeEntry(name); } catch { /* Only this transaction owns this incomplete file. */ }
    }
    // A completed but uncommitted image is a recovery candidate, never auto-selected.
    throw error;
  }
}
function send(owner, type, fields = {}, transfer = []) {
  if (vm === owner) owner.frame.contentWindow?.postMessage({type, vmId: owner.id, ...fields}, location.origin, transfer);
}
function revokeSession(owner) {
  if (!owner?.session?.capability || owner.sessionRevoked) return;
  owner.sessionRevoked = true;
  void fetch('/session?vmId=' + encodeURIComponent(owner.id), {
    method: 'DELETE',
    headers: {Authorization: 'Bearer ' + owner.session.capability},
    keepalive: true,
  }).catch(() => { /* Disconnect and pending-grant expiry also revoke server ownership. */ });
}
// Tears down the frame. Callers own the host transition that follows.
function destroyVM(owner, message) {
  if (!owner || vm !== owner) return;
  revokeSession(owner);
  clearTimeout(owner.bootDeadline);
  const serial = owner.frame.contentWindow?.stingVM?.transcript()
    || owner.frame.contentDocument?.querySelector('.xterm-rows')?.innerText;
  owner.frame.remove();
  vm = null;
  if (serial) {
    const log = document.createElement('pre');
    log.setAttribute('role', 'log');
    log.textContent = serial;
    element('vm').replaceChildren(log);
  }
  status(message || 'Stopped. The last complete snapshot is retained; changes made by the running VM after it were not saved.');
}
function bounded(promise, milliseconds, message) {
  let timeout;
  return Promise.race([promise, new Promise((_, reject) => { timeout = setTimeout(() => reject(Error(message)), milliseconds); })])
    .finally(() => clearTimeout(timeout));
}
// The only path from a live VM back to `stopped`, whether the user clicked
// Stop, the guest reported a fatal error, or a save transaction failed.
async function stopVM(message) {
  if (!host.send('stop')) return;
  const owner = vm;
  const operation = action;
  if (operation) {
    if (operation.kind === 'starting') operation.controller.abort(Error('VM startup cancelled'));
    else status('Waiting for the owned disk transaction to finish and the guest to thaw before stopping…');
    await operation.done;
  }
  if (owner) destroyVM(owner, message);
  else if (message) status(message);
  host.send('done');
}
function shellState(owner, idle) {
  owner.idle = idle;
  host.send(idle ? 'idle' : 'busy');
}
element('start').onclick = async () => {
  const operation = claim('starting', 'start');
  if (!operation) return;
  const launch = {id: crypto.randomUUID(), session: null};
  operation.launch = launch;
  status('Booting Linux: preparing transport and inspecting saved ext4 state…');
  let owner;
  try {
    if (!crossOriginIsolated) throw Error('COOP/COEP isolation required');
    const startupMode = new URL(location.href).searchParams.get('startup') || 'auto';
    if (!['auto', 'cold', 'resume'].includes(startupMode)) throw Error('startup must be auto, cold, or resume');
    const transport = element('transport').value;
    const authMode = element('auth-mode').value;
    const callbackPort = element('callback-port').value;
    if ((authMode === 'host' || callbackPort) && transport !== 'relay') throw Error('Host auth and localhost callback forwarding require the explicitly selected host relay.');
    if (authMode === 'host' && callbackPort) throw Error('Callback forwarding is for guest-local login. Host-bridged login owns its listener on the host already.');
    let session;
    if (transport === 'relay') {
      const response = await fetch('/session?vmId=' + encodeURIComponent(launch.id), {signal: AbortSignal.any([operation.controller.signal, AbortSignal.timeout(30000)])});
      if (!response.ok) throw Error('Host session unavailable');
      launch.session = session = await response.json();
      if (session.vmId !== launch.id) throw Error('Host session belongs to another VM');
      checkSignal(operation.controller.signal);
    }
    const restored = await diskLock(operation, async directory => {
      const state = await committedDisk(directory);
      // Read under the origin lock so another tab cannot unlink an image being restored.
      return {...state, disk: state.disk ? await state.disk.arrayBuffer() : null};
    });
    checkSignal(operation.controller.signal);
    const frame = document.createElement('iframe');
    frame.title = 'Real Linux terminal';
    owner = Object.assign(launch, {frame, loadedToken: restored.token, ready: false, idle: false, bootAt: performance.now()});
    const shellNonce = crypto.randomUUID().replaceAll('-', '') + crypto.randomUUID().replaceAll('-', '');
    vm = owner;
    host.send('frame');
    frame.onload = () => {
      if (vm !== owner || owner.bootSent) return;
      owner.bootSent = true;
      send(owner, 'boot', {disk: restored.disk, transport, authMode, callbackPort, session, shellNonce, startupMode}, restored.disk ? [restored.disk] : []);
    };
    frame.src = 'vm.html';
    element('vm').replaceChildren(frame);
    element('recovery').hidden = true;
    const auth = authMode === 'host'
      ? 'Explicit host credential bridge selected; guest model and auth CLI use host AuthEngine.'
      : 'Bundled guest AuthEngine selected; credentials belong to this VM disk, not the host.';
    status((restored.disk ? 'Restoring ext4 disk and booting Linux… ' : 'Booting Linux with a new ext4 disk… ') + auth);
    owner.bootDeadline = setTimeout(() => {
      if (vm === owner) void stopVM('Linux boot deadline exceeded. Inspect the serial console before restarting.');
    }, 300000);
    release(operation);
  } catch (error) {
    revokeSession(launch);
    if (owner) destroyVM(owner, error.message);
    else status(error.message);
    // A stop requested during startup lands in `stopping`; stopVM finishes it.
    release(operation, host.in('starting') ? 'fail' : null);
    if (host.in('booting') && !vm) { host.send('stop'); host.send('done'); }
    if (error.recovery) {
      const inspection = claim('recovering', 'inspect');
      if (inspection) {
        try { await inspectRecovery(inspection); } catch (problem) { status(error.message + ' Recovery inspection failed: ' + problem.message); }
        finally { release(inspection, 'done'); }
      }
    }
  }
};
element('cancel').onclick = () => { if (host.in('foreground', 'idle')) send(vm, 'cancel'); };
element('save').onclick = async () => {
  if (!host.in('idle')) { status(saveNotes.foreground); return; }
  const owner = vm;
  const operation = claim('saving', 'save');
  if (!operation) return;
  let deliver, finish;
  const transaction = {id: crypto.randomUUID(), owner, operation, machine: createMachine(saveMachine, {onTransition: controls}),
    data: new Promise(resolve => { deliver = resolve; }), result: new Promise(resolve => { finish = resolve; }), deliver, finish};
  snapshot = transaction;
  const save = transaction.machine;
  const committed = () => save.history().some(record => record.event === 'commit');
  controls();
  let failure;
  try {
    status('Waiting for origin-wide disk ownership before requesting a safe guest freeze…');
    await diskLock(operation, async directory => {
      save.send('lock');
      const previous = await committedDisk(directory);
      if (previous.token !== owner.loadedToken) throw Error('Another tab changed the committed disk since this VM loaded. Stop and restore the newer disk, or explicitly recover/discard it; this VM will not overwrite it.');
      if (vm !== owner || !owner.idle) throw Error('Bash is no longer idle. Finish or Ctrl-C the foreground command/login, then retry Save.');
      save.send('request');
      status('Freezing guest ext4 at the observed top-level Bash prompt…');
      send(owner, 'save', {requestId: transaction.id});
      try {
        const captured = await bounded(transaction.data, 70000, 'Guest snapshot request deadline exceeded');
        if (captured.error) throw Error(captured.error);
        checkSignal(operation.controller.signal);
        save.send('capture');
        status('Writing frozen ext4 image, then atomically committing its OPFS pointer…');
        const writeDeadline = setTimeout(() => operation.controller.abort(Error('Snapshot write deadline exceeded; prior images retained')), 85000);
        try { await persistSnapshot(directory, transaction, captured.bytes, previous); }
        finally { clearTimeout(writeDeadline); }
        save.send('ack');
        send(owner, 'snapshot-ack', {requestId: transaction.id, ok: true});
      } catch (error) {
        failure = error;
        save.send('fail');
        send(owner, 'snapshot-abort', {requestId: transaction.id, message: error.message});
      }
      try {
        const result = await bounded(transaction.result, 25000, 'Guest thaw confirmation deadline exceeded');
        save.send('thawed');
        if (result.fatal) void stopVM(result.message);
        if (!result.ok) failure ||= Error(result.message);
      } catch (error) {
        failure ||= error;
        save.send('fail');
        void stopVM(error.message + '. VM stopped; committed images retained.');
      }
      if (failure) throw failure;
    });
    if (host.in('saving')) status('Frozen ext4 disk saved atomically to OPFS; guest resumed. The running VM can make further unsaved background writes.');
  } catch (error) {
    if (save.can('fail')) save.send('fail');
    if (host.in('saving')) status(committed()
      ? 'Disk snapshot committed, but the save/resume operation reported a failure: ' + error.message
      : 'Save failed; existing committed disk and recovery candidates retained: ' + error.message);
  } finally {
    if (snapshot === transaction) snapshot = null;
    release(operation, 'saved');
    // Replay the shell state observed while the transaction owned the terminal.
    if (vm === owner && owner.idle) host.send('idle');
  }
};
element('stop').onclick = () => { void stopVM(); };
async function inspectRecovery(operation) {
  const view = await diskLock(operation, async directory => {
    const state = await pointerState(directory);
    const candidates = [];
    let problem = state.problem;
    if (state.pointer && !problem) {
      try { await imageFile(directory, state.pointer.file, state.pointer.bytes); }
      catch (error) { problem = 'Committed disk is unavailable: ' + error.message; }
    }
    for await (const [name, handle] of directory.entries()) {
      if (!name.startsWith('sting-disk-')) continue;
      const candidate = {name, valid: false};
      try {
        if (handle.kind !== 'file' || !diskPattern.test(name)) throw Error('Unrecognized image filename');
        const file = await imageFile(directory, name);
        Object.assign(candidate, {valid: true, bytes: file.size, modified: file.lastModified});
      } catch (error) { candidate.problem = error.message; }
      candidates.push(candidate);
    }
    return {token: state.token, pointer: state.pointer, problem, candidates};
  });
  recoveryView = view;
  const select = element('recovery-images');
  select.replaceChildren(new Option('Choose an image explicitly; none is selected automatically', ''));
  for (const candidate of view.candidates) {
    const label = candidate.valid
      ? candidate.name + ' · ' + candidate.bytes + ' bytes · ' + new Date(candidate.modified).toISOString() + (view.pointer?.file === candidate.name ? ' · metadata target' : ' · uncommitted/recovery candidate')
      : candidate.name + ' · unavailable: ' + candidate.problem;
    const option = new Option(label, candidate.name);
    option.disabled = !candidate.valid;
    select.add(option);
  }
  element('recovery-note').textContent = (view.problem || (view.pointer ? 'Committed image and metadata are structurally valid.' : view.candidates.length ? 'Metadata is missing; candidate images were preserved.' : 'No saved disk images exist.'))
    + ' Recovery checks ext4 header and byte length, not filesystem consistency. Selecting an image is explicit and keeps other images. Retry only re-reads storage; it deletes nothing.';
  element('recovery').hidden = false;
}
async function openRecovery() {
  const operation = claim('recovering', 'inspect');
  if (!operation) return;
  try { await inspectRecovery(operation); }
  catch (error) { status('Recovery inspection failed; no images removed: ' + error.message); }
  finally { release(operation, 'done'); }
}
element('recovery-open').onclick = openRecovery;
element('recovery-refresh').onclick = openRecovery;
element('recovery-use').onclick = async () => {
  if (!recoveryView) return;
  const name = element('recovery-images').value;
  if (!recoveryView.candidates.some(candidate => candidate.name === name && candidate.valid)) { status('Choose a structurally valid recovery image first.'); return; }
  const operation = claim('recovering', 'inspect');
  if (!operation) return;
  try {
    if (!confirm('Use ' + name + ' as the committed disk? It may contain uncommitted guest state. This replaces only the metadata pointer; all images are retained.')) return;
    await diskLock(operation, async directory => {
      const state = await pointerState(directory);
      if (state.token !== recoveryView.token) throw Error('Another tab changed the metadata. Retry inspection before choosing an image.');
      const file = await imageFile(directory, name);
      await writeFile(directory, 'sting-current.json', JSON.stringify({file: name, bytes: file.size, savedAt: new Date().toISOString()}), operation.controller.signal);
    });
    await inspectRecovery(operation);
    status('Selected recovery image committed explicitly. Boot / restore will use it; other images were retained.');
  } catch (error) { status('Recovery failed; images retained: ' + error.message); }
  finally { release(operation, 'done'); }
};
element('discard').onclick = async () => {
  const operation = claim('discarding', 'discard');
  if (!operation) { status('Stop the VM and wait for its disk transaction before discarding saved disks.'); return; }
  try {
    const discarded = await diskLock(operation, async directory => {
      if (!confirm('Permanently delete every saved VM disk and recovery candidate for this browser origin, including guest credentials and files? This cannot be undone. Other running tabs will not be allowed to overwrite a newer disk silently.')) return false;
      // The origin lock stays held throughout confirmation and explicit deletion.
      // A unique empty-generation tombstone prevents stale blank VMs passing an ABA check.
      await writeFile(directory, 'sting-current.json', JSON.stringify({
        file: null, bytes: 0, savedAt: new Date().toISOString(), generation: crypto.randomUUID(),
      }), operation.controller.signal);
      for await (const [name] of directory.entries()) {
        if (name.startsWith('sting-disk-')) await directory.removeEntry(name);
      }
      return true;
    });
    if (discarded) {
      recoveryView = null;
      element('recovery').hidden = true;
      status('All saved disks and recovery candidates discarded explicitly. Next boot creates a clean writable overlay.');
    }
  } catch (error) { status('Discard failed or was partial: ' + error.message + '. Inspect recovery before booting.'); }
  finally { release(operation, 'done'); }
};
window.addEventListener('message', event => {
  const owner = vm;
  if (!owner || event.origin !== location.origin || event.source !== owner.frame.contentWindow) return;
  const message = event.data;
  if (!message || message.vmId !== owner.id) return;
  if (message.type === 'shell-state') {
    shellState(owner, message.idle === true);
  } else if (message.type === 'activity') {
    shellState(owner, false);
  } else if (message.type === 'startup') {
    owner.startupMode = message.mode;
    if (host.send('startup') === 'booting') status((message.mode === 'resume' ? 'Resuming immutable native Linux preboot' : 'Cold-booting Linux')
      + '; writable ext4 and this runtime’s entropy, clock and transport are bound independently…');
  } else if (message.type === 'ready') {
    clearTimeout(owner.bootDeadline);
    owner.ready = true;
    if (host.send('ready') !== 'foreground') return;
    if (owner.idle) host.send('idle');
    const resumed = /(?:^| )startup=resume(?: |$)/.test(message.detail);
    status((resumed ? 'Native-preboot Linux resumed.' : 'Cold-booted Linux ready.')
      + ' Interactive terminal and Ctrl-C are live; Save becomes available only at an observed idle top-level Bash prompt.');
    element('metrics').textContent = (resumed ? 'Resume-to-Bash ' : 'Cold-boot-to-Bash ')
      + ((performance.now() - owner.bootAt) / 1000).toFixed(3) + ' s (this run; includes browser setup); ' + message.detail;
  } else if (['snapshot', 'snapshot-result', 'snapshot-cancelled'].includes(message.type)) {
    const transaction = snapshot;
    if (!transaction || transaction.owner !== owner || message.requestId !== transaction.id || !transaction.machine.in('requested', 'writing', 'committed', 'thawing', 'aborting')) return;
    if (message.type === 'snapshot') {
      if (transaction.received) return;
      transaction.received = true;
      transaction.deliver({bytes: message.bytes});
    } else if (message.type === 'snapshot-cancelled') {
      transaction.operation.controller.abort(Error(message.message));
      transaction.deliver({error: message.message});
    } else {
      if (!message.ok) transaction.operation.controller.abort(Error(message.message));
      transaction.deliver({error: message.message || 'Snapshot ended before a disk copy was received'});
      transaction.finish(message);
    }
  } else if (message.type === 'network-error') status(message.message);
  else if (message.type === 'error') {
    if (snapshot?.owner === owner) {
      snapshot.operation.controller.abort(Error(message.message));
      snapshot.deliver({error: message.message});
      snapshot.finish({ok: false, fatal: true, message: message.message});
    } else void stopVM(message.message);
  }
});
window.addEventListener('beforeunload', event => {
  if (!host.in('stopped')) {
    event.preventDefault();
    event.returnValue = 'The running VM may have unsaved background writes. An active save must finish before leaving.';
  }
});
window.addEventListener('pagehide', () => {
  revokeSession(action?.launch);
  action?.controller.abort(Error('Page closed during disk operation'));
  if (vm) {
    revokeSession(vm);
    clearTimeout(vm.bootDeadline);
    vm.frame.remove();
    vm = null;
  }
});
// Read-only view for proof runners and agents: which state the page is in,
// how it got there, and which guest messages were ignored as out of order.
globalThis.stingHost = Object.freeze({
  state: () => host.state,
  history: () => host.history(),
  rejected: () => rejected.slice(),
  save: () => snapshot ? {id: snapshot.id, state: snapshot.machine.state, history: snapshot.machine.history()} : null,
  vm: () => vm ? {id: vm.id, ready: vm.ready, idle: vm.idle, startupMode: vm.startupMode ?? null} : null,
});
document.body.dataset.state = host.state;
controls();
