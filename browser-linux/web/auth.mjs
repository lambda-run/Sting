import {createMachine} from './machine.mjs';
import {authMachine} from './machines.mjs';
const byId = id => document.getElementById(id);
let terminal;
let session;
let operation;
let providers = [];
// One owned host operation at a time; `operation` holds its resources.
const auth = createMachine(authMachine, {
  onTransition: record => {
    byId('auth-terminal').dataset.state = record.to;
    controls();
  },
  onReject: record => console.debug('auth: ignored ' + record.event + ' in ' + record.from),
});

const providerSelect = byId('auth-provider');
const commandSelect = byId('auth-command');
commandSelect.querySelector('[value="logout"]').textContent = 'Logout selected account / explicit all accounts';
const headlessLabel = document.createElement('label');
const headless = document.createElement('input');
headless.type = 'checkbox';
headless.id = 'auth-headless';
headless.checked = true;
headlessLabel.append(headless, ' Headless login: show URL and accept pasted code (does not supply Chromium for browser-session SSO).');
const accountLabel = document.createElement('label');
const account = document.createElement('input');
account.id = 'auth-account';
account.placeholder = 'credential_id from Accounts';
account.autocomplete = 'off';
accountLabel.append('Logout account ID ', account);
const allLabel = document.createElement('label');
const allAccounts = document.createElement('input');
allAccounts.type = 'checkbox';
allAccounts.id = 'auth-all-accounts';
allLabel.append(allAccounts, ' Destructive: remove ALL accounts for the selected host provider.');
const intent = document.createElement('p');
intent.id = 'auth-intent';
byId('auth-run').before(headlessLabel, accountLabel, allLabel, intent);

function loginable(provider) { return provider?.login && provider.available !== false; }
function controls() {
  const busy = !auth.in('idle');
  const command = commandSelect.value;
  const selected = providers.find(provider => provider.id === providerSelect.value);
  for (const option of providerSelect.options) option.disabled = command === 'login' && !loginable(providers.find(provider => provider.id === option.value));
  byId('auth-run').disabled = busy || (command === 'login' && !loginable(selected));
  byId('auth-cancel').disabled = !auth.can('cancel');
  byId('check-auth').disabled = busy;
  byId('auth-registry').disabled = busy;
  providerSelect.disabled = busy || command === 'usage';
  commandSelect.disabled = busy;
  headless.disabled = busy || command !== 'login';
  account.disabled = busy || command !== 'logout' || allAccounts.checked;
  allAccounts.disabled = busy || command !== 'logout';
  intent.textContent = 'Host-owned store only. ' + (selected
    ? `${selected.id}: ${selected.login_kind}; ${loginable(selected) ? 'login available' : 'inventory only / login unavailable'}; stores accounts as ${selected.store_credentials_as ?? selected.id}. `
    : 'Accounts / Check can select all providers. ') + 'Browser-session SSO launches a separate isolated Chromium where this helper runs; guest-owned SSO requires a real guest Chromium executable and dependencies, not this frontend tab.';
}
commandSelect.onchange = controls;
providerSelect.onchange = controls;
allAccounts.onchange = controls;

