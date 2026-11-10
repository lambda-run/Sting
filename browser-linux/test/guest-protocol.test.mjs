import {describe, expect, test} from 'bun:test';
import {createGuestProtocol} from '../web/guest-protocol.mjs';

const nonce = 'a'.repeat(64);
const requestId = '12345678-1234-1234-1234-123456789abc';
const osc = (...fields) => '\x1b]777;' + fields.join(';') + '\x07';

function harness({begun = true, disk = new Uint8Array(4096)} = {}) {
  const typed = [];
  const notified = [];
  const posted = [];
  const timers = new Map();
  let nextTimer = 1;
  let stdinDisabled = false;
  const io = {
    nonce: () => nonce,
    begun: () => begun,
    controlInput: text => typed.push(text),
    notify: (type, fields) => notified.push({type, ...fields}),
    readDisk: async () => disk,
    postSnapshot: (id, bytes) => posted.push({id, bytes}),
    setStdinDisabled: value => { stdinDisabled = value; },
    setTimeout: (callback, delay) => { const id = nextTimer++; timers.set(id, {callback, delay}); return id; },
    clearTimeout: id => timers.delete(id),
  };
  const protocol = createGuestProtocol(io);
  const fire = () => { for (const [id, timer] of [...timers]) { timers.delete(id); timer.callback(); } };
  return {protocol, typed, notified, posted, timers, fire, stdin: () => stdinDisabled, prompt: sequence => protocol.feed(osc('sting-shell-idle', nonce, sequence))};
}
const flush = () => new Promise(resolve => setTimeout(resolve, 0));

describe('shell idleness', () => {
  test('prompt sequence numbers only ever advance', () => {
    const h = harness();
    h.prompt(1);
    expect(h.protocol.shellIdle).toBe(true);
    expect(h.notified).toEqual([{type: 'shell-state', idle: true}]);
    h.protocol.feed(osc('sting-shell-busy', nonce));
    expect(h.protocol.shellIdle).toBe(false);
    h.prompt(1);
    expect(h.protocol.shellIdle).toBe(false);
    h.prompt(2);
    expect(h.protocol.shellIdle).toBe(true);
  });
  test('controls with a foreign nonce and split OSC chunks are handled', () => {
    const h = harness();
    h.protocol.feed(osc('sting-shell-idle', 'b'.repeat(64), 1));
    expect(h.protocol.shellIdle).toBe(false);
    const sequence = osc('sting-shell-idle', nonce, 1);
    h.protocol.feed(sequence.slice(0, 20));
    h.protocol.feed(sequence.slice(20));
    expect(h.protocol.shellIdle).toBe(true);
  });
});

