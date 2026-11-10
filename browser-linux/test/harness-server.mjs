// Serves web/ with the COOP/COEP headers app.mjs requires, a fake /session
// endpoint and test/fake-vm.html in place of the QEMU guest. No build needed.
import path from 'node:path';
const root = path.join(import.meta.dir, '..');
const headers = {
  'Cross-Origin-Opener-Policy': 'same-origin',
  'Cross-Origin-Embedder-Policy': 'require-corp',
  'Cache-Control': 'no-store',
};
const files = new Map([
  ['/vm.html', path.join(import.meta.dir, 'fake-vm.html')],
  ['/xterm.js', path.join(root, 'node_modules/@xterm/xterm/lib/xterm.js')],
  ['/xterm.css', path.join(root, 'node_modules/@xterm/xterm/css/xterm.css')],
]);
export function startHarness(port = 0) {
  const server = Bun.serve({hostname: '127.0.0.1', port, async fetch(request) {
    const url = new URL(request.url);
    if (url.pathname === '/session') {
      if (request.method === 'DELETE') return new Response(null, {status: 204, headers});
      const vmId = url.searchParams.get('vmId');
      return Response.json({capability: crypto.randomUUID(), vmId, authAvailable: true, gatewayUrl: 'http://192.168.127.254/auth', bridgeUrl: 'ws://192.168.127.254/auth/terminal'}, {headers});
    }
    if (url.pathname === '/api/auth/providers') return Response.json([], {headers});
    const name = url.pathname === '/' ? '/index.html' : url.pathname;
    const file = Bun.file(files.get(name) ?? path.join(root, 'web', name.slice(1)));
    if (!await file.exists()) return new Response('Not found: ' + name, {status: 404, headers});
    return new Response(file, {headers: {...headers, 'Content-Type': file.type}});
  }});
  return {server, origin: `http://127.0.0.1:${server.port}`, stop: () => server.stop(true)};
}
if (import.meta.main) {
  const {origin} = startHarness(Number(process.env.STING_HARNESS_PORT || 8799));
  console.log('Host harness (fake guest): ' + origin + '/  scenarios: ?scenario=ok|save-fail|boot-fail|hang');
}
