// Integration-owner entrypoint. Runs the actual browser server and packaged
// engine with isolated stores, fake grants and local-only OAuth endpoints.
// No model/provider request, browser profile, or user auth directory is used.
import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { mkdtemp, mkdir, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import type { FileSink, Subprocess } from "bun";

const [helperArg, ...binaryArgs] = process.argv.slice(2);
assert(helperArg && binaryArgs.length, "usage: bun impl/go/auth/bridge-proof.ts bin/sting-auth impl/go/bin/sting impl/c/bin/sting");
const helper = resolve(helperArg), binaries = binaryArgs.map(value => resolve(value));
const directory = await mkdtemp(join(tmpdir(), "sting-native-bridge-proof-"));
const children = new Set<Subprocess>();
let host: Subprocess<"ignore", "pipe", "pipe"> | undefined;
let session: { capability: string };
let origin = "";
let challenge = "", redirect = "";
let deviceExchanges = 0, pkceExchanges = 0;
const provider = Bun.serve({ hostname: "127.0.0.1", port: 0, async fetch(request) {
  const url = new URL(request.url);
  if (url.pathname === "/device") {
    const input = await request.json() as { code: string };
    assert.equal(input.code, "BRIDGE-DEVICE-FAKE"); deviceExchanges++;
    return Response.json({ access: "isolated-bridge-device-access", refresh: "isolated-bridge-device-refresh", expires: Date.now()+3_600_000, accountId: "isolated-device-account" });
  }
  if (url.pathname === "/oauth/authorize") {
    assert.equal(url.searchParams.get("code_challenge_method"), "S256");
    challenge = url.searchParams.get("code_challenge")!; redirect = url.searchParams.get("redirect_uri")!;
    const callback = new URL(redirect); callback.searchParams.set("code", "isolated-native-code"); callback.searchParams.set("state", url.searchParams.get("state")!);
    return Response.redirect(callback.href);
  }
  if (url.pathname === "/oauth/token") {
    const form = new URLSearchParams(await request.text());
    assert.equal(form.get("code"), "isolated-native-code"); assert.equal(form.get("redirect_uri"), redirect);
    assert.equal(createHash("sha256").update(form.get("code_verifier")!).digest("base64url"), challenge); pkceExchanges++;
    return Response.json({ access_token: "isolated-native-pkce-access", refresh_token: "isolated-native-pkce-refresh", expires_in: 3600 });
  }
  if (url.pathname === "/oauth/userinfo") return Response.json({ sub: "isolated-pkce-account", email: "bridge@example.invalid" });
  return new Response("Not a proof endpoint", { status: 404 });
}});
const base = `http://127.0.0.1:${provider.port}`;
const config = join(directory, "config.json");
const env: Record<string, string> = {
  PATH: directory, HOME: directory, XDG_CONFIG_HOME: join(directory, "config"), XDG_DATA_HOME: join(directory, "data"),
  CLAUDE_CONFIG_DIR: join(directory, "claude"), CODEX_HOME: join(directory, "codex"),
  STING_AUTH_STORE: join(directory, "auth.db"), STING_AUTH_CONFIG: config, STING_AUTH_HELPER: helper,
  STENCIL_AUTH_URL: base, STENCIL_BASE_URL: base,
};
const watchdog = setTimeout(() => { for (const child of children) child.kill("SIGKILL"); console.error("Native bridge proof exceeded 180 seconds"); process.exit(124); }, 180_000);

const callbackReservation = Bun.serve({hostname: "127.0.0.1", port: 0, fetch: () => new Response()});
env.STENCIL_REDIRECT_URI = `http://127.0.0.1:${callbackReservation.port}/callback`;
callbackReservation.stop(true);
async function startHost() {
  if (host) { host.kill("SIGTERM"); await host.exited; children.delete(host); }
  const reservation = Bun.serve({hostname: "127.0.0.1", port: 0, fetch: () => new Response()});
  const port = reservation.port; reservation.stop(true); origin = `http://127.0.0.1:${port}`;
  host = Bun.spawn([process.execPath, resolve(import.meta.dir, "../../../browser-linux/serve.mjs")], {env: {...env, STING_BROWSER_PORT: String(port)}, stdin: "ignore", stdout: "pipe", stderr: "pipe"});
  children.add(host);
  // Drain both streams so a proof failure cannot back up the host's diagnostics.
  const logs = Promise.all([new Response(host.stdout).text(), new Response(host.stderr).text()]);
  while (true) {
    if (host.exitCode !== null) throw Error(`Actual server exited: ${(await logs).join("\n")}`);
    try { const response = await fetch(origin+"/session"); if (response.ok) { session = await response.json() as typeof session; return; } } catch {}
    await Bun.sleep(10);
  }
}

async function run(binary: string, args: string[], interact?: (text: string, child: Subprocess) => Promise<void>, expected = 0) {
  const child = Bun.spawn([binary, ...args], {env: {...env, STING_AUTH_HELPER: "/must-not-launch-a-guest-helper", STING_AUTH_BRIDGE_URL: origin.replace("http:", "ws:")+"/auth/terminal", STING_AUTH_BRIDGE_TOKEN: session.capability}, stdin: "pipe", stdout: "pipe", stderr: "pipe"});
  children.add(child); let output = "";
  const reader = (async () => { for await (const bytes of child.stdout) { output += new TextDecoder().decode(bytes); if (interact) await interact(output, child); } })();
  const diagnostic = new Response(child.stderr).text();
  try {
    await reader; const [status, errors] = await Promise.all([child.exited, diagnostic]); assert.equal(status, expected, `${binary} ${args.join(" ")}: ${errors}\n${output}`);
    assert(!output.includes("isolated-bridge-device-refresh") && !output.includes("isolated-native-pkce-refresh"), "Refresh grant escaped host storage"); return output;
  } finally { if (child.exitCode === null) child.kill("SIGTERM"); await child.exited; children.delete(child); }
}

try {
  await mkdir(env.XDG_CONFIG_HOME, {recursive: true}); await mkdir(env.XDG_DATA_HOME, {recursive: true});
  await writeFile(config, "{}", {mode: 0o600}); await startHost();
  const reference = Bun.spawn([helper, "providers", "--json"], {env, stdin: "ignore", stdout: "pipe", stderr: "pipe"}); children.add(reference);
  const [registryText, registryDiagnostic, referenceCode] = await Promise.all([new Response(reference.stdout).text(), new Response(reference.stderr).text(), reference.exited]); children.delete(reference);
  assert.equal(referenceCode, 0, registryDiagnostic); const registry = JSON.parse(registryText); assert.equal(registry.length, 94);
  const hash = (value: unknown) => createHash("sha256").update(JSON.stringify(value)).digest("hex");
  for (const binary of binaries) {
    const actual = JSON.parse(await run(binary, ["providers", "--json"])); assert.equal(hash(actual), hash(registry));
    console.log(JSON.stringify({binary, providers: actual.length, registry_sha256: hash(actual), guest_helper: "not launched"}));
  }
  for (const route of ["/auth/v1/sting/resolve", "/auth/v1/sting/%72esolve", "/auth/v1/sting/private/resolve"]) {
    assert.equal((await fetch(origin+route, {method: "POST", headers: {Authorization: `Bearer ${session.capability}`}, body: "{}"})).status, 403);
  }
  // A migrated VM must not inherit another launch's usable host capability.
  const managementSession = session;
  const issuedCapabilities = new Set<string>();
  for (const binary of binaries) {
    const vmId = crypto.randomUUID();
    const minted = await fetch(origin + "/session?vmId=" + vmId);
    assert.equal(minted.status, 200);
    const vmSession = await minted.json() as {capability: string; vmId: string};
    assert.equal(vmSession.vmId, vmId);
    assert.notEqual(vmSession.capability, managementSession.capability);
    assert(!issuedCapabilities.has(vmSession.capability));
    issuedCapabilities.add(vmSession.capability);
    const wrongOwner = await fetch(origin + "/relay?cap=" + encodeURIComponent(vmSession.capability) + "&vmId=" + crypto.randomUUID(), {headers: {Origin: origin}});
    assert.equal(wrongOwner.status, 403);
    const beforeRelay = await fetch(origin + "/auth/v1/models", {headers: {Authorization: `Bearer ${vmSession.capability}`}});
    assert.equal(beforeRelay.status, 401);
    const opened = Promise.withResolvers<void>();
    const closed = Promise.withResolvers<void>();
    const relay = new WebSocket(origin.replace("http:", "ws:") + "/relay?cap=" + encodeURIComponent(vmSession.capability) + "&vmId=" + vmId, {headers: {Origin: origin}});
    relay.onopen = () => opened.resolve();
    relay.onerror = () => opened.reject(Error("Actual VM relay capability failed"));
    relay.onclose = () => closed.resolve();
    try {
      await opened.promise;
      session = vmSession;
      assert.equal(hash(JSON.parse(await run(binary, ["providers", "--json"]))), hash(registry));
      const revoked = await fetch(origin + "/session?vmId=" + vmId, {method: "DELETE", headers: {Authorization: `Bearer ${vmSession.capability}`}});
      assert.equal(revoked.status, 204);
      await closed.promise;
      const stale = await fetch(origin + "/auth/v1/models", {headers: {Authorization: `Bearer ${vmSession.capability}`}});
      assert.equal(stale.status, 401);
      console.log(JSON.stringify({binary, runtime_capability: "fresh-bound-and-revoked", guest_helper: "not launched"}));
    } finally {
      relay.close();
      session = managementSession;
      await fetch(origin + "/session?vmId=" + vmId, {method: "DELETE", headers: {Authorization: `Bearer ${vmSession.capability}`}});
    }
  }
  // Explicit test extension exercises the engine's real prompt/PTY interface;
  // the built-in stencil provider below exercises its actual PKCE implementation.
  const extension = join(directory, "device-fixture.mjs");
  await writeFile(extension, `export function register({registerOAuthProvider}) { registerOAuthProvider({id:"sting-device-bridge-proof",name:"Isolated device bridge proof",async login(callbacks) { callbacks.onAuth({url:${JSON.stringify(base+"/device")},instructions:"BRIDGE_DEVICE_READY"}); const code=await callbacks.onPrompt({message:"Enter fake device code:"}); const response=await fetch(${JSON.stringify(base+"/device")},{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify({code}),signal:callbacks.signal}); if(!response.ok) throw Error("Fake device exchange failed"); return response.json(); },async refreshToken(){throw Error("Proof grant is not expired");},getApiKey(credential){return credential.access;}}); }`, {mode: 0o600});
  await writeFile(config, JSON.stringify({extensions: [extension]}), {mode: 0o600}); await startHost();
  for (const binary of binaries) {
    let answered = false;
    await run(binary, ["login", "sting-device-bridge-proof", "--headless"], async (text, child) => {
      if (!answered && text.includes("Enter fake device code:")) { answered = true; (child.stdin as FileSink).write("BRIDGE-DEVICE-FAKE\n"); }
    }); assert(answered);
    let launched = false;
    await run(binary, ["login", "stencil", "--json"], async text => {
      const launch = text.match(/http:\/\/127\.0\.0\.1:\d+\/launch/);
      if (!launched && launch && text.includes("Paste authorization code or redirect URL:")) { launched = true; const response = await fetch(launch[0]); assert(response.ok); }
    }); assert(launched);
    const accounts = JSON.parse(await run(binary, ["accounts", "--json"]));
    assert(accounts.some((row: {provider: string}) => row.provider === "sting-device-bridge-proof"));
    assert(accounts.some((row: {provider: string}) => row.provider === "stencil"));
    await run(binary, ["logout", "sting-device-bridge-proof", "--all"]); await run(binary, ["logout", "stencil", "--all"]);
    console.log(JSON.stringify({binary, fake_device_prompt: "passed", builtin_pkce: "passed", private_resolution: "denied"}));
  }
  assert.equal(deviceExchanges, binaries.length); assert.equal(pkceExchanges, binaries.length);
} finally {
  clearTimeout(watchdog);
  for (const child of children) child.kill("SIGTERM");
  await Promise.all([...children].map(child => child.exited)); provider.stop(true);
  await rm(directory, {recursive: true, force: true});
}