function claim(event) {
  if (operation || !auth.can(event)) return;
  const owned = {abort: new AbortController(), socket: null, closeTimer: null};
  operation = owned;
  auth.send(event);
  return owned;
}
function current(owned) { return operation === owned; }
function cancelled(owned) { return !current(owned) || auth.in('cancelling'); }
function finish(owned) {
  clearTimeout(owned.closeTimer);
  if (!current(owned)) return;
  operation = undefined;
  auth.send('done');
}
async function getSession(owned) {
  if (session) return session;
  const response = await fetch('/session', {signal: owned.abort.signal});
  if (!response.ok) throw Error('Host session request failed');
  const result = await response.json();
  owned.abort.signal.throwIfAborted();
  if (current(owned)) session = result;
  return result;
}
function encode(data) {
  const bytes = new TextEncoder().encode(data);
  let binary = '';
  for (const byte of bytes) binary += String.fromCharCode(byte);
  return btoa(binary);
}
function getTerminal() {
  if (terminal) return terminal;
  terminal = new Terminal({cols: 110, rows: 14, scrollback: 3000, fontSize: 14});
  terminal.open(byId('auth-terminal'));
  terminal.onData(data => {
    const owned = operation;
    if (owned && auth.in('running') && owned.socket?.readyState === WebSocket.OPEN) owned.socket.send(JSON.stringify({type: 'stdin', data: encode(data)}));
  });
  terminal.registerLinkProvider({provideLinks(lineNumber, callback) {
    const line = terminal.buffer.active.getLine(lineNumber - 1)?.translateToString() || '';
    const links = [];
    for (const match of line.matchAll(/https?:\/\/[^\s<>"']+/g)) {
      const url = match[0];
      links.push({text: url, range: {start: {x: match.index + 1, y: lineNumber}, end: {x: match.index + url.length, y: lineNumber}}, activate() { window.open(url, '_blank', 'noopener,noreferrer'); }});
    }
    callback(links);
  }});
  return terminal;
}
byId('auth-registry').onclick = async () => {
  const owned = claim('registry');
  if (!owned) return;
  try {
    const response = await fetch('/api/auth/providers');
    if (!response.ok) throw Error('Host registry request failed');
    providers = await response.json();
    const all = document.createElement('option');
    all.value = '';
    all.textContent = 'All providers (Accounts / Check)';
    providerSelect.replaceChildren(all, ...providers.map(provider => {
      const option = document.createElement('option');
      option.value = provider.id;
      option.textContent = `${provider.name} (${provider.login_kind}; ${loginable(provider) ? 'login' : 'inventory only / unavailable'})`;
      return option;
    }));
    providerSelect.value = providers.find(loginable)?.id ?? '';
    const noForward = document.createElement('option');
    noForward.value = '';
    noForward.textContent = 'No localhost port forwarding';
    const ports = new Map();
    for (const provider of providers) if (Number.isInteger(provider.callback_port) && provider.callback_port >= 1024 && provider.callback_port <= 65535) {
      const label = ports.get(provider.callback_port);
      ports.set(provider.callback_port, label ? label + ', ' + provider.id : provider.id);
    }
    const callback = byId('callback-port');
    const previousPort = callback.value;
    callback.replaceChildren(noForward, ...[...ports].map(([port, names]) => {
      const option = document.createElement('option');
      option.value = String(port);
      option.textContent = `localhost:${port} (IPv4 + IPv6) → guest:${port} (${names})`;
      return option;
    }));
    if (ports.has(Number(previousPort))) callback.value = previousPort;
    byId('auth-status').textContent = `${providers.length} pinned inventory entries; ${providers.filter(loginable).length} currently advertise login. Inventory is not evidence of completed provider authorization.`;
  } catch (error) { byId('auth-status').textContent = error.message; }
  finally { finish(owned); }
};
byId('check-auth').onclick = async () => {
  const owned = claim('check');
  if (!owned) return;
  try {
    const credentials = await getSession(owned);
    if (cancelled(owned)) return;
    const response = await fetch('/api/auth/check', {method: 'GET', headers: {Authorization: `Bearer ${credentials.capability}`}, signal: owned.abort.signal});
    if (!response.ok) throw Error(await response.text());
    const result = await response.json();
    if (!cancelled(owned)) byId('auth-status').textContent = JSON.stringify(result, null, 2);
  } catch (error) {
    if (!cancelled(owned)) byId('auth-status').textContent = error.message;
  } finally { finish(owned); }
};
byId('auth-run').onclick = async () => {
  const owned = claim('run');
  if (!owned) return;
  try {
    const command = commandSelect.value;
    const provider = providerSelect.value;
    if (['login', 'logout'].includes(command) && !provider) throw Error('Load the actual provider registry and select a provider first.');
    if (command === 'login' && !loginable(providers.find(entry => entry.id === provider))) throw Error('The selected inventory entry does not advertise an available login flow.');
    const argv = [command];
    if (provider && ['login', 'logout', 'accounts', 'check'].includes(command)) argv.push(provider);
    if (command === 'login' && headless.checked) argv.push('--headless');
    if (command === 'logout') {
      if (allAccounts.checked) argv.push('--all');
      else if (account.value.trim()) argv.push('--account', account.value.trim());
      else throw Error('Choose a credential_id from Accounts, or explicitly select destructive all-account logout.');
    }
    if (command !== 'login') argv.push('--json');
    const credentials = await getSession(owned);
    if (cancelled(owned)) return;
    const term = getTerminal();
    term.writeln('\r\n$ sting-auth ' + argv.join(' '));
    const address = new URL('/auth-terminal?cap=' + encodeURIComponent(credentials.capability), location.href);
    address.protocol = location.protocol === 'https:' ? 'wss:' : 'ws:';
    const connection = new WebSocket(address);
    owned.socket = connection;
    connection.onopen = () => {
      if (!current(owned) || !auth.send('open')) { connection.close(); return; }
      connection.send(JSON.stringify({type: 'start', argv, cols: term.cols, rows: term.rows}));
      term.focus();
    };
    connection.onmessage = event => {
      if (!current(owned)) return;
      try {
        const frame = JSON.parse(event.data);
        if (frame.type === 'stdout') term.write(Uint8Array.from(atob(frame.data), character => character.charCodeAt(0)));
        else if (frame.type === 'exit') term.writeln(`\r\n[AuthEngine exited ${frame.code}]`);
      } catch {
        byId('auth-status').textContent = 'Host terminal returned an invalid frame.';
        connection.close(1008, 'Invalid auth terminal frame');
      }
    };
    connection.onerror = () => {
      if (!cancelled(owned)) byId('auth-status').textContent = 'Authenticated host terminal connection failed.';
    };
    connection.onclose = () => { finish(owned); };
  } catch (error) {
    if (!cancelled(owned)) byId('auth-status').textContent = error.message;
    owned.socket?.close();
    finish(owned);
  }
};
byId('auth-cancel').onclick = () => {
  const owned = operation;
  if (!owned) return;
  const wasRunning = auth.in('running');
  if (!auth.send('cancel')) return;
  owned.abort.abort();
  byId('auth-status').textContent = 'Cancelling the owned host operation.';
  if (wasRunning && owned.socket?.readyState === WebSocket.OPEN) {
    owned.socket.send(JSON.stringify({type: 'stdin', data: encode('\x03')}));
    owned.closeTimer = setTimeout(() => {
      owned.socket.close(1000, 'Auth cancellation deadline');
      finish(owned);
    }, 2000);
  } else {
    owned.socket?.close();
    finish(owned);
  }
};
window.addEventListener('pagehide', () => {
  const owned = operation;
  if (owned) {
    auth.send('cancel');
    owned.abort.abort();
    clearTimeout(owned.closeTimer);
    owned.socket?.close();
  }
  terminal?.dispose();
});
globalThis.stingAuth = Object.freeze({state: () => auth.state, history: () => auth.history()});
byId('auth-terminal').dataset.state = auth.state;
controls();
