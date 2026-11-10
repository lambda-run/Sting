import init from './out.js';
import {preparePrebootRuntime} from './migration.mjs';
import {artifactURL, fetchArtifact, loadRuntimePackages, installRuntimePackages} from './packages.mjs';
import {createMachine} from './machine.mjs';
import {guestMachine} from './machines.mjs';
import {createGuestProtocol} from './guest-protocol.mjs';

const term = new Terminal({cols: 110, rows: 32, scrollback: 10000, fontSize: 14});
term.open(document.getElementById('terminal'));
const {master, slave} = openpty();
const decoder = new TextDecoder();
let runtime;
let rolling = '';
let transcript = '';
let vmId = null;
let shellNonce = '';
let coldPrebootRelease = null;
let bootController;
// `guest` is the frame lifecycle; `protocol` owns shell idleness and the
// snapshot handshake with sting-browser-save. Both are readable via stingVM.
const guest = createMachine(guestMachine, {
  onReject: record => console.debug('guest: ignored ' + record.event + ' in ' + record.from),
});
const begun = () => guest.in('ready');
const stopping = () => guest.in('stopped');

function stopRuntime() {
  runtime?.stingPollClose?.();
  runtime?.PThread?.terminateAllThreads?.();
}

function notify(type, fields = {}) {
  parent.postMessage({type, vmId, ...fields}, location.origin);
}
function sendError(error) {
  if (stopping()) return;
  guest.send('fail');
  notify('error', {message: String(error?.stack || error)});
}
function controlInput(data) {
  const disabled = term.options.disableStdin;
  term.options.disableStdin = false;
  try {
    term.input(data, true);
  } finally {
    term.options.disableStdin = disabled;
  }
}
const protocol = createGuestProtocol({
  nonce: () => shellNonce,
  begun,
  controlInput,
  notify,
  readDisk: () => runtime.stingFS.readFile('/disk.img'),
  postSnapshot: (requestId, bytes) => parent.postMessage({type: 'snapshot', vmId, requestId, bytes}, location.origin, [bytes]),
  setStdinDisabled: disabled => { term.options.disableStdin = disabled; },
  onReject: record => console.debug('guest-snapshot: ignored ' + record.event + ' in ' + record.from),
});
function input(data) {
  if (protocol.busy || protocol.frozen) return false;
  protocol.userInput();
  notify('activity');
  term.input(data, true);
  return true;
}
let networkFailed = false;
function networkFailure() {
  if (stopping() || networkFailed) return;
  networkFailed = true;
  if (begun()) notify('network-error', {message: 'Network relay disconnected. The VM is still running; save its disk before restarting.'});
  else sendError('Network relay disconnected before Linux startup completed.');
}
// The proof runner inspects the real serial transcript, never a simulated shell.
// Bounded history avoids retaining unlimited output alongside the VM memory.
globalThis.stingVM = Object.freeze({
  input,
  transcript: () => transcript,
  ready: begun,
  state: () => guest.state,
  history: () => guest.history(),
  snapshot: () => ({state: protocol.snapshot.state, requestId: protocol.requestId, shellIdle: protocol.shellIdle, history: protocol.snapshot.history()}),
});
const originalWrite = term.write.bind(term);
term.write = (data, callback) => {
  const text = typeof data === 'string' ? data : decoder.decode(data, {stream: true});
  transcript = (transcript + text).slice(-1024 * 1024);
  rolling = (rolling + text).slice(-8192);
  // Serial output may begin before the runtime promise settles; accept
  // readiness and failure markers from either pre-ready state.
  if (guest.in('loading', 'starting')) {
    const panic = rolling.match(/Kernel panic - not syncing: ([^\r\n]*)\r*\n/);
    if (panic) sendError('Linux kernel panic: ' + panic[1]);
    else if (/reboot: System halted\r*\n/.test(rolling)) sendError('Linux halted before shell startup. Inspect the retained serial console.');
  }
  if (coldPrebootRelease && /STING_PREBOOT_CHECKPOINT_V1\r*\n/.test(rolling)) {
    coldPrebootRelease();
  }
  // Guest TTY and QEMU stdio can each apply ONLCR; retain raw diagnostics.
  if (guest.in('loading', 'starting') && /STING_LINUX_READY[^\r\n]*\r*\n/.test(rolling)) {
    if (guest.in('loading')) guest.send('loaded');
    guest.send('ready');
    notify('ready', {detail: rolling.match(/STING_LINUX_READY[^\r\n]*/)[0]});
  }
  protocol.feed(text);
  originalWrite(data, callback);
};
term.loadAddon(master);
// OAuth launch/device URLs belong in the host browser, not a guest xdg-open.
term.registerLinkProvider({provideLinks(lineNumber, callback) {
  const line = term.buffer.active.getLine(lineNumber - 1)?.translateToString() || '';
  const links = [];
  for (const match of line.matchAll(/https?:\/\/[^\s<>"']+/g)) {
    const url = match[0];
    links.push({text: url, range: {start: {x: match.index + 1, y: lineNumber}, end: {x: match.index + url.length, y: lineNumber}}, activate() { window.open(url, '_blank', 'noopener,noreferrer'); }});
  }
  callback(links);
}});
term.onData(() => { protocol.userInput(); if (!protocol.busy) notify('activity'); });

async function boot(message) {
  if (!guest.can('boot')) throw Error('VM already started');
  if (!/^[a-f0-9-]{36}$/.test(message.vmId || '') || !/^[a-f0-9]{64}$/.test(message.shellNonce || '')) throw Error('Invalid VM shell ownership');
  guest.send('boot');
  vmId = message.vmId;
  shellNonce = message.shellNonce;
  bootController = new AbortController();
  const signal = bootController.signal;
  const manifest = await fetch('artifacts.json', {signal}).then(response => response.json());
  const config = globalThis.Module;
  runtime = config;
  config.pty = slave;
  config.mainScriptUrlOrBlob = new URL('out.js', location.href).href;
  config.onAbort = sendError;
  config.printErr = line => console.error(line);
  const preboot = preparePrebootRuntime(config, message, manifest);
  const nativeSdk = new Set(['hot/sting-auth', 'hot/pi_natives.linux-x64-baseline.node']);
  const compilation = WebAssembly.compileStreaming(fetch(artifactURL('qemu-system-x86_64.wasm', manifest), {signal}));
  let [disk, packages, hot, wasm] = await Promise.all([
    message.disk ? new Uint8Array(message.disk) : fetchArtifact('blank-disk.img', manifest, signal),
    loadRuntimePackages(preboot.mode, manifest, signal),
    Promise.all(Object.keys(manifest.artifacts)
      .filter(name => name.startsWith('hot/') && !name.endsWith('.gzip') && !nativeSdk.has(name))
      .map(async name => ({name, bytes: await fetchArtifact(name, manifest, signal)}))),
    compilation,
  ]);
  message.disk = null;
  if (stopping()) return;
  const instantiation = new Promise((resolve, reject) => {
    config.instantiateWasm = (imports, receiveInstance) => {
      WebAssembly.instantiate(wasm, imports).then(instance => {
        receiveInstance(instance, wasm);
        resolve();
      }).catch(reject);
      return {};
    };
  });
  let releaseSent = false;
  const releasePreboot = () => {
    if (releaseSent) return;
    releaseSent = true;
    coldPrebootRelease = null;
    if (preboot.mode === 'resume') config.stingFS.unlink('/pack/vm.state');
    queueMicrotask(() => controlInput(preboot.release));
  };
  if (preboot.mode === 'cold') coldPrebootRelease = releasePreboot;
  config.stingIncomingReady = releasePreboot;
  const initializeFiles = [];
  let info = 'mr: hot\ne: /hot/entry\n';
  info += preboot.info;
  info += 'env: STING_BROWSER_PROMPT_NONCE=' + shellNonce + '\n';
  info += 'env: STING_BROWSER_CALLBACK_PORT=' + (message.callbackPort || '') + '\n';
  info += 'env: STING_BROWSER_TRANSPORT=' + message.transport + '\n';
  info += 'env: STING_BROWSER_TERM_COLS=' + term.cols + '\n';
  info += 'env: STING_BROWSER_TERM_ROWS=' + term.rows + '\n';
  const mac = '02:00:00:00:00:01';
  if (message.transport === 'relay') {
    if (message.session?.vmId !== message.vmId) throw Error('Relay session does not belong to this VM');
    config.websocket = {
      url: new URL('/relay?cap=' + encodeURIComponent(message.session.capability)
        + '&vmId=' + encodeURIComponent(message.session.vmId)
        + '&callback=' + encodeURIComponent(message.callbackPort || ''), location.href)
        .href.replace(/^http/, 'ws'),
    };
    info += 'n:' + mac + '\n';
    if (message.authMode === 'host') {
      if (!message.session.authAvailable) throw Error('Explicit host authentication bridge unavailable');
      info += 'env: STING_AUTH_GATEWAY_URL=' + message.session.gatewayUrl + '\n';
      info += 'env: STING_AUTH_GATEWAY_TOKEN=' + message.session.capability + '\n';
      info += 'env: STING_AUTH_BRIDGE_URL=' + message.session.bridgeUrl + '\n';
      info += 'env: STING_AUTH_BRIDGE_TOKEN=' + message.session.capability + '\n';
    }
  } else if (message.transport === 'browser') {
    config.websocket = {url: 'http://localhost:9999/'};
    const certificate = await new Promise((resolve, reject) => {
      const deadline = setTimeout(() => reject(Error('Browser network stack startup timed out')), 60000);
      Stack.Start(
        'http://localhost:9999/',
        new URL('dist/stack-worker.js', location.href).href,
        artifactURL('c2w-net-proxy.wasm.gzip', manifest),
        cert => { clearTimeout(deadline); resolve(cert); },
      );
    });
    initializeFiles.push(module => {
      module.stingFS.mkdir('/.wasmenv');
      module.stingFS.writeFile('/.wasmenv/proxy.crt', certificate, {immutable: true, mode: 0o444});
    });
    info += 'n:' + mac + '\nm: .wasmenv\n';
    info += 'env: SSL_CERT_FILE=/.wasmenv/proxy.crt\n';
    info += 'env: CURL_CA_BUNDLE=/.wasmenv/proxy.crt\n';
    info += 'env: NODE_EXTRA_CA_CERTS=/.wasmenv/proxy.crt\n';
    info += 'env: SSL_CERT_DIR=/etc/ssl/certs\n';
    for (const variable of ['https_proxy', 'http_proxy', 'HTTPS_PROXY', 'HTTP_PROXY']) {
      info += 'env: ' + variable + '=http://192.168.127.253:80\n';
    }
  } else {
    throw Error('An explicit network transport must be selected');
  }
  config.onRuntimeInitialized = () => {
    if (stopping()) {
      stopRuntime();
      throw new DOMException('VM startup cancelled', 'AbortError');
    }
    // Native filesystem construction runs at initRuntime, after preRun.
    // Populate all host/9p shares here before QEMU's main pthread starts.
    installRuntimePackages(config, packages);
    for (const initialize of initializeFiles) initialize(config);
    config.stingFS.writeFile('/disk.img', disk);
    disk = null;
    config.stingFS.mkdir('/hot');
    const executables = new Set(['hot/entry', 'hot/boot', 'hot/save', 'hot/smoke', 'hot/callback-forwarder', 'hot/sting-go', 'hot/sting-c', 'hot/sting-auth']);
    for (const {name, bytes} of hot) {
      config.stingFS.writeFile('/' + name, bytes,
        {immutable: true, mode: executables.has(name) ? 0o555 : 0o444});
    }
    for (const name of nativeSdk) {
      const expected = manifest.artifacts[name];
      if (!expected) throw Error('Complete native SDK artifact missing: ' + name);
      config.stingFS.lazyFile('/' + name,
        {url: artifactURL(name, manifest), bytes: expected.bytes},
        {mode: executables.has(name) ? 0o555 : 0o444});
    }
    config.stingFS.mkdir('/runtime-bindings', 0o700);
    config.stingFS.writeFile('/runtime-bindings/info', info, {mode: 0o600});
    config.stingFS.writeFile('/runtime-bindings/runtime-seed', preboot.seed, {mode: 0o600});
    preboot.seed.fill(0);
    if (message.transport === 'relay') {
      config.websocket.on('error', networkFailure);
      config.websocket.on('close', networkFailure);
    }
    // Drop startup-only source buffers once native storage owns their bytes.
    hot.length = 0;
    initializeFiles.length = 0;
    config.onRuntimeInitialized = undefined;
  };
  // Boot files above are native, not queued legacy FS preloads.
  try {
    [runtime] = await Promise.all([init(config), instantiation]);
  } catch (error) {
    stopRuntime();
    throw error;
  }
  if (stopping()) { stopRuntime(); return; }
  if (guest.in('loading')) guest.send('loaded');
  notify('startup', {mode: preboot.mode});
  term.focus();
}
window.addEventListener('message', async event => {
  if (event.origin !== location.origin || event.source !== parent) return;
  const message = event.data;
  try {
    if (message.type === 'boot') await boot(message);
    else if (message.vmId !== vmId) return;
    else if (message.type === 'cancel') {
      if (!protocol.busy) input('\x03');
    } else if (message.type === 'save') protocol.request(message.requestId);
    else if (message.type === 'snapshot-abort' && protocol.requestId === message.requestId) {
      protocol.abort(message.message || 'Snapshot aborted by host.');
    } else if (message.type === 'snapshot-ack' && protocol.requestId === message.requestId) {
      protocol.acknowledge(message.ok === true);
    }
  } catch (error) {
    sendError(error);
  }
});
window.addEventListener('pagehide', () => {
  guest.send('stop');
  bootController?.abort();
  protocol.dispose();
  stopRuntime();
  term.dispose();
});
