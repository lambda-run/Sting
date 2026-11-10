import {describe, expect, test} from 'bun:test';
import {createMachine, defineMachine, isFinal, mermaid} from '../web/machine.mjs';
import {authMachine, guestMachine, guestSnapshotMachine, hostMachine, machines, saveMachine} from '../web/machines.mjs';

describe('defineMachine', () => {
  test('rejects unknown targets, unknown initial states and unreachable states', () => {
    expect(() => defineMachine({name: 'x', initial: 'a', states: {a: {on: {go: 'b'}}}})).toThrow(/unknown target/);
    expect(() => defineMachine({name: 'x', initial: 'z', states: {a: {}}})).toThrow(/initial state/);
    expect(() => defineMachine({name: 'x', initial: 'a', states: {a: {}, b: {}}})).toThrow(/unreachable/);
  });
  test('every shipped table is well formed and names its final states', () => {
    for (const definition of machines) {
      for (const [state, record] of Object.entries(definition.states)) {
        if (!Object.keys(record.on || {}).length) expect({machine: definition.name, state, final: record.final}).toEqual({machine: definition.name, state, final: true});
        if (record.final) expect(Object.keys(record.on || {})).toHaveLength(0);
      }
    }
  });
});

describe('createMachine', () => {
  test('legal events move, illegal events are reported and leave the state alone', () => {
    const rejected = [];
    const seen = [];
    const machine = createMachine(hostMachine, {onReject: r => rejected.push(r), onTransition: r => seen.push(r.to)});
    expect(machine.state).toBe('stopped');
    expect(machine.send('ready')).toBeNull();
    expect(machine.state).toBe('stopped');
    expect(rejected.map(r => r.event)).toEqual(['ready']);
    expect(machine.send('start')).toBe('starting');
    expect(machine.send('frame')).toBe('booting');
    expect(machine.can('ready')).toBe(true);
    expect(seen).toEqual(['starting', 'booting']);
    expect(machine.history().map(r => r.event)).toEqual(['start', 'frame']);
  });
  test('mermaid renders every transition and marks final states', () => {
    const diagram = mermaid(saveMachine);
    expect(diagram).toContain('stateDiagram-v2');
    expect(diagram).toContain('[*] --> pending');
    expect(diagram).toContain('writing --> committed: commit');
    expect(diagram).toContain('done --> [*]');
    expect(isFinal(saveMachine, 'failed')).toBe(true);
    expect(isFinal(saveMachine, 'thawing')).toBe(false);
  });
});

describe('host lifecycle table', () => {
  const run = events => {
    const machine = createMachine(hostMachine);
    for (const event of events) machine.send(event);
    return machine.state;
  };
  test('boot, idle prompt, save, resume, stop', () => {
    expect(run(['start', 'frame', 'startup', 'ready'])).toBe('foreground');
    expect(run(['start', 'frame', 'ready', 'idle'])).toBe('idle');
    expect(run(['start', 'frame', 'ready', 'idle', 'save'])).toBe('saving');
    expect(run(['start', 'frame', 'ready', 'idle', 'save', 'saved', 'idle'])).toBe('idle');
    expect(run(['start', 'frame', 'ready', 'idle', 'save', 'stop', 'saved', 'done'])).toBe('stopped');
  });
  test('Save is only legal at an observed idle prompt', () => {
    for (const state of Object.keys(hostMachine.states)) {
      expect(Object.hasOwn(hostMachine.states[state].on || {}, 'save')).toBe(state === 'idle');
    }
  });
  test('stop is legal from every live state and startup can be cancelled', () => {
    for (const state of ['starting', 'booting', 'foreground', 'idle', 'saving']) expect(hostMachine.states[state].on.stop).toBe('stopping');
    expect(run(['start', 'stop', 'done'])).toBe('stopped');
    expect(run(['start', 'fail'])).toBe('stopped');
  });
  test('disk-only operations block each other and booting', () => {
    const machine = createMachine(hostMachine);
    machine.send('inspect');
    expect(machine.can('start')).toBe(false);
    expect(machine.can('discard')).toBe(false);
    machine.send('done');
    expect(machine.can('start')).toBe(true);
  });
  test('a late shell signal while stopping never reopens the VM', () => {
    expect(run(['start', 'frame', 'ready', 'stop', 'idle', 'busy', 'ready', 'done'])).toBe('stopped');
  });
});

describe('save transaction table', () => {
  const run = events => {
    const machine = createMachine(saveMachine);
    for (const event of events) machine.send(event);
    return machine;
  };
  test('happy path commits before acknowledging', () => {
    const machine = run(['lock', 'request', 'capture', 'commit', 'ack', 'thawed']);
    expect(machine.state).toBe('done');
    expect(machine.history().map(r => r.event).indexOf('commit')).toBeLessThan(machine.history().map(r => r.event).indexOf('ack'));
  });
  test('failure after the request always passes through the negative acknowledgement', () => {
    for (const prefix of [['lock', 'request'], ['lock', 'request', 'capture'], ['lock', 'request', 'capture', 'commit']]) {
      const machine = run([...prefix, 'fail']);
      expect(machine.state).toBe('aborting');
      machine.send('thawed');
      expect(machine.state).toBe('failed');
    }
  });
  test('failure before the request needs no guest round trip', () => {
    expect(run(['fail']).state).toBe('failed');
    expect(run(['lock', 'fail']).state).toBe('failed');
  });
});

describe('guest tables', () => {
  test('frame lifecycle accepts readiness from loading or starting and is final after stop', () => {
    const machine = createMachine(guestMachine);
    expect(machine.send('boot')).toBe('loading');
    expect(machine.send('loaded')).toBe('starting');
    expect(machine.send('ready')).toBe('ready');
    expect(machine.send('stop')).toBe('stopped');
    expect(machine.send('fail')).toBeNull();
  });
  test('snapshot protocol: freeze, acknowledge, thaw', () => {
    const machine = createMachine(guestSnapshotMachine);
    for (const [event, state] of [['request', 'requested'], ['frozen', 'frozen'], ['ack', 'thawing'], ['thawed', 'idle']]) expect(machine.send(event)).toBe(state);
  });
  test('snapshot protocol: abort before freeze waits for the prompt or a late freeze', () => {
    const early = createMachine(guestSnapshotMachine);
    early.send('request'); early.send('abort');
    expect(early.state).toBe('aborting');
    expect(early.send('prompt')).toBe('idle');
    const late = createMachine(guestSnapshotMachine);
    late.send('request'); late.send('deadline');
    expect(late.send('frozen')).toBe('thawing');
    expect(late.send('thawed')).toBe('idle');
  });
});

describe('auth table', () => {
  test('cancel is only legal while something is owned and the registry load cannot be cancelled', () => {
    expect(authMachine.states.idle.on.cancel).toBeUndefined();
    expect(authMachine.states.loading.on.cancel).toBeUndefined();
    const machine = createMachine(authMachine);
    machine.send('run'); machine.send('open'); machine.send('cancel'); machine.send('done');
    expect(machine.state).toBe('idle');
  });
});
