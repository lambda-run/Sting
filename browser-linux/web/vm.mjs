import init from './out.js';
import {preparePrebootRuntime} from './migration.mjs';
import {artifactURL, fetchArtifact, loadRuntimePackages, installRuntimePackages} from './packages.mjs';

const term = new Terminal({cols: 110, rows: 32, scrollback: 10000, fontSize: 14});
term.open(document.getElementById('terminal'));
const {master, slave} = openpty();
const decoder = new TextDecoder();
let runtime;
let begun = false;
let bootRequested = false;
let rolling = '';
let transcript = '';
let frozen = false;
let failureReported = false;
let networkFailed = false;
let stopping = false;
let vmId = null;
let shellNonce = '';
let shellIdle = false;
let promptSequence = 0;
let controlText = '';
let snapshot = null;
let coldPrebootRelease = null;
let bootController;

function stopRuntime() {
  runtime?.stingPollClose?.();
  runtime?.PThread?.terminateAllThreads?.();
}

function notify(type, fields = {}) {
  parent.postMessage({type, vmId, ...fields}, location.origin);
}
function sendError(error) {
  notify('error', {message: String(error?.stack || error)});
}
function setShellIdle(idle) {
  if (shellIdle === idle) return;
  shellIdle = idle;
  notify('shell-state', {idle});
}
function input(data) {
  if (snapshot || frozen) return false;
  setShellIdle(false);
  notify('activity');
  term.input(data, true);
  return true;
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
function snapshotResult(operation, ok, message, fatal = false) {
  if (snapshot !== operation) return;
  clearTimeout(operation.deadline);
  snapshot = null;
  frozen = false;
  term.options.disableStdin = false;
  setShellIdle(false);
  notify('snapshot-result', {requestId: operation.id, ok, message, fatal});
}
function thawDeadline(operation) {
  clearTimeout(operation.deadline);
  operation.deadline = setTimeout(() => snapshotResult(operation, false,
    'Guest did not confirm thaw; stop and restore the last committed disk.', true), 20000);
}
function acknowledgeSnapshot(operation, ok) {
  if (snapshot !== operation || operation.phase !== 'frozen') return;
  operation.phase = 'thawing';
  thawDeadline(operation);
  controlInput((ok ? 'STING_SNAPSHOT_OK ' : 'STING_SNAPSHOT_FAILED ')
    + shellNonce + ' ' + operation.id + '\r');
}
function abortSnapshot(operation, message) {
  if (snapshot !== operation) return;
  operation.failure = message;
  notify('snapshot-cancelled', {requestId: operation.id, message});
  if (operation.phase === 'frozen') acknowledgeSnapshot(operation, false);
  else if (operation.phase === 'requested') {
    operation.phase = 'aborting';
    thawDeadline(operation);
    controlInput('\x03');
  }
}
function requestSnapshot(requestId) {
  if (!/^[a-f0-9]{8}-[a-f0-9]{4}-[a-f0-9]{4}-[a-f0-9]{4}-[a-f0-9]{12}$/.test(requestId || '')) return;
  if (snapshot?.id === requestId) return; // Duplicate delivery cannot finish its still-owned request.
  if (!begun || !shellIdle || snapshot) {
    notify('snapshot-result', {requestId, ok: false, fatal: false,
      message: 'Save requires an idle top-level Bash prompt. Finish or Ctrl-C the foreground command first.'});
    return;
  }
  const operation = {id: requestId, phase: 'requested'};
  snapshot = operation;
  setShellIdle(false);
  term.options.disableStdin = true;
  operation.deadline = setTimeout(() => abortSnapshot(operation, 'Guest freeze deadline exceeded.'), 45000);
  controlInput('STING_BROWSER_PROMPT_NONCE="$STING_BROWSER_PROMPT_NONCE" sting-browser-save ' + requestId + '\r');
}
function guestControl(control) {
  const fields = control.split(';');
  if (fields[1] !== shellNonce) return;
  const operation = snapshot;
  if (fields[0] === 'sting-shell-busy') setShellIdle(false);
  else if (fields[0] === 'sting-shell-idle') {
    const sequence = Number(fields[2]);
    if (!Number.isSafeInteger(sequence) || sequence <= promptSequence) return;
    promptSequence = sequence;
    if (operation) {
      if (operation.phase === 'requested' || operation.phase === 'aborting') {
        snapshotResult(operation, false, operation.failure || 'Snapshot helper returned without freezing the disk.');
        setShellIdle(true);
      }
    } else setShellIdle(true);
  } else if (operation && fields[2] === operation.id) {
    if (fields[0] === 'sting-disk-frozen') {
      if (operation.phase === 'aborting') {
        operation.phase = 'frozen';
        frozen = true;
        acknowledgeSnapshot(operation, false);
        return;
      }
      if (operation.phase !== 'requested') return;
      clearTimeout(operation.deadline);
      operation.phase = 'frozen';
      frozen = true;
      operation.deadline = setTimeout(() => abortSnapshot(operation, 'Host snapshot acknowledgement deadline exceeded.'), 100000);
      queueMicrotask(async () => {
        if (snapshot !== operation || operation.phase !== 'frozen') return;
        try {
          // Native WasmFS makes one frozen-disk copy into a transferable buffer.
          const disk = await runtime.stingFS.readFile('/disk.img');
          if (snapshot !== operation || operation.phase !== 'frozen') return;
          const bytes = disk.buffer;
          parent.postMessage({type: 'snapshot', vmId, requestId: operation.id, bytes}, location.origin, [bytes]);
        } catch (error) {
          abortSnapshot(operation, 'Frozen disk copy failed: ' + error.message);
        }
      });
    } else if (fields[0] === 'sting-disk-thawed') {
      snapshotResult(operation, fields[3] === 'ok' && !operation.failure,
        operation.failure || (fields[3] === 'ok' ? 'Guest resumed.' : 'Guest resumed without a committed acknowledgement.'));
    } else if (fields[0] === 'sting-disk-thaw-failed') {
      snapshotResult(operation, false, 'Guest filesystem or swap could not resume safely.', true);
    }
  }
}
function readGuestControls(text) {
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
    const control = controlText.slice(start + 6, end);
    controlText = controlText.slice(end + 1);
    guestControl(control);
  }
}
function networkFailure() {
  if (stopping || networkFailed) return;
  networkFailed = true;
  notify(begun ? 'network-error' : 'error', {message: begun
    ? 'Network relay disconnected. The VM is still running; save its disk before restarting.'
    : 'Network relay disconnected before Linux startup completed.'});
}
// The proof runner inspects the real serial transcript, never a simulated shell.
// Bounded history avoids retaining unlimited output alongside the VM memory.
globalThis.stingVM = Object.freeze({
  input,
  transcript: () => transcript,
  ready: () => begun,
});
const originalWrite = term.write.bind(term);
term.write = (data, callback) => {
  const text = typeof data === 'string' ? data : decoder.decode(data, {stream: true});
  transcript = (transcript + text).slice(-1024 * 1024);
  rolling = (rolling + text).slice(-8192);
  const panic = !begun && !failureReported && rolling.match(/Kernel panic - not syncing: ([^\r\n]*)\r*\n/);
  if (panic) {
    failureReported = true;
    notify('error', {message: 'Linux kernel panic: ' + panic[1]});
  }
  if (!begun && !failureReported && /reboot: System halted\r*\n/.test(rolling)) {
    failureReported = true;
    notify('error', {message: 'Linux halted before shell startup. Inspect the retained serial console.'});
  }
  if (coldPrebootRelease && /STING_PREBOOT_CHECKPOINT_V1\r*\n/.test(rolling)) {
    coldPrebootRelease();
  }
  // Guest TTY and QEMU stdio can each apply ONLCR; retain raw diagnostics.
  if (!begun && /STING_LINUX_READY[^\r\n]*\r*\n/.test(rolling)) {
    begun = true;
    notify('ready', {detail: rolling.match(/STING_LINUX_READY[^\r\n]*/)[0]});
  }
  readGuestControls(text);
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
term.onData(() => { setShellIdle(false); if (!snapshot) notify('activity'); });

async function boot(message) {
  if (bootRequested) throw Error('VM already started');
  bootRequested = true;
  if (!/^[a-f0-9-]{36}$/.test(message.vmId || '') || !/^[a-f0-9]{64}$/.test(message.shellNonce || '')) throw Error('Invalid VM shell ownership');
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
  if (stopping) return;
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
    if (stopping) {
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
  if (stopping) { stopRuntime(); return; }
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
      if (!snapshot) input('\x03');
    } else if (message.type === 'save') requestSnapshot(message.requestId);
    else if (message.type === 'snapshot-abort' && snapshot?.id === message.requestId) {
      abortSnapshot(snapshot, message.message || 'Snapshot aborted by host.');
    } else if (message.type === 'snapshot-ack' && snapshot?.id === message.requestId) {
      acknowledgeSnapshot(snapshot, message.ok === true);
    }
  } catch (error) {
    sendError(error);
  }
});
window.addEventListener('pagehide', () => {
  stopping = true;
  bootController?.abort();
  if (snapshot) clearTimeout(snapshot.deadline);
  stopRuntime();
  term.dispose();
});
