#!/usr/bin/env bun
// Run by the integration owner after build + serve; no provider/model calls.
// Uses Chromium's actual VM terminal, and saves screenshot + serial evidence.
import {chromium} from 'playwright-core';
import {mkdir} from 'node:fs/promises';
import path from 'node:path';
import {nativeAddonFilename} from './prebuilt.mjs';
const origin = process.env.STING_BROWSER_URL || 'http://127.0.0.1:8788';
const requestedStartupMode = process.env.STING_BOOT_MODE || 'auto';
if (!['auto', 'cold', 'resume'].includes(requestedStartupMode)) throw Error('Invalid explicit Linux startup mode');
const launchUrl = new URL(origin);
launchUrl.searchParams.set('startup', requestedStartupMode);
const executablePath = process.env.CHROMIUM || '/usr/bin/chromium';
const output = path.resolve(process.env.STING_BROWSER_PROOF_OUTPUT || path.join(import.meta.dir, '.deps/proof'));
await mkdir(output, {recursive: true});
const artifactResponse = await fetch(new URL('/artifacts.json', origin));
if (!artifactResponse.ok) throw Error('Current runtime artifact manifest unavailable');
const artifacts = await artifactResponse.json();
const sdkNames = ['hot/sting-auth', 'hot/' + nativeAddonFilename];
const resourceNames = new Map();
for (const [name, record] of Object.entries(artifacts.artifacts)) {
  resourceNames.set(new URL(record.url, origin).pathname, name);
  resourceNames.set(artifacts.assetBundle.prefix + name, name);
}
const browser = await chromium.launch({executablePath, headless: true, args: ['--no-sandbox']});
const context = await browser.newContext({viewport: {width: 1280, height: 1000}});
const page = await context.newPage();
page.on('dialog', dialog => dialog.accept());
const errors = [];
page.on('pageerror', error => errors.push(error.stack || String(error)));
const loadingEvents = [];
const startupLoading = [];
const snapshotCommits = [];
let loadingRole = 'initial-relay';
page.on('request', request => {
  const name = resourceNames.get(new URL(request.url()).pathname);
  if (name) loadingEvents.push({role: loadingRole, name});
});
const bootStarted = performance.now();
const runtimeBindings = [];
try {
  const response = await page.goto(launchUrl.href);
  if (response.headers()['cross-origin-opener-policy'] !== 'same-origin' ||
      response.headers()['cross-origin-embedder-policy'] !== 'require-corp') {
    throw Error('Server did not provide COOP/COEP isolation');
  }
  await page.evaluate(async () => {
    const session = await fetch('/session').then(response => response.json());
    for (const path of ['/auth/v1/sting/resolve', '/auth/v1/sting/%72esolve', '/auth/v1/sting/private/resolve']) {
      const response = await fetch(path, {method: 'POST', headers: {Authorization: 'Bearer ' + session.capability, 'Content-Type': 'application/json'}, body: '{}'});
      if (response.status !== 403) {
        throw Error('Host credential RPC escaped the browser bridge allowlist: ' + path);
      }
    }
  });
  await page.selectOption('#transport', 'relay');
  await page.selectOption('#auth-mode', 'guest');
  await page.click('#start');
  async function vm() {
    await page.waitForFunction(() => document.querySelector('iframe')?.contentWindow?.stingVM?.ready()
      || !document.querySelector('#start').disabled, null, {timeout: 300000});
    const state = await page.evaluate(() => ({ready:document.querySelector('iframe')?.contentWindow?.stingVM?.ready(), status:document.querySelector('#status').textContent}));
    if (!state.ready) throw Error('Linux boot failed: ' + state.status);
    return page.frames().find(frame => frame.url().endsWith('/vm.html'));
  }
  let frame = await vm();
  const bootMs = performance.now() - bootStarted;
  const rejectedPrivateRelay = await page.evaluate(() => new Promise(resolve => {
    const socket = new WebSocket('ws://127.0.0.1:18889');
    const deadline = setTimeout(() => { socket.close(); resolve(false); }, 10000);
    socket.onopen = () => { clearTimeout(deadline); socket.close(); resolve(false); };
    socket.onerror = () => { clearTimeout(deadline); resolve(true); };
  }));
  if (!rejectedPrivateRelay) throw Error('Private raw relay accepted an unauthenticated browser connection');
  async function input(command) {
    // Keep persistent Bash semantics, but never put result markers in PTY echo.
    const text = command.endsWith('\r') ? command.slice(0, -1) : command;
    const encoded = Buffer.from(text).toString('base64');
    await frame.evaluate(payload => stingVM.input('eval "$(printf %s ' + payload + ' | base64 -d)"\r'), encoded);
  }
  async function wait(marker, timeout = 180000) {
    await frame.waitForFunction(marker => {
      const output = stingVM.transcript().replaceAll('\r', '')
        .replace(/\x1b\][\s\S]*?(?:\x07|\x1b\\)/g, '')
        .replace(/\x1b\[[0-?]*[ -/]*[@-~]/g, '');
      const exact = marker.endsWith('\n');
      const expected = exact ? marker.slice(0, -1) : marker;
      return output.split('\n').some(line => exact ? line === expected : line.startsWith(expected));
    }, marker.replaceAll('\r', ''), {timeout});
  }
  async function committedPointer() {
    return page.evaluate(async () => {
      const directory = await navigator.storage.getDirectory();
      let token;
      try { token = await (await (await directory.getFileHandle('sting-current.json')).getFile()).text(); }
      catch (error) { if (error.name === 'NotFoundError') return null; throw error; }
      const pointer = JSON.parse(token);
      const image = await (await directory.getFileHandle(pointer.file)).getFile();
      if (image.size !== pointer.bytes) throw Error('Committed OPFS image length disagrees with its pointer');
      return {...pointer, token};
    });
  }
  async function saveIdle() {
    // The explicit host machine (STATES.md) is the source of truth; the save-status attribute must agree.
    await page.waitForFunction(() => stingHost.state() === 'idle' && stingHost.save() === null
      && document.getElementById('save-status').dataset.state === 'idle' && !document.getElementById('save').disabled, null, {timeout: 120000});
  }
  async function save() {
    const previous = await committedPointer();
    await page.click('#save');
    await saveIdle();
    const committed = await committedPointer();
    if (!committed || committed.token === previous?.token) throw Error('Save did not commit a new complete OPFS generation');
    snapshotCommits.push({file: committed.file, bytes: committed.bytes});
    return committed;
  }
  async function observeRuntimeBinding(role) {
    const before = Date.now();
    const readyTranscript = await frame.evaluate(() => stingVM.transcript().replaceAll('\r', ''));
    const ready = readyTranscript.match(/^STING_LINUX_READY .* startup=(cold|resume) runtime=([a-f0-9-]{36})$/m);
    if (!ready || !readyTranscript.includes('STING_PREBOOT_REBOUND entropy=platform-512 rtc=utc')) throw Error('Linux did not consume fresh destination entropy/RTC bindings');
    if (requestedStartupMode !== 'auto' && ready[1] !== requestedStartupMode) throw Error('Requested startup mode was not actually observed');
    const requested = new Set(loadingEvents.filter(event => event.role === role).map(event => event.name));
    if (!requested.has('qemu-base.data') || requested.has('qemu-checkpoint.data') !== (ready[1] === 'resume')) throw Error('Actual startup downloaded the wrong cold/checkpoint package set');
    if (sdkNames.some(name => requested.has(name))) throw Error('Startup eagerly downloaded the deferred complete native SDK');
    const checkpointAbsentErrno = await frame.evaluate(async () => {
      try {
        await Module.stingFS.readFile('/pack/vm.state');
        return null;
      } catch (error) {
        // Native Emscripten/WASI ENOENT, not a message or any-error fallback.
        if (error.errno !== 44) throw error;
        return error.errno;
      }
    });
    if (checkpointAbsentErrno !== 44) throw Error('Consumed checkpoint bytes remain pinned in the native filesystem');
    startupLoading.push({role, mode: ready[1], requestedStaticArtifacts: [...requested].sort(), checkpointAbsentErrno});
    loadingRole = 'after-ready:' + role;
    await input("printf '\\nSTING_RUNTIME_BINDING runtime=%s machine=%s entropy=%s epoch=%s\\n' \"$(cat /run/sting-browser/runtime-id)\" \"$(cat /etc/machine-id)\" \"$(od -An -N16 -tx1 /dev/urandom | tr -d '[:space:]')\" \"$(date +%s)\" && printf 'STING_RUNTIME_BINDING_DONE\\n'\r");
    await wait('STING_RUNTIME_BINDING_DONE\r\n', 60000);
    const transcript = await frame.evaluate(() => stingVM.transcript().replaceAll('\r', ''));
    const observed = transcript.match(/^STING_RUNTIME_BINDING runtime=([a-f0-9-]{36}) machine=([a-f0-9]{32}) entropy=([a-f0-9]{32}) epoch=([0-9]+)$/m);
    if (!observed || observed[1] !== ready[2]) throw Error('Guest runtime identity disagrees with its fresh launch binding');
    const epoch = Number(observed[4]);
    if (epoch < Math.floor(before / 1000) - 5 || epoch > Math.ceil(Date.now() / 1000) + 5) throw Error('Guest wall clock did not rebind to the destination real clock');
    if (runtimeBindings.some(binding => binding.runtimeId === observed[1] || binding.entropy === observed[3])) throw Error('VM restart reused runtime identity or kernel random output');
    if (runtimeBindings.length && observed[2] !== runtimeBindings[0].machineId) throw Error('Full-root restore replaced the persisted OS machine identity');
    runtimeBindings.push({role, startup: ready[1], runtimeId: observed[1], machineId: observed[2], entropy: observed[3], epoch});
  }
  await observeRuntimeBinding('initial-relay');
  const commandStarted = performance.now();
  await input('sting-browser-smoke\r');
  // Exhaustive guest MMU/REP/SMC probes do not change the 300-second boot deadline.
  await wait('STING_SMOKE_OK start=', 600000);
  const smokeMs = performance.now() - commandStarted;
  const guestAuthCliMs = {};
  // The frozen guest-owned control straddles 120 s; use the existing generic
  // 180-second guest-command observer, separate from the native host bridge.
  for (const [role, binary] of [['go', 'sting-go'], ['c', 'sting-c']]) {
    const started = performance.now();
    await input(`env -u STING_AUTH_BRIDGE_URL -u STING_AUTH_BRIDGE_TOKEN -u STING_AUTH_GATEWAY_URL -u STING_AUTH_GATEWAY_TOKEN ${binary} providers --json > /workspace/${role}-guest-providers.json && jq -S -c . /workspace/${role}-guest-providers.json > /workspace/${role}-guest-registry.canonical && printf 'GUEST_AUTH_ENGINE_OK_${role}\\n'\r`);
    await wait(`GUEST_AUTH_ENGINE_OK_${role}\r\n`, 180000);
    guestAuthCliMs[role] = performance.now() - started;
  }
  const sdkChecksums = sdkNames.map(name => artifacts.artifacts[name].sha256 + '  /' + name).join('\\n');
  await input(`printf '${sdkChecksums}\\n' > /workspace/guest-sdk.sha256 && sha256sum -c /workspace/guest-sdk.sha256 && printf 'GUEST_SDK_BYTES_OK\\n'\r`);
  await wait('GUEST_SDK_BYTES_OK\r\n', 120000);
  let readerTimer;
  const nativeReaderSha256 = await Promise.race([
    frame.evaluate(async name => {
      const bytes = await Module.stingFS.readFile('/' + name);
      const digest = new Uint8Array(await crypto.subtle.digest('SHA-256', bytes));
      return Array.from(digest, byte => byte.toString(16).padStart(2, '0')).join('');
    }, sdkNames[1]),
    new Promise((_, reject) => { readerTimer = setTimeout(() => reject(Error('Native SDK reader exceeded its 120-second observer')), 120000); }),
  ]).finally(() => clearTimeout(readerTimer));
  if (nativeReaderSha256 !== artifacts.artifacts[sdkNames[1]].sha256) throw Error('Asynchronous native SDK reader changed addon bytes');
  for (const name of sdkNames) {
    if (!loadingEvents.some(event => event.role === 'after-ready:initial-relay' && event.name === name)) throw Error('Complete guest SDK demand read was not observed: ' + name);
  }
  await input("sting-go sandbox --dir /workspace/proof --size 32M --no-net -- /bin/bash -lc 'printf \"SANDBOX_CHILD_RUNNING\\n\"; exec sleep 60'\r");
  await wait('SANDBOX_CHILD_RUNNING\r\n');
  await page.click('#cancel');
  await input("if pgrep -f '^sleep 60$' >/dev/null; then printf 'CANCEL_FAILED\\n'; else printf 'CANCEL_RECOVERED\\n'; fi\r");
  await wait('CANCEL_RECOVERED\r\n');
  // Real relay egress, not a host fetch substituted for the guest curl command.
  await input('network=$(curl --fail --max-time 30 --output /workspace/fetched --write-out "%{http_code} %{http_version} %{ssl_verify_result}" https://example.com/) && printf "RELAY_FETCH_DETAILS %s\\n" "$network" && test "$network" = "200 2 0" && sha256sum /workspace/fetched /workspace/reload-proof > /workspace/save-proof.sha256 && sha256sum /etc/ssl/certs/ca-certificates.crt > /workspace/trust-bundle.sha256 && printf "RELAY_FETCH_OK\\n"\r');
  await wait('RELAY_FETCH_OK\r\n', 60000);
  const firstCommit = await save();
  await Bun.write(path.join(output, 'first-boot-serial.txt'), await frame.evaluate(() => stingVM.transcript()));
  await page.screenshot({path: path.join(output, 'linux-running.png'), fullPage: true});
  const quotaSession = await context.newCDPSession(page);
  const quotaBytes = Math.floor(firstCommit.bytes * 1.5);
  await input("printf 'must remain uncommitted\\n' > /workspace/quota-uncommitted && printf 'QUOTA_MUTATION_READY\\n'\r");
  await wait('QUOTA_MUTATION_READY\r\n');
  await quotaSession.send('Storage.overrideQuotaForOrigin', {origin: new URL(origin).origin, quotaSize: quotaBytes});
  try {
    await page.click('#save');
    await saveIdle();
    const retained = await committedPointer();
    if (retained?.token !== firstCommit.token) throw Error('Quota-limited save replaced the last complete disk generation');
    await input("printf 'QUOTA_GUEST_THAWED\\n'\r");
    await wait('QUOTA_GUEST_THAWED\r\n');
  } finally {
    await quotaSession.send('Storage.overrideQuotaForOrigin', {origin: new URL(origin).origin});
    await quotaSession.detach();
  }
  await page.click('#stop');
  loadingRole = 'saved-root-relay';
  await page.reload();
  await page.selectOption('#transport', 'relay');
  await page.click('#start');
  frame = await vm();
  await observeRuntimeBinding('saved-root-relay');
  await input('sha256sum -c /workspace/save-proof.sha256 /workspace/guest-sdk.sha256 && test ! -e /workspace/quota-uncommitted && printf "RESTORE_OK\\n"\r');
  await wait('RESTORE_OK\r\n');
  await Bun.write(path.join(output, 'restored-serial.txt'), await frame.evaluate(() => stingVM.transcript()));
  await page.screenshot({path: path.join(output, 'linux-restored.png'), fullPage: true});
  await page.click('#stop');
  // Fetch transport is independently exercised against an explicitly CORS-enabled
  // endpoint served by this same proof server, not silently treated as a relay.
  await page.selectOption('#transport', 'browser');
  loadingRole = 'browser-fetch';
  await page.click('#start');
  frame = await vm();
  await observeRuntimeBinding('browser-fetch');
  await input('curl --fail --max-time 30 '+origin+'/network-proof | grep STING_FETCH_ENDPOINT && printf "BROWSER_FETCH_OK\\n"\r');
  await wait('BROWSER_FETCH_OK\r\n', 60000);
  await input('env -u CURL_CA_BUNDLE -u SSL_CERT_FILE curl --fail --max-time 30 https://httpbingo.org/get > /workspace/fetch-https.json && jq -e \'.url == "https://httpbingo.org/get"\' /workspace/fetch-https.json && cp /.wasmenv/proxy.crt /workspace/prior-fetch-ca.pem && printf "BROWSER_FETCH_TLS_DIRECTORY_OK\\n"\r');
  await wait('BROWSER_FETCH_TLS_DIRECTORY_OK\r\n', 60000);
  await save();
  await Bun.write(path.join(output, 'browser-fetch-serial.txt'), await frame.evaluate(() => stingVM.transcript()));
  await page.screenshot({path: path.join(output, 'linux-browser-fetch.png'), fullPage: true});
  await page.click('#stop');
  await page.selectOption('#transport', 'relay');
  await page.selectOption('#auth-mode', 'host');
  loadingRole = 'host-auth-relay';
  await page.click('#start');
  frame = await vm();
  await observeRuntimeBinding('host-auth-relay');
  await input('sha256sum -c /workspace/trust-bundle.sha256 && openssl x509 -in /workspace/prior-fetch-ca.pem -noout && { openssl verify -no-CAfile -no-CAstore -CApath /etc/ssl/certs /workspace/prior-fetch-ca.pem >/tmp/prior-fetch-trust 2>&1; trust_status=$?; test "$trust_status" = 2; } && printf "PRIOR_FETCH_CA_REJECTED\\n"\r');
  await wait('PRIOR_FETCH_CA_REJECTED\r\n', 60000);
  await input("for binary in sting-go sting-c; do denied_status=0; STING_AUTH_BRIDGE_TOKEN=proof-rejected-capability-00000000 \"$binary\" providers --json >/tmp/bridge-rejection 2>&1 || denied_status=$?; printf 'HOST_AUTH_CAPABILITY_RESULT binary=%s exit=%s\\n' \"$binary\" \"$denied_status\"; done; printf 'HOST_AUTH_CAPABILITY_CHECK_DONE\\n'\r");
  await wait('HOST_AUTH_CAPABILITY_CHECK_DONE\r\n', 120000);
  const denialOutput = await frame.evaluate(() => stingVM.transcript().replaceAll('\r', '')
    .replace(/\x1b\][\s\S]*?(?:\x07|\x1b\\)/g, '')
    .replace(/\x1b\[[0-?]*[ -/]*[@-~]/g, ''));
  const capabilityRejections = Object.fromEntries([...denialOutput.matchAll(/^HOST_AUTH_CAPABILITY_RESULT binary=(sting-go|sting-c) exit=(\d+)$/gm)]
    .map(match => [match[1], Number(match[2])]));
  if (Object.keys(capabilityRejections).length !== 2 || Object.values(capabilityRejections).some(code => code === 0)) throw Error('Both native clients must actually reject the invalid bridge capability');
  const registry = await page.evaluate(async () => {
    const response = await fetch('/api/auth/providers');
    if (!response.ok) throw Error('Host provider registry unavailable');
    return response.json();
  });
  const canonicalRegistry = registry.map(row => Object.fromEntries(Object.keys(row).sort().map(key => [key, row[key]])));
  const hostRegistrySha256 = new Bun.CryptoHasher('sha256').update(JSON.stringify(canonicalRegistry) + '\n').digest('hex');
  // Each frontend invocation is an independent CLI operation, not one shared startup budget.
  const hostAuthCliMs = {};
  for (const [role, binary] of [['go', 'sting-go'], ['c', 'sting-c']]) {
    const started = performance.now();
    await input(`${binary} providers --json > /workspace/${role}-host-providers.json && jq -S -c . /workspace/${role}-host-providers.json > /workspace/${role}-host-registry.canonical && printf '%s  %s\\n' ${hostRegistrySha256} /workspace/${role}-host-registry.canonical | sha256sum -c && printf 'HOST_AUTH_BRIDGE_OK_${role}\\n'\r`);
    await wait(`HOST_AUTH_BRIDGE_OK_${role}\r\n`, 120000);
    hostAuthCliMs[role] = performance.now() - started;
  }
  await input(`printf '%s  %s\\n' ${hostRegistrySha256} /workspace/go-guest-registry.canonical ${hostRegistrySha256} /workspace/c-guest-registry.canonical | sha256sum -c && printf 'GUEST_FULL_REGISTRY_MATCHED\\n'\r`);
  await wait('GUEST_FULL_REGISTRY_MATCHED\r\n', 120000);
  if (loadingEvents.some(event => event.role === 'after-ready:host-auth-relay' && sdkNames.includes(event.name))) throw Error('Explicit native host-auth mode unnecessarily started guest SDK transport');
  await Bun.write(path.join(output, 'host-auth-bridge-serial.txt'), await frame.evaluate(() => stingVM.transcript()));
  await page.screenshot({path: path.join(output, 'linux-host-auth-bridge.png'), fullPage: true});
  const evidence = {bootMs, startupMode: runtimeBindings[0].startup, requestedStartupMode, runtimeBindings, smokeMs, hostRegistrySha256, guestAuthCliMs, hostAuthCliMs, capabilityRejections, nativeReaderSha256, startupLoading, loadingEvents, snapshotCommits, quotaFailure: {quotaBytes, pointerPreserved: true, guestThawed: true, uncommittedMutationAbsentAfterRestore: true}, commandProtocol: 'Base64-decoded eval in the same interactive Bash; control-normalized whole-line result matching, never PTY echo substrings', artifactBundle: artifacts.assetBundle, browserVersion: browser.version(), browserErrors: errors, origin, output};
  await Bun.write(path.join(output, 'measurements.json'), JSON.stringify(evidence, null, 2));
  console.log(JSON.stringify(evidence, null, 2));
  if (errors.length) throw Error('Browser reported errors; inspect captured evidence');
} catch (error) {
  console.error(error.stack || error);
  const frames = page.frames().filter(frame => frame.url().endsWith('/vm.html'));
  const serial = await Promise.all(frames.map(frame => frame.evaluate(() => globalThis.stingVM?.transcript()
    || document.querySelector('.xterm-rows')?.innerText || '').catch(() => 'Frame detached before capture')));
  const status = await page.locator('#status').textContent().catch(() => 'Page unavailable');
  const stoppedSerial = await page.locator('#vm').textContent().catch(() => '');
  await Bun.write(path.join(output, 'failure.json'), JSON.stringify({error:String(error.stack || error),status,browserErrors:errors,serial,stoppedSerial}, null, 2));
  await page.screenshot({path:path.join(output,'failure.png'),fullPage:true}).catch(() => {});
  throw error;
} finally {
  await browser.close();
}
