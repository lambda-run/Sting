// Explicit finite state machines for the browser Linux surfaces.
//
// A definition is plain data: {name, initial, states: {state: {on: {event: target}}}}.
// The same tables drive the UI, the guest protocol, the host server, the tests
// and the generated diagrams in STATES.md, so there is exactly one place where
// "what may happen next" is written down. Guards stay in the calling code; a
// table only says which (state, event) pairs are legal and where they lead.
export function defineMachine(definition) {
  const {name, initial, states} = definition;
  if (typeof name !== 'string' || !name) throw Error('A machine needs a name');
  if (!states || typeof states !== 'object') throw Error(name + ': states must be an object');
  const known = Object.keys(states);
  if (!known.includes(initial)) throw Error(name + ': initial state ' + initial + ' is not defined');
  const reachable = new Set([initial]);
  for (const [state, record] of Object.entries(states)) {
    if (!record || typeof record !== 'object') throw Error(name + '.' + state + ': state record must be an object');
    for (const [event, target] of Object.entries(record.on || {})) {
      if (!known.includes(target)) throw Error(name + '.' + state + ' --' + event + '--> ' + target + ': unknown target state');
      reachable.add(target);
    }
  }
  for (const state of known) {
    if (!reachable.has(state)) throw Error(name + '.' + state + ': unreachable state');
  }
  return Object.freeze({...definition, states: Object.freeze(states)});
}
// Transition targets may be marked terminal by leaving `on` empty; `final`
// documents that intent so the diagram and tests can distinguish a dead end
// from a forgotten transition.
export function isFinal(definition, state) {
  const record = definition.states[state];
  return record.final === true || !Object.keys(record.on || {}).length;
}
export function createMachine(definition, hooks = {}) {
  let state = definition.initial;
  const history = [];
  const machine = {
    definition,
    get state() { return state; },
    in(...states) { return states.includes(state); },
    can(event) { return Object.hasOwn(definition.states[state].on || {}, event); },
    history: () => history.slice(),
    // Returns the new state when the event is legal, otherwise null. Illegal
    // events are reported, never thrown: a late message from a VM that has
    // already been torn down must not take the page down with it.
    send(event, detail) {
      const target = (definition.states[state].on || {})[event];
      const record = {machine: definition.name, from: state, event, to: target ?? null, detail, at: Date.now()};
      if (target === undefined) {
        hooks.onReject?.(record);
        return null;
      }
      state = target;
      history.push(record);
      if (history.length > 256) history.shift();
      hooks.onTransition?.(record);
      return target;
    },
  };
  return machine;
}
// Mermaid state diagram for STATES.md and for agents that want a picture.
export function mermaid(definition) {
  const lines = ['stateDiagram-v2', '  [*] --> ' + definition.initial];
  for (const [state, record] of Object.entries(definition.states)) {
    for (const [event, target] of Object.entries(record.on || {})) lines.push('  ' + state + ' --> ' + target + ': ' + event);
    if (isFinal(definition, state)) lines.push('  ' + state + ' --> [*]');
  }
  return lines.join('\n');
}
