// Guest side of the shell-idle and snapshot protocol, independent of xterm,
// QEMU and the DOM so the same code runs in vm.html and in `bun test`.
//
// Controls arrive from Bash as OSC 777 sequences `\x1b]777;name;nonce;...\x07`
// (see guest/boot and guest/save). Requests arrive from app.mjs as messages.
import {createMachine} from './machine.mjs';
import {guestSnapshotMachine} from './machines.mjs';

const requestPattern = /^[a-f0-9]{8}-[a-f0-9]{4}-[a-f0-9]{4}-[a-f0-9]{4}-[a-f0-9]{12}$/;
export const deadlines = {freeze: 45000, acknowledge: 100000, thaw: 20000};

// io: {nonce(), begun(), controlInput(text), notify(type, fields), readDisk(),
//      postSnapshot(requestId, bytes), setStdinDisabled(disabled), setTimeout, clearTimeout}
export function createGuestProtocol(io) {
  const timers = {set: io.setTimeout ?? globalThis.setTimeout.bind(globalThis), clear: io.clearTimeout ?? globalThis.clearTimeout.bind(globalThis)};
  let shellIdle = false;
  let promptSequence = 0;
  let controlText = '';
  let operation = null;
  const snapshot = createMachine(guestSnapshotMachine, {
    onTransition: record => io.onTransition?.(record),
    onReject: record => io.onReject?.(record),
  });
  function setShellIdle(idle) {
    if (shellIdle === idle) return;
    shellIdle = idle;
    io.notify('shell-state', {idle});
  }
  function finish(ok, message, fatal = false) {
    const current = operation;
    timers.clear(current.deadline);
    operation = null;
    io.setStdinDisabled(false);
    setShellIdle(false);
    io.notify('snapshot-result', {requestId: current.id, ok, message, fatal});
  }
  function thawDeadline() {
    const current = operation;
    timers.clear(current.deadline);
    current.deadline = timers.set(() => {
      if (operation === current && snapshot.send('deadline')) finish(false, 'Guest did not confirm thaw; stop and restore the last committed disk.', true);
    }, deadlines.thaw);
  }
  function typeAcknowledgement(ok) {
    thawDeadline();
    io.controlInput((ok ? 'STING_SNAPSHOT_OK ' : 'STING_SNAPSHOT_FAILED ') + io.nonce() + ' ' + operation.id + '\r');
  }
  function request(requestId) {
    if (!requestPattern.test(requestId || '')) return false;
    if (operation?.id === requestId) return false; // Duplicate delivery cannot finish its still-owned request.
    if (!io.begun() || !shellIdle || !snapshot.can('request')) {
      io.notify('snapshot-result', {requestId, ok: false, fatal: false,
        message: 'Save requires an idle top-level Bash prompt. Finish or Ctrl-C the foreground command first.'});
      return false;
    }
    const current = operation = {id: requestId, failure: null, deadline: null};
    snapshot.send('request');
    setShellIdle(false);
    io.setStdinDisabled(true);
    current.deadline = timers.set(() => { if (operation === current) abort('Guest freeze deadline exceeded.', 'deadline'); }, deadlines.freeze);
    io.controlInput('STING_BROWSER_PROMPT_NONCE="$STING_BROWSER_PROMPT_NONCE" sting-browser-save ' + requestId + '\r');
    return true;
  }
  function acknowledge(ok) {
    if (!operation || !snapshot.in('frozen')) return false;
    snapshot.send('ack');
    typeAcknowledgement(ok);
    return true;
  }
  function abort(message, event = 'abort') {
    if (!operation) return false;
    const before = snapshot.state;
    if (!snapshot.send(event)) return false;
    operation.failure = message;
    io.notify('snapshot-cancelled', {requestId: operation.id, message});
    if (before === 'frozen') typeAcknowledgement(false);
    else {
      // The helper has not frozen yet: interrupt it and wait for its prompt or a late freeze.
      thawDeadline();
      io.controlInput('\x03');
    }
    return true;
  }
  function control(payload) {
    const fields = payload.split(';');
    if (fields[1] !== io.nonce()) return;
    const current = operation;
    if (fields[0] === 'sting-shell-busy') setShellIdle(false);
    else if (fields[0] === 'sting-shell-idle') {
      const sequence = Number(fields[2]);
      if (!Number.isSafeInteger(sequence) || sequence <= promptSequence) return;
      promptSequence = sequence;
      if (current) {
        if (snapshot.send('prompt')) {
          finish(false, current.failure || 'Snapshot helper returned without freezing the disk.');
          setShellIdle(true);
        }
      } else setShellIdle(true);
    } else if (current && fields[2] === current.id) {
      if (fields[0] === 'sting-disk-frozen') {
        const before = snapshot.state;
        if (!snapshot.send('frozen')) return;
        if (before === 'aborting') { typeAcknowledgement(false); return; }
        timers.clear(current.deadline);
        current.deadline = timers.set(() => { if (operation === current) abort('Host snapshot acknowledgement deadline exceeded.', 'deadline'); }, deadlines.acknowledge);
        queueMicrotask(async () => {
          if (operation !== current || !snapshot.in('frozen')) return;
          try {
            // Native WasmFS makes one frozen-disk copy into a transferable buffer.
            const disk = await io.readDisk();
            if (operation !== current || !snapshot.in('frozen')) return;
            io.postSnapshot(current.id, disk.buffer);
          } catch (error) {
            abort('Frozen disk copy failed: ' + error.message);
          }
        });
      } else if (fields[0] === 'sting-disk-thawed') {
        if (snapshot.send('thawed')) finish(fields[3] === 'ok' && !current.failure,
          current.failure || (fields[3] === 'ok' ? 'Guest resumed.' : 'Guest resumed without a committed acknowledgement.'));
      } else if (fields[0] === 'sting-disk-thaw-failed') {
        if (snapshot.send('thaw-failed')) finish(false, 'Guest filesystem or swap could not resume safely.', true);
      }
    }
  }
  function feed(text) {
    controlText = (controlText + text).slice(-8192);
    for (;;) {
      const start = controlText.indexOf('\x1b]777;');
      if (start < 0) {
        controlText = controlText.slice(-6);
        return;
      }
      const end = controlText.indexOf('\x07', start);
      if (end < 0) {
        controlText = controlText.slice(start);
        return;
      }
      const payload = controlText.slice(start + 6, end);
      controlText = controlText.slice(end + 1);
      control(payload);
    }
  }
  function dispose() { if (operation) timers.clear(operation.deadline); }
  return {
    snapshot,
    request, acknowledge, abort, control, feed, dispose,
    userInput: () => setShellIdle(false),
    get frozen() { return snapshot.in('frozen', 'thawing'); },
    get busy() { return operation !== null; },
    get shellIdle() { return shellIdle; },
    get requestId() { return operation?.id ?? null; },
  };
}