describe('snapshot handshake', () => {
  test('refuses a request unless Bash is idle and ready', () => {
    const h = harness();
    expect(h.protocol.request(requestId)).toBe(false);
    expect(h.notified.at(-1)).toMatchObject({type: 'snapshot-result', requestId, ok: false, fatal: false});
    expect(h.protocol.request('not-a-request')).toBe(false);
    expect(h.protocol.snapshot.state).toBe('idle');
  });
  test('freeze, copy, acknowledge, thaw', async () => {
    const h = harness();
    h.prompt(1);
    expect(h.protocol.request(requestId)).toBe(true);
    expect(h.protocol.snapshot.state).toBe('requested');
    expect(h.stdin()).toBe(true);
    expect(h.typed.at(-1)).toContain('sting-browser-save ' + requestId);
    expect(h.notified.at(-1)).toEqual({type: 'shell-state', idle: false});
    h.protocol.feed(osc('sting-disk-frozen', nonce, requestId));
    expect(h.protocol.snapshot.state).toBe('frozen');
    expect(h.protocol.frozen).toBe(true);
    await flush();
    expect(h.posted).toHaveLength(1);
    expect(h.posted[0].id).toBe(requestId);
    expect(h.protocol.acknowledge(true)).toBe(true);
    expect(h.protocol.snapshot.state).toBe('thawing');
    expect(h.typed.at(-1)).toBe('STING_SNAPSHOT_OK ' + nonce + ' ' + requestId + '\r');
    h.protocol.feed(osc('sting-disk-thawed', nonce, requestId, 'ok'));
    expect(h.protocol.snapshot.state).toBe('idle');
    expect(h.stdin()).toBe(false);
    expect(h.notified.at(-1)).toEqual({type: 'snapshot-result', requestId, ok: true, message: 'Guest resumed.', fatal: false});
    expect(h.timers.size).toBe(0);
  });
  test('host abort while frozen types the negative acknowledgement', () => {
    const h = harness();
    h.prompt(1);
    h.protocol.request(requestId);
    h.protocol.feed(osc('sting-disk-frozen', nonce, requestId));
    expect(h.protocol.abort('Write failed')).toBe(true);
    expect(h.protocol.snapshot.state).toBe('thawing');
    expect(h.typed.at(-1)).toBe('STING_SNAPSHOT_FAILED ' + nonce + ' ' + requestId + '\r');
    expect(h.notified.at(-1)).toEqual({type: 'snapshot-cancelled', requestId, message: 'Write failed'});
    h.protocol.feed(osc('sting-disk-thawed', nonce, requestId, 'failed'));
    expect(h.notified.at(-1)).toMatchObject({type: 'snapshot-result', ok: false, message: 'Write failed', fatal: false});
  });
  test('abort before freeze interrupts the helper; a late freeze is still answered', () => {
    const h = harness();
    h.prompt(1);
    h.protocol.request(requestId);
    h.protocol.abort('Lost the disk lock');
    expect(h.protocol.snapshot.state).toBe('aborting');
    expect(h.typed.at(-1)).toBe('\x03');
    h.protocol.feed(osc('sting-disk-frozen', nonce, requestId));
    expect(h.protocol.snapshot.state).toBe('thawing');
    expect(h.typed.at(-1)).toBe('STING_SNAPSHOT_FAILED ' + nonce + ' ' + requestId + '\r');
  });
  test('abort before freeze followed by the prompt finishes without a disk copy', () => {
    const h = harness();
    h.prompt(1);
    h.protocol.request(requestId);
    h.protocol.abort('Cancelled');
    h.prompt(2);
    expect(h.protocol.snapshot.state).toBe('idle');
    expect(h.protocol.shellIdle).toBe(true);
    expect(h.notified.at(-1)).toEqual({type: 'shell-state', idle: true});
    expect(h.notified.at(-2)).toMatchObject({type: 'snapshot-result', ok: false, message: 'Cancelled'});
  });
  test('helper returning without freezing fails the request', () => {
    const h = harness();
    h.prompt(1);
    h.protocol.request(requestId);
    h.prompt(2);
    expect(h.notified.at(-2)).toMatchObject({type: 'snapshot-result', ok: false, message: 'Snapshot helper returned without freezing the disk.'});
    expect(h.protocol.snapshot.state).toBe('idle');
  });
  test('freeze deadline aborts; thaw deadline is fatal', () => {
    const h = harness();
    h.prompt(1);
    h.protocol.request(requestId);
    h.fire();
    expect(h.protocol.snapshot.state).toBe('aborting');
    expect(h.notified.at(-1)).toMatchObject({type: 'snapshot-cancelled', message: 'Guest freeze deadline exceeded.'});
    h.fire();
    expect(h.protocol.snapshot.state).toBe('idle');
    expect(h.notified.at(-1)).toMatchObject({type: 'snapshot-result', ok: false, fatal: true});
  });
  test('thaw failure is fatal and duplicate requests are ignored', () => {
    const h = harness();
    h.prompt(1);
    h.protocol.request(requestId);
    expect(h.protocol.request(requestId)).toBe(false);
    h.protocol.feed(osc('sting-disk-frozen', nonce, requestId));
    h.protocol.acknowledge(true);
    h.protocol.feed(osc('sting-disk-thaw-failed', nonce, requestId));
    expect(h.notified.at(-1)).toMatchObject({type: 'snapshot-result', ok: false, fatal: true});
    expect(h.protocol.busy).toBe(false);
  });
  test('acknowledgement is only accepted while frozen', () => {
    const h = harness();
    expect(h.protocol.acknowledge(true)).toBe(false);
    h.prompt(1);
    h.protocol.request(requestId);
    expect(h.protocol.acknowledge(true)).toBe(false);
    expect(h.protocol.snapshot.state).toBe('requested');
  });
});
