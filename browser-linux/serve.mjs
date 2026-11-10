#!/usr/bin/env bun
import path from 'node:path';
import net from 'node:net';
import {assetBlobPath, readAssetBundle, readAssetResource} from './asset-store.mjs';
import {createMachine} from './web/machine.mjs';
import {grantMachine, relayMachine} from './web/machines.mjs';

const root = import.meta.dir;
const host = '127.0.0.1';
const port = Number(process.env.STING_BROWSER_PORT || 8788);
const origin = `http://${host}:${port}`;
const capability = crypto.randomUUID() + crypto.randomUUID();
const relayCapability = crypto.randomUUID() + crypto.randomUUID();
const relayPort = 18889;
const children = new Set();
const sockets = new Set();
const managementGrant = {kind: 'management', revoked: false};
const lifecycleHooks = name => ({onReject: record => console.error(`${name} lifecycle ignored ${record.event} in ${record.from}`)});
const vmGrants = new Map();
let relayOwner;
let relayTeardown = Promise.resolve();
let gateway;
let helper;
const headers = {
  'Cross-Origin-Opener-Policy': 'same-origin',
  'Cross-Origin-Embedder-Policy': 'require-corp',
  'Cross-Origin-Resource-Policy': 'same-origin',
  'Cache-Control': 'no-store',
  'X-Content-Type-Options': 'nosniff',
  'Referrer-Policy': 'no-referrer',
};
const publicDirectory = path.join(root, 'public');
function acceptsGzip(request) {
  const encodings = request.headers.get('accept-encoding')?.toLowerCase().split(',').map(value => {
    const [name, ...parameters] = value.trim().split(';');
    const quality = parameters.find(parameter => parameter.trim().startsWith('q='));
    return {name, quality: quality === undefined ? 1 : Number(quality.trim().slice(2))};
  }) ?? [];
  return (encodings.find(value => value.name === 'gzip') ?? encodings.find(value => value.name === '*'))?.quality > 0;
}
async function immutableAsset(request, sha256, name) {
  const bundle = await readAssetBundle(publicDirectory, sha256);
  if (!bundle) return new Response('Asset version unavailable', {status: 404, headers});
  name ||= 'index.html';
  const immutableHeaders = {...headers, 'Cache-Control': 'public, max-age=31536000, immutable'};
  if (name === 'artifacts.json') return new Response(request.method === 'HEAD' ? null : bundle.file, {headers: {...immutableHeaders, 'Content-Type': 'application/json;charset=utf-8', 'Content-Length': String(bundle.file.size)}});
  if (!Object.hasOwn(bundle.manifest.artifacts, name)) return new Response('Asset unavailable in this version', {status: 404, headers});
  return immutableFile(request, Bun.file(name).type, bundle.manifest.artifacts[name], bundle.manifest.artifacts[name + '.gzip']);
}
async function immutableResource(request, sha256, name) {
  const resource = await readAssetResource(publicDirectory, sha256);
  if (!resource || resource.name !== name) return new Response('Asset resource unavailable', {status: 404, headers});
  return immutableFile(request, resource.type, resource.identity, resource.gzip);
}
async function immutableFile(request, type, artifact, compressed) {
  const gzip = compressed && acceptsGzip(request);
  const file = Bun.file(assetBlobPath(publicDirectory, (gzip ? compressed : artifact).sha256));
  if (!await file.exists()) throw Error('Published asset blob unavailable');
  return new Response(request.method === 'HEAD' ? null : file, {headers: {
    ...headers, 'Cache-Control': 'public, max-age=31536000, immutable',
    'Content-Type': type, 'Content-Length': String(file.size),
    ...(compressed ? {'Vary': 'Accept-Encoding'} : {}),
    ...(gzip ? {'Content-Encoding': 'gzip'} : {}),
  }});
}
function spawn(args, options = {}) {
  const child = Bun.spawn(args, {stdout: 'inherit', stderr: 'inherit', ...options});
  children.add(child);
  child.exited.finally(() => children.delete(child));
  return child;
}
function helperEnvironment() {
  const env = {...process.env};
  // The host must never recurse through the guest CLI's remote transport.
  delete env.STING_AUTH_BRIDGE_URL;
  delete env.STING_AUTH_BRIDGE_TOKEN;
  delete env.STING_AUTH_GATEWAY_URL;
  delete env.STING_AUTH_CONTROL_TOKEN;
  delete env.STING_AUTH_GATEWAY_TOKEN;
  return env;
}
for (const candidate of [
  process.env.STING_AUTH_HELPER,
  path.join(root, '.deps/sting-auth'),
  path.join(root, '../bin/sting-auth'),
].filter(Boolean)) {
  if (await Bun.file(candidate).exists()) { helper = candidate; break; }
}
if (!helper) throw Error('Packaged sting-auth missing. Run the complete browser build or set STING_AUTH_HELPER.');
let providerIds = new Set();
let callbackPorts = new Set();
let registryRefresh;
async function providerRegistry() {
  if (registryRefresh) return registryRefresh;
  registryRefresh = (async () => {
    const child = spawn([helper, 'providers', '--json'], {env: helperEnvironment(), stdout: 'pipe', stderr: 'pipe', timeout: 30000});
    const output = await new Response(child.stdout).text();
    if (await child.exited !== 0) throw Error('Packaged AuthEngine provider registry failed');
    const rows = JSON.parse(output);
    const ids = new Set();
    const ports = new Set();
    for (const row of rows) {
      ids.add(row.id);
      if (Number.isInteger(row.callback_port) && row.callback_port >= 1024 && row.callback_port <= 65535) ports.add(row.callback_port);
    }
    providerIds = ids;
    callbackPorts = ports;
    return rows;
  })();
  try { return await registryRefresh; } finally { registryRefresh = undefined; }
}
await providerRegistry();
{
  const token = crypto.randomUUID() + crypto.randomUUID();
  const child = spawn([helper, 'serve', '--listen', '127.0.0.1:0', '--token-env', 'STING_AUTH_GATEWAY_TOKEN'], {
    stdout: 'pipe', env: {...helperEnvironment(), STING_AUTH_GATEWAY_TOKEN: token},
  });
  const reader = child.stdout.getReader();
  let deadline;
  async function startup() {
    let pending = '';
    for (;;) {
      const {value, done} = await reader.read();
      if (done) throw Error('AuthEngine exited before announcing its gateway');
      pending += new TextDecoder().decode(value);
      const end = pending.indexOf('\n');
      if (end < 0) continue;
      const result = JSON.parse(pending.slice(0, end));
      if (!result.url) throw Error('AuthEngine did not return a URL');
      gateway = {url: result.url, token};
      void (async () => {
        // Gateway stdout is deliberately not forwarded into browser assets/logs.
        while (!(await reader.read()).done) {}
      })();
      return;
    }
  }
  try {
    await Promise.race([startup(), new Promise((_, reject) => {
      deadline = setTimeout(() => reject(Error('AuthEngine startup deadline exceeded')), 30000);
    })]);
  } catch (error) {
    child.kill();
    throw error;
  } finally { clearTimeout(deadline); }
}
function releaseRelay(owner) {
  if (owner.release) return owner.release;
  const completion = Promise.withResolvers();
  owner.release = completion.promise;
  owner.lifecycle.send('release');
  if (owner.grant) revokeVmGrant(owner.grant);
  if (owner.child?.exitCode === null) owner.child.kill();
  for (const connection of owner.callbackConnections) connection.destroy();
  const callbackClosed = new Promise(resolve => {
    if (!owner.callback6?.listening) { resolve(); return; }
    owner.callback6.close(resolve);
  });
  Promise.all([owner.child?.exited, callbackClosed]).then(() => {
    if (relayOwner === owner) relayOwner = undefined;
    completion.resolve();
  }, completion.reject);
  relayTeardown = owner.release;
  return owner.release;
}
async function startRelay(owner, signal) {
  await relayTeardown;
  signal.throwIfAborted();
  const binary = path.join(root, '.deps/bin/c2w-net');
  if (!await Bun.file(binary).exists()) throw Error('Packaged c2w-net missing; run the browser build');
  signal.throwIfAborted();
  const args = [binary, '--listen-ws'];
  if (owner.callbackPort) {
    // Pinned c2w-net splits -p on ":" and cannot express IPv6. Own ::1
    // explicitly and bridge TCP bytes only to its fixed IPv4 guest forward.
    const callback6 = net.createServer(connection => {
      if (!owner.lifecycle.in('connected') || owner.socket.data.closed) { connection.destroy(); return; }
      const forward = net.createConnection({host, port: owner.callbackPort});
      for (const stream of [connection, forward]) {
        owner.callbackConnections.add(stream);
        stream.on('close', () => owner.callbackConnections.delete(stream));
        stream.on('error', () => { connection.destroy(); forward.destroy(); });
      }
      connection.pipe(forward).pipe(connection);
      connection.on('close', () => forward.destroy());
      forward.on('close', () => connection.destroy());
    });
    owner.callback6 = callback6;
    try {
      await new Promise((resolve, reject) => {
        callback6.once('error', reject);
        callback6.listen({host: '::1', port: owner.callbackPort, ipv6Only: true}, () => {
          callback6.off('error', reject);
          resolve();
        });
      });
    } catch (error) {
      throw Error(`Selected callback needs exclusive IPv4 and IPv6 localhost:${owner.callbackPort}; IPv6 bind failed (${error.code ?? error.message}). Stop the conflicting test-owned listener or use device/manual login without guest callback forwarding.`);
    }
    callback6.on('error', () => {
      owner.socket?.close(1011, 'IPv6 callback listener failed');
      void releaseRelay(owner);
    });
    signal.throwIfAborted();
    args.push('-p', `${host}:${owner.callbackPort}:${owner.callbackPort}`);
  }
  args.push(`${host}:${relayPort}`);
  owner.child = spawn(args, {env: {...process.env, STING_C2W_RELAY_TOKEN: relayCapability}});
  owner.child.exited.then(() => {
    owner.socket?.close(1011, 'Host network relay exited');
    void releaseRelay(owner);
  });
  for (let attempt = 0; attempt < 100; attempt++) {
    signal.throwIfAborted();
    if (!owner.lifecycle.in('starting') || owner.child.exitCode !== null) throw Error('Host network relay exited during startup; selected callback requires both loopback families and an unused port');
    try {
      const socket = await Bun.connect({hostname: host, port: relayPort, socket: {
        data() {}, open(socket) { socket.end(); }, error() {},
      }});
      socket.end();
      owner.lifecycle.send('listen');
      return;
    } catch { await Bun.sleep(50); }
  }
  throw Error('Host network relay failed to listen');
}
function websocketIntent(request) {
  return request.method === 'GET'
    && request.headers.get('upgrade')?.toLowerCase() === 'websocket'
    && request.headers.get('connection')?.split(',').some(token => token.trim().toLowerCase() === 'upgrade')
    && request.headers.get('sec-websocket-version') === '13'
    && /^[A-Za-z0-9+/]{22}==$/.test(request.headers.get('sec-websocket-key') ?? '');
}
function safeOrigin(request) {
  const supplied = request.headers.get('origin');
  return !supplied || supplied === origin;
}
function requestGrant(request) {
  const authorization = request.headers.get('authorization');
  if (authorization === `Bearer ${capability}`) return managementGrant;
  if (!authorization?.startsWith('Bearer ')) return null;
  const grant = vmGrants.get(authorization.slice(7));
  if (!grant?.lifecycle.in('owned') || !grant.owner.lifecycle.in('listening', 'connected')) return null;
  return grant;
}
function revokeVmGrant(grant, event = 'revoke') {
  if (!grant.lifecycle.send(event)) return;
  grant.revoked = true;
  clearTimeout(grant.expiry);
  vmGrants.delete(grant.capability);
  grant.controller.abort(Error('VM capability ownership ended'));
  for (const socket of grant.sockets) {
    socket.data.closed = true;
    socket.data.child?.kill();
    socket.data.child?.terminal?.close();
    socket.close(1001, 'VM capability ownership ended');
  }
}
function allowedAuthArguments(argv) {
  if (!Array.isArray(argv) || !argv.length || argv.length > 12 || argv.some(arg => typeof arg !== 'string' || /[\x00-\x1f\x7f]/.test(arg))) return false;
  const [command, ...args] = argv;
  if (!['providers', 'accounts', 'login', 'logout', 'usage', 'check'].includes(command)) return false;
  const positionals = [];
  const seen = new Set();
  for (let index = 0; index < args.length; index++) {
    const arg = args[index];
    if (arg.startsWith('--')) {
      if (seen.has(arg)) return false;
      seen.add(arg);
      if (arg === '--json') continue;
      if (arg === '--all' && command === 'logout') continue;
      if (arg === '--headless' && command === 'login') continue;
      if (arg === '--account' && command === 'logout') {
        const account = args[++index];
        if (!account || account.startsWith('-') || /[/\\\x00-\x1f\x7f]/.test(account) || account.length > 256) return false;
        continue;
      }
      return false;
    }
    if (!providerIds.has(arg)) return false;
    positionals.push(arg);
  }
  if (seen.has('--all') && seen.has('--account')) return false;
  return ['login', 'logout'].includes(command) ? positionals.length === 1
    : ['check', 'accounts'].includes(command) ? positionals.length <= 1
    : positionals.length === 0;
}
function authMessage(socket, message) {
  const frame = JSON.parse(String(message));
  if (socket.data.grant?.revoked) throw Error('VM auth capability has been revoked');
  if (frame.type === 'start') {
    if (socket.data.child || !allowedAuthArguments(frame.argv)) throw Error('Auth command rejected');
    const cols = Math.min(240, Math.max(20, Number(frame.cols) || 80));
    const rows = Math.min(100, Math.max(4, Number(frame.rows) || 24));
    const child = spawn([helper, ...frame.argv], {
      env: helperEnvironment(), timeout: 30 * 60 * 1000,
      terminal: {cols, rows, name: 'xterm-256color', data(terminal, bytes) {
        if (!socket.data.closed) socket.send(JSON.stringify({type: 'stdout', data: Buffer.from(bytes).toString('base64')}));
        if (socket.getBufferedAmount() > 1024 * 1024) socket.close(1009, 'Auth terminal consumer too slow');
      }},
    });
    socket.data.child = child;
    child.exited.then(code => {
      if (!socket.data.closed) {
        socket.send(JSON.stringify({type: 'exit', code}));
        socket.close(1000, 'Auth command finished');
      }
      child.terminal?.close();
    });
  } else if (frame.type === 'stdin') {
    if (typeof frame.data !== 'string' || frame.data.length > 65536) throw Error('Invalid auth terminal input');
    socket.data.child?.terminal?.write(Buffer.from(frame.data, 'base64'));
  } else if (frame.type === 'resize') {
    socket.data.child?.terminal?.resize(Math.min(240, Math.max(20, Number(frame.cols) || 80)), Math.min(100, Math.max(4, Number(frame.rows) || 24)));
  } else throw Error('Unknown auth terminal frame');
}
const publicGatewayRoutes = new Map([
  ['/v1/sting/stream', 'POST'],
  ['/v1/models', 'GET'],
  ['/v1/usage', 'GET'],
  ['/v1/credentials/check', 'GET'],
]);
const server = Bun.serve({hostname: host, port, idleTimeout: 255,
  async fetch(request, server) {
    let requestCapability;
    try {
      const url = new URL(request.url);
      requestCapability = request.headers.get('authorization')?.replace(/^Bearer /, '') || url.searchParams.get('cap');
      const access = requestGrant(request);
      const guestRequest = url.pathname.startsWith('/auth/') && url.host === `192.168.127.254:${port}` && access;
      if ((url.host !== new URL(origin).host && !guestRequest) || !safeOrigin(request)) return new Response('Origin rejected', {status: 403, headers});
      if (url.pathname === '/session') {
        const vmId = url.searchParams.get('vmId');
        if (request.method === 'DELETE') {
          const token = request.headers.get('authorization')?.replace(/^Bearer /, '');
          const grant = vmGrants.get(token);
          if (!grant || grant.vmId !== vmId) return new Response('VM capability rejected', {status: 403, headers});
          if (grant.owner) await releaseRelay(grant.owner);
          else revokeVmGrant(grant);
          return new Response(null, {status: 204, headers});
        }
        if (request.method !== 'GET') return new Response('Session requires GET or DELETE', {status: 405, headers});
        let token = capability;
        if (vmId !== null) {
          if (!/^[a-f0-9]{8}-[a-f0-9]{4}-[a-f0-9]{4}-[a-f0-9]{4}-[a-f0-9]{12}$/.test(vmId)) return new Response('Invalid VM identity', {status: 400, headers});
          for (const grant of vmGrants.values()) {
            if (grant.vmId !== vmId) continue;
            if (grant.lifecycle.in('owned')) return new Response('VM identity already owns a relay', {status: 409, headers});
            revokeVmGrant(grant);
          }
          if (vmGrants.size >= 32) return new Response('Pending VM session limit reached', {status: 429, headers});
          token = crypto.randomUUID() + crypto.randomUUID();
          const grant = {kind: 'vm', vmId, capability: token, owner: null, revoked: false, sockets: new Set(), controller: new AbortController(), expiry: null, lifecycle: createMachine(grantMachine, lifecycleHooks('grant'))};
          grant.expiry = setTimeout(() => revokeVmGrant(grant, 'expire'), 300000);
          vmGrants.set(token, grant);
        }
        return Response.json({capability: token, vmId, authAvailable: true, gatewayUrl: `http://192.168.127.254:${port}/auth`, bridgeUrl: `ws://192.168.127.254:${port}/auth/terminal`}, {headers});
      }
      if (url.pathname === '/network-proof') return new Response('STING_FETCH_ENDPOINT\n', {headers: {...headers, 'Content-Type': 'text/plain', 'Access-Control-Allow-Origin': '*'}});
      if (url.pathname === '/relay') {
        const grant = vmGrants.get(url.searchParams.get('cap'));
        if (!grant?.lifecycle.in('pending') || grant.vmId !== url.searchParams.get('vmId') || request.headers.get('origin') !== origin) return new Response('Relay capability rejected', {status: 403, headers});
        const callback = url.searchParams.get('callback');
        const callbackPort = callback ? Number(callback) : null;
        if (callback && (!/^[1-9]\d{3,4}$/.test(callback) || !callbackPorts.has(callbackPort))) return new Response('Only a selected provider registry callback port may be forwarded', {status: 400, headers});
        if (!websocketIntent(request)) return new Response('WebSocket upgrade required', {status: 426, headers});
        if (relayOwner) return new Response('This host relay already has an active or starting VM; stop it before another boot', {status: 409, headers});
        const owner = {grant, callbackPort, child: null, callback6: null, callbackConnections: new Set(), socket: null, release: null, lifecycle: createMachine(relayMachine, lifecycleHooks('relay'))};
        grant.owner = owner;
        grant.lifecycle.send('claim');
        clearTimeout(grant.expiry);
        relayOwner = owner;
        try {
          await startRelay(owner, request.signal);
          request.signal.throwIfAborted();
          if (!owner.lifecycle.in('listening')) throw Error('Host relay startup was cancelled');
          if (server.upgrade(request, {headers, data: {kind: 'relay', owner, upstream: null, pending: [], closed: false}})) return;
          await releaseRelay(owner);
          return new Response('WebSocket upgrade required', {status: 426, headers});
        } catch (error) {
          await releaseRelay(owner);
          console.error('Host relay startup: ' + String(error));
          return new Response(request.signal.aborted ? 'Host relay startup cancelled' : error.message, {status: request.signal.aborted ? 499 : 502, headers});
        }
      }
      if (url.pathname === '/auth/terminal' || url.pathname === '/auth-terminal') {
        const browserAuth = url.pathname === '/auth-terminal' && request.headers.get('origin') === origin && url.searchParams.get('cap') === capability;
        if (!access && !browserAuth) return new Response('Auth capability rejected', {status: 403, headers});
        if (server.upgrade(request, {headers, data: {kind: 'auth', grant: access || managementGrant, child: null, closed: false}})) return;
        return new Response('WebSocket upgrade required', {status: 426, headers});
      }
      if (url.pathname.startsWith('/auth/')) {
        if (!access) return new Response('Bridge capability rejected', {status: 401, headers});
        const upstreamPath = url.pathname.slice('/auth'.length);
        if (publicGatewayRoutes.get(upstreamPath) !== request.method) {
          return new Response('Host credential RPC is not exposed to browser guests', {status: 403, headers});
        }
        const target = new URL(upstreamPath + url.search, gateway.url);
        const upstreamHeaders = new Headers(request.headers);
        for (const name of ['host', 'origin', 'cookie']) upstreamHeaders.delete(name);
        upstreamHeaders.set('authorization', `Bearer ${gateway.token}`);
        const signal = access.kind === 'vm' ? AbortSignal.any([request.signal, access.controller.signal]) : request.signal;
        const response = await fetch(target, {method: request.method, headers: upstreamHeaders, body: ['GET', 'HEAD'].includes(request.method) ? undefined : request.body, redirect: 'manual', signal});
        const resultHeaders = new Headers(response.headers);
        for (const [name, value] of Object.entries(headers)) resultHeaders.set(name, value);
        resultHeaders.delete('set-cookie');
        return new Response(response.body, {status: response.status, headers: resultHeaders});
      }
      if (url.pathname === '/api/auth/providers') {
        return Response.json(await providerRegistry(), {headers});
      }
      if (url.pathname === '/api/auth/check') {
        if (request.method !== 'GET') return new Response('Credential check requires GET', {status: 405, headers: {...headers, Allow: 'GET'}});
        if (!access) return new Response('Auth capability rejected', {status: 401, headers});
        const response = await fetch(new URL('/v1/credentials/check', gateway.url), {headers: {authorization: `Bearer ${gateway.token}`}, signal: request.signal});
        return new Response(response.body, {status: response.status, headers: {...headers, 'Content-Type': 'application/json'}});
      }
      if (!['GET', 'HEAD'].includes(request.method)) return new Response('Static assets require GET or HEAD', {status: 405, headers: {...headers, Allow: 'GET, HEAD'}});
      const pathname = decodeURIComponent(url.pathname);
      const resource = /^\/assets\/resource\/([a-f0-9]{64})\/(.*)$/.exec(pathname);
      if (resource) return await immutableResource(request, resource[1], resource[2]);
      const versioned = /^\/assets\/([a-f0-9]{64})\/(.*)$/.exec(pathname);
      if (versioned) return await immutableAsset(request, versioned[1], versioned[2]);
      if (pathname.startsWith('/assets/') || pathname.startsWith('/api/')) return new Response('Not found', {status: 404, headers});
      const current = Bun.file(path.join(publicDirectory, 'artifacts.json'));
      if (!await current.exists()) return new Response('Artifact unavailable. Run: bun browser-linux/build.mjs --serve', {status: 404, headers});
      if (pathname === '/artifacts.json') return new Response(request.method === 'HEAD' ? null : current, {headers: {...headers, 'Content-Type': 'application/json;charset=utf-8', 'Content-Length': String(current.size)}});
      const manifest = await current.json();
      const name = pathname === '/' ? 'index.html' : pathname.slice(1);
      if (!manifest.assetBundle || !Object.hasOwn(manifest.artifacts, name)) return new Response('Not found', {status: 404, headers});
      return new Response(null, {status: 302, headers: {...headers, Location: manifest.assetBundle.prefix + name + url.search}});
    } catch (error) {
      let message = String(error).replaceAll(capability, '[redacted]').replaceAll(relayCapability, '[redacted]');
      if (requestCapability) message = message.replaceAll(requestCapability, '[redacted]');
      console.error(message);
      return new Response('Runtime request failed', {status: 500, headers});
    }
  },
  websocket: {
    maxPayloadLength: 1024 * 1024,
    open(socket) {
      sockets.add(socket);
      if (socket.data.grant?.kind === 'vm') {
        if (socket.data.grant.revoked) { socket.close(1008, 'VM capability ownership ended'); return; }
        socket.data.grant.sockets.add(socket);
      }
      if (socket.data.kind !== 'relay') return;
      const owner = socket.data.owner;
      if (owner !== relayOwner || !owner.lifecycle.send('connect')) { socket.close(1011, 'Relay ownership ended'); return; }
      owner.socket = socket;
      owner.grant.sockets.add(socket);
      let upstream;
      try { upstream = new WebSocket(`ws://${host}:${relayPort}`, {headers: {Authorization: `Bearer ${relayCapability}`, Origin: ''}}); }
      catch { socket.close(1011, 'Host network relay failed'); return; }
      upstream.binaryType = 'arraybuffer';
      socket.data.upstream = upstream;
      upstream.onopen = () => {
        if (socket.data.closed || !owner.lifecycle.in('connected') || relayOwner !== owner) { upstream.close(); return; }
        for (const chunk of socket.data.pending) upstream.send(chunk);
        socket.data.pending = [];
      };
      upstream.onmessage = event => { if (!socket.data.closed) socket.send(event.data); };
      upstream.onerror = event => {
        if (socket.data.closed) return;
        const detail = String(event.message || 'connection error').replaceAll(relayCapability, '[redacted]').slice(0, 300);
        console.error('Private network relay error: ' + detail);
        socket.close(1011, 'Host network relay failed');
      };
      upstream.onclose = event => {
        if (socket.data.closed) return;
        console.error(`Private network relay closed: code=${event.code}, clean=${event.wasClean}`);
        socket.close(1011, 'Host network relay disconnected');
      };
    },
    message(socket, message) {
      if (socket.data.kind === 'auth') {
        try { authMessage(socket, message); } catch { socket.close(1008, 'Auth protocol rejected'); }
        return;
      }
      const data = typeof message === 'string' ? message : new Uint8Array(message);
      if (socket.data.upstream?.readyState === WebSocket.OPEN) socket.data.upstream.send(data);
      else {
        if (socket.data.pending.length >= 64) { socket.close(1009, 'Relay startup queue exceeded'); return; }
        socket.data.pending.push(data);
      }
    },
    close(socket) {
      socket.data.closed = true;
      socket.data.pending = [];
      socket.data.upstream?.close();
      socket.data.child?.kill();
      socket.data.child?.terminal?.close();
      sockets.delete(socket);
      socket.data.grant?.sockets?.delete(socket);
      socket.data.owner?.grant?.sockets.delete(socket);
      if (socket.data.kind === 'relay') void releaseRelay(socket.data.owner);
    },
  },
});
function stop() {
  for (const socket of sockets) socket.close(1001, 'Server shutdown');
  for (const child of children) { child.kill(); child.terminal?.close(); }
  server.stop(true);
}
process.on('SIGINT', () => { stop(); process.exit(0); });
process.on('SIGTERM', () => { stop(); process.exit(0); });
console.log(`Sting browser Linux: ${origin}/ (COOP/COEP; packaged host AuthEngine; explicit relay)`);
