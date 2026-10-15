#!/usr/bin/env bun
import path from 'node:path';
import net from 'node:net';

const root = import.meta.dir;
const host = '127.0.0.1';
const port = Number(process.env.STING_BROWSER_PORT || 8788);
const origin = `http://${host}:${port}`;
const capability = crypto.randomUUID() + crypto.randomUUID();
const relayCapability = crypto.randomUUID() + crypto.randomUUID();
const relayPort = 18889;
const children = new Set();
const sockets = new Set();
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
  path.join(root, '../../go/bin/sting-auth'),
  path.join(root, '../../c/bin/sting-auth'),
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
  owner.cancelled = true;
  if (owner.child?.exitCode === null) owner.child.kill();
  for (const connection of owner.callbackConnections) connection.destroy();
  const callbackClosed = new Promise(resolve => {
    if (!owner.callback6?.listening) { resolve(); return; }
    owner.callback6.close(resolve);
  });
  owner.release = Promise.all([owner.child?.exited, callbackClosed]).then(() => {
    if (relayOwner === owner) relayOwner = undefined;
  });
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
      if (owner.cancelled || !owner.socket || owner.socket.data.closed) { connection.destroy(); return; }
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
    if (owner.cancelled || owner.child.exitCode !== null) throw Error('Host network relay exited during startup; selected callback requires both loopback families and an unused port');
    try {
      const socket = await Bun.connect({hostname: host, port: relayPort, socket: {
        data() {}, open(socket) { socket.end(); }, error() {},
      }});
      socket.end();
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
function bearer(request) {
  return request.headers.get('authorization') === `Bearer ${capability}`;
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
    try {
      const url = new URL(request.url);
      const guestRequest = url.pathname.startsWith('/auth/') && url.host === `192.168.127.254:${port}` && bearer(request);
      if ((url.host !== new URL(origin).host && !guestRequest) || !safeOrigin(request)) return new Response('Origin rejected', {status: 403, headers});
      if (url.pathname === '/session') return Response.json({capability, authAvailable: true, gatewayUrl: `http://192.168.127.254:${port}/auth`, bridgeUrl: `ws://192.168.127.254:${port}/auth/terminal`}, {headers});
      if (url.pathname === '/network-proof') return new Response('STING_FETCH_ENDPOINT\n', {headers: {...headers, 'Content-Type': 'text/plain', 'Access-Control-Allow-Origin': '*'}});
      if (url.pathname === '/relay') {
        if (url.searchParams.get('cap') !== capability || request.headers.get('origin') !== origin) return new Response('Relay capability rejected', {status: 403, headers});
        const callback = url.searchParams.get('callback');
        const callbackPort = callback ? Number(callback) : null;
        if (callback && (!/^[1-9]\d{3,4}$/.test(callback) || !callbackPorts.has(callbackPort))) return new Response('Only a selected provider registry callback port may be forwarded', {status: 400, headers});
        if (!websocketIntent(request)) return new Response('WebSocket upgrade required', {status: 426, headers});
        if (relayOwner) return new Response('This host relay already has an active or starting VM; stop it before another boot', {status: 409, headers});
        const owner = {callbackPort, child: null, callback6: null, callbackConnections: new Set(), socket: null, cancelled: false, release: null};
        relayOwner = owner;
        try {
          await startRelay(owner, request.signal);
          request.signal.throwIfAborted();
          if (owner.cancelled) throw Error('Host relay startup was cancelled');
          if (server.upgrade(request, {data: {kind: 'relay', owner, upstream: null, pending: [], closed: false}})) return;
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
        if (!bearer(request) && !browserAuth) return new Response('Auth capability rejected', {status: 403, headers});
        if (server.upgrade(request, {data: {kind: 'auth', child: null, closed: false}})) return;
        return new Response('WebSocket upgrade required', {status: 426, headers});
      }
      if (url.pathname.startsWith('/auth/')) {
        if (!bearer(request)) return new Response('Bridge capability rejected', {status: 401, headers});
        const upstreamPath = url.pathname.slice('/auth'.length);
        if (publicGatewayRoutes.get(upstreamPath) !== request.method) {
          return new Response('Host credential RPC is not exposed to browser guests', {status: 403, headers});
        }
        const target = new URL(upstreamPath + url.search, gateway.url);
        const upstreamHeaders = new Headers(request.headers);
        for (const name of ['host', 'origin', 'cookie']) upstreamHeaders.delete(name);
        upstreamHeaders.set('authorization', `Bearer ${gateway.token}`);
        const response = await fetch(target, {method: request.method, headers: upstreamHeaders, body: ['GET', 'HEAD'].includes(request.method) ? undefined : request.body, redirect: 'manual', signal: request.signal});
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
        if (!bearer(request)) return new Response('Auth capability rejected', {status: 401, headers});
        const response = await fetch(new URL('/v1/credentials/check', gateway.url), {headers: {authorization: `Bearer ${gateway.token}`}, signal: request.signal});
        return new Response(response.body, {status: response.status, headers: {...headers, 'Content-Type': 'application/json'}});
      }
      const pathname = url.pathname === '/' ? '/index.html' : decodeURIComponent(url.pathname);
      const filename = path.resolve(root, 'public', '.' + pathname);
      if (!filename.startsWith(path.join(root, 'public') + path.sep)) return new Response('Not found', {status: 404, headers});
      const file = Bun.file(filename);
      if (!await file.exists()) return new Response('Artifact unavailable. Run: bun browser-linux/build.mjs --serve', {status: 404, headers});
      const compressed = Bun.file(filename + '.gzip');
      if (request.headers.get('accept-encoding')?.split(',').some(value => value.trim().startsWith('gzip')) && await compressed.exists()) {
        return new Response(compressed, {headers: {...headers, 'Content-Type': file.type, 'Content-Encoding': 'gzip', 'Vary': 'Accept-Encoding'}});
      }
      return new Response(file, {headers});
    } catch (error) {
      console.error(String(error));
      return new Response('Runtime request failed', {status: 500, headers});
    }
  },
  websocket: {
    maxPayloadLength: 1024 * 1024,
    open(socket) {
      sockets.add(socket);
      if (socket.data.kind !== 'relay') return;
      const owner = socket.data.owner;
      if (owner !== relayOwner || owner.cancelled) { socket.close(1011, 'Relay ownership ended'); return; }
      owner.socket = socket;
      let upstream;
      try { upstream = new WebSocket(`ws://${host}:${relayPort}`, {headers: {Authorization: `Bearer ${relayCapability}`, Origin: ''}}); }
      catch { socket.close(1011, 'Host network relay failed'); return; }
      upstream.binaryType = 'arraybuffer';
      socket.data.upstream = upstream;
      upstream.onopen = () => {
        if (socket.data.closed || owner.cancelled || relayOwner !== owner) { upstream.close(); return; }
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
