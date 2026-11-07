import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { mkdtemp, readFile, stat, writeFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import { array, object, text } from "./json";
import type { Subprocess } from "bun";
import { verifyPackage } from "./package-proof";

const helper = resolve(process.argv[2] || join(import.meta.dir, "../bin/sting-auth"));
await verifyPackage(helper);
const directory = await mkdtemp(join(tmpdir(), "sting-auth-proof-"));
const store = join(directory, "auth.db");
const config = join(directory, "auth-config.json");
let refreshes = 0;
let generation = 0;
let usageCalls = 0;
let modelCalls = 0;
let foreignRefreshes = 0;
let foreignNewer: string | undefined;
let foreignFile: string | undefined;
let stencilAuthorization: { challenge: string; redirect: string } | undefined;
let stencilExchanges = 0;
let gateway: Subprocess<"pipe", "pipe", "pipe"> | undefined;
const provider = Bun.serve({ hostname: "127.0.0.1", port: 0, async fetch(req) {
  const url = new URL(req.url);
  const path = url.pathname;
  if (path === "/login") return Response.json({ access: "proof-access-0", refresh: "proof-refresh-0", expires: 1, accountId: "proof-account", email: "proof@example.invalid", orgId: "proof-org", orgName: "Isolated proof" });
  if (path === "/oauth/authorize") {
    assert.equal(url.searchParams.get("code_challenge_method"), "S256");
    assert(url.searchParams.get("state"));
    stencilAuthorization = { challenge: text(url.searchParams.get("code_challenge")), redirect: text(url.searchParams.get("redirect_uri")) };
    const callback = new URL(stencilAuthorization.redirect);
    callback.searchParams.set("code", "isolated-stencil-code");
    callback.searchParams.set("state", text(url.searchParams.get("state")));
    return Response.redirect(callback.href, 302);
  }
  if (path === "/oauth/token") {
    const form = new URLSearchParams(await req.text());
    assert(stencilAuthorization);
    assert.equal(form.get("code"), "isolated-stencil-code");
    assert.equal(form.get("redirect_uri"), stencilAuthorization.redirect);
    assert.equal(createHash("sha256").update(text(form.get("code_verifier"))).digest("base64url"), stencilAuthorization.challenge);
    stencilExchanges++;
    return Response.json({ access_token: "isolated-stencil-access", refresh_token: "isolated-stencil-refresh", expires_in: 3600 });
  }
  if (path === "/oauth/userinfo") return Response.json({ sub: "isolated-http-account", email: "http-callback@example.invalid" });
  if (path === "/token") {
    const data = object(await req.json());
    assert.equal(data.refresh_token, `proof-refresh-${generation}`);
    refreshes++; generation++;
    await Bun.sleep(150);
    return Response.json({ access: `proof-access-${generation}`, refresh: `proof-refresh-${generation}`, expires: Date.now() + 3_600_000, accountId: "proof-account", email: "proof@example.invalid" });
  }
  if (path === "/foreign-token") {
    foreignRefreshes++;
    if (foreignNewer && foreignFile) {
      const file = object(JSON.parse(await readFile(foreignFile, "utf8")));
      const oauth = object(file.claudeAiOauth);
      oauth.accessToken = foreignNewer; oauth.refreshToken = "newer-foreign-refresh"; oauth.expiresAt = Date.now() + 3_600_000;
      await writeFile(foreignFile, JSON.stringify(file), { mode: 0o640 });
    }
    return Response.json({ access_token: `foreign-access-${foreignRefreshes}`, refresh_token: `foreign-refresh-${foreignRefreshes}`, expires_in: 3600, account: { uuid: "foreign-account", email_address: "foreign@example.invalid" } });
  }
  if (path === "/usage") {
    usageCalls++;
    assert.equal(req.headers.get("Authorization"), `Bearer proof-access-${generation}`);
    return Response.json({ provider: "sting-local-proof", fetchedAt: Date.now(), limits: [] });
  }
  if (path === "/v1/chat/completions") {
    modelCalls++;
    assert.equal(req.headers.get("Authorization"), `Bearer proof-access-${generation}`);
    const data = object(await req.json()); assert.equal(data.model, "local-model");
    const chunk = (delta: unknown, finish: string | null = null, usage?: unknown) => `data: ${JSON.stringify({ id: "chat-proof", object: "chat.completion.chunk", created: 1, model: "local-model", choices: [{ index: 0, delta, finish_reason: finish }], ...(usage ? { usage } : {}) })}\n\n`;
    return new Response(chunk({ role: "assistant", content: "local unpaid proof" }) + chunk({ tool_calls: [{ index: 0, id: "call-proof", type: "function", function: { name: "probe", arguments: '{"ok":true}' } }] }) + chunk({}, "tool_calls", { prompt_tokens: 4, completion_tokens: 3, total_tokens: 7 }) + "data: [DONE]\n\n", { headers: { "Content-Type": "text/event-stream" } });
  }
  return new Response("No proof route", { status: 404 });
} });
const base = `http://127.0.0.1:${provider.port}`;
const env: Record<string, string> = { PATH: process.env.PATH ?? "/usr/bin:/bin", HOME: directory, XDG_CONFIG_HOME: directory, XDG_DATA_HOME: directory, STING_AUTH_STORE: store, STING_AUTH_CONFIG: config, STING_PROOF_PROVIDER: base, STING_ANTHROPIC_TOKEN_URL: `${base}/foreign-token` };
async function run(args: string[], extra: Record<string, string> = {}, expected = 0): Promise<unknown> {
  const child = Bun.spawn([helper, ...args], { env: { ...env, ...extra }, stdin: "ignore", stdout: "pipe", stderr: "pipe" });
  const [stdout, stderr, status] = await Promise.all([new Response(child.stdout).text(), new Response(child.stderr).text(), child.exited]);
  assert.equal(status, expected, `${args.join(" ")}: ${stderr}`);
  assert(!stdout.includes("proof-refresh-"), "Refresh secret appeared in helper output");
  assert(!stdout.includes('"refresh"') && !stdout.includes('"refreshToken"'), "Refresh field appeared in helper output");
  return JSON.parse(stdout);
}
try {
  await writeFile(config, JSON.stringify({ extensions: [join(import.meta.dir, "fixtures/local-provider.mjs")], models: [{ provider: "sting-local-proof", id: "local-model", api: "openai-completions", baseUrl: `${base}/v1`, contextWindow: 128000, maxTokens: 128 }] }));
  const providers = array(await run(["providers", "--json"]));
  for (const raw of providers) { const row = object(raw); assert.equal(typeof row.login_kind, "string"); assert.equal(typeof row.login, "boolean"); }
  await run(["login", "sting-local-proof", "--headless"]);
  const resolved = await Promise.all(Array.from({ length: 12 }, () => run(["resolve", "sting-local-proof", "--session", "race-proof", "--json"])));
  assert.equal(refreshes, 1, "Independent helper refresh race did not single-flight");
  for (const value of resolved) { const result = object(value); assert.equal(result.token, "proof-access-1"); assert.equal(result.account_id, "proof-account"); assert.equal(result.org_id, "proof-org"); assert(Number(result.authorized_at_ms) > 0); }
  const accounts = array(await run(["accounts", "--json"]));
  assert.equal(accounts.length, 1); assert(!("token" in object(accounts[0])));
  await run(["usage", "--json"]); const cachedCalls = usageCalls; await run(["usage", "--json"]); assert.equal(usageCalls, cachedCalls, "Usage TTL was not shared durably");
  const check = array(await run(["check", "sting-local-proof", "--json"])); assert.equal(object(check[0]).ok, true);
  const overrideConfig = join(directory, "override.json");
  await writeFile(overrideConfig, JSON.stringify({ extensions: [join(import.meta.dir, "fixtures/local-provider.mjs")], runtimeKeys: { "sting-local-proof": "explicit-proof-override" } }));
  const override = object(await run(["resolve", "sting-local-proof", "--json"], { STING_AUTH_CONFIG: overrideConfig })); assert.equal(override.token, "explicit-proof-override"); assert.equal(override.kind, "api_key");
  await run(["resolve", "sting-local-proof", "--rejected-token-env", "REJECTED", "--json"], { REJECTED: "already-stale-token" }); assert.equal(refreshes, 1);
  await run(["resolve", "sting-local-proof", "--rejected-token-env", "REJECTED", "--json"], { REJECTED: "proof-access-1" }); assert.equal(refreshes, 2);
  const capability = "isolated-proof-capability-not-a-real-credential";
  gateway = Bun.spawn([helper, "serve", "--listen", "127.0.0.1:0", "--token-env", "GATEWAY_CAPABILITY", "--stdio-lifetime"], { env: { ...env, GATEWAY_CAPABILITY: capability }, stdin: "pipe", stdout: "pipe", stderr: "pipe" });
  const lineReader = gateway.stdout.getReader(); const ready = await lineReader.read(); assert(ready.value); const address = text(object(JSON.parse(new TextDecoder().decode(ready.value).trim())).url); lineReader.releaseLock();
  assert.equal((await fetch(`${address}/healthz`)).status, 401);
  assert.equal((await fetch(`${address}/healthz`, { headers: { Authorization: `Bearer ${capability}`, Origin: "https://untrusted.invalid" } })).status, 403);
  const response = await fetch(`${address}/v1/sting/stream`, { method: "POST", headers: { Authorization: `Bearer ${capability}`, "Content-Type": "application/json" }, body: JSON.stringify({ model: "sting-local-proof/local-model", system: "Local test only", messages: [{ role: "user", parts: [{ type: "text", text: "probe" }] }], tools: [{ name: "probe", description: "Local proof", schema: { type: "object", properties: { ok: { type: "boolean" } } } }], max_tokens: 128 }) });
  const transcript = await response.text(); assert.equal(response.status, 200, transcript);
  const events = transcript.trim().split("\n").map(line => object(JSON.parse(line)));
  assert(events.some(event => event.type === "delta" && event.text === "local unpaid proof")); assert(events.some(event => event.type === "tool" && event.name === "probe")); assert(events.some(event => event.type === "done")); assert.equal(modelCalls, 1);
  gateway.stdin.end(); assert.equal(await gateway.exited, 0); gateway = undefined;
  foreignFile = join(directory, "claude.json");
  await writeFile(foreignFile, JSON.stringify({ unrelated: { preserve: [1, 2, 3] }, claudeAiOauth: { accessToken: "foreign-old-access", refreshToken: "foreign-old-refresh", expiresAt: 1, scopes: ["preserve-me"], subscriptionType: "proof" } }), { mode: 0o640 });
  await run(["import", "--source", "claude", "--file", foreignFile, "--json"]);
  await run(["resolve", "anthropic", "--json"]);
  let foreign = object(JSON.parse(await readFile(foreignFile, "utf8"))); assert.deepEqual(foreign.unrelated, { preserve: [1, 2, 3] }); assert.deepEqual(object(foreign.claudeAiOauth).scopes, ["preserve-me"]); assert.equal(object(foreign.claudeAiOauth).refreshToken, "foreign-refresh-1"); assert.equal((await stat(foreignFile)).mode & 0o777, 0o640);
  foreignNewer = "newer-foreign-access";
  await run(["resolve", "anthropic", "--force-refresh", "--json"]);
  foreign = object(JSON.parse(await readFile(foreignFile, "utf8"))); assert.equal(object(foreign.claudeAiOauth).accessToken, foreignNewer, "Newer foreign writer was overwritten");
  await run(["logout", "sting-local-proof", "--account", String(object(accounts[0]).credential_id), "--json"]);
  await run(["resolve", "sting-local-proof", "--all", "--json"], {}, 3);
  const isolated = join(directory, "other.db"); assert.equal(array(await run(["accounts", "--json", "--store", isolated])).length, 0);
  const errorConfig = join(directory, "public-error-config.json");
  const errorStore = join(directory, "public-error.db");
  await writeFile(errorConfig, JSON.stringify({ extensions: [join(import.meta.dir, "fixtures/ipc-provider.mjs")] }));
  const publicErrorEnv = { STING_AUTH_CONFIG: errorConfig, STING_AUTH_STORE: errorStore, STING_IPC_PROOF_REFRESH_ERROR: "1" };
  await run(["login", "sting-local-proof", "--headless"], publicErrorEnv);
  const publicHealth = array(await run(["check", "sting-local-proof", "--json"], publicErrorEnv));
  assert(publicHealth.some(value => object(value).ok === false && text(object(value).reason).includes("[REDACTED]")), "Public CLI health must preserve the failure without its refresh grant");
  gateway = Bun.spawn([helper, "serve", "--listen", "127.0.0.1:0", "--token-env", "GATEWAY_CAPABILITY", "--stdio-lifetime"], { env: { ...env, ...publicErrorEnv, GATEWAY_CAPABILITY: capability }, stdin: "pipe", stdout: "pipe", stderr: "pipe" });
  const healthReadyReader = gateway.stdout.getReader();
  const healthReady = await healthReadyReader.read();
  assert(healthReady.value);
  const healthAddress = text(object(JSON.parse(new TextDecoder().decode(healthReady.value).trim())).url);
  healthReadyReader.releaseLock();
  const healthResponse = await fetch(`${healthAddress}/v1/credentials/check`, { headers: { Authorization: `Bearer ${capability}` } });
  const publicHealthBody = await healthResponse.text();
  assert.equal(healthResponse.status, 200);
  assert(!publicHealthBody.includes("proof-refresh-"), "Gateway health exposed a stored refresh grant");
  assert(array(object(JSON.parse(publicHealthBody)).credentials).some(value => object(value).ok === false && text(object(value).reason).includes("[REDACTED]")), "Gateway health must retain a meaningful redacted failure");
  gateway.stdin.end(); assert.equal(await gateway.exited, 0); gateway = undefined;
  // Keep stdin open: an HTTP-winning default login must release its actual readline.
  const reservation = Bun.serve({ hostname: "127.0.0.1", port: 0, fetch: () => new Response(null, { status: 404 }) });
  const redirect = `http://127.0.0.1:${reservation.port}/callback`;
  reservation.stop(true);
  const httpStore = join(directory, "http-prompt.db");
  const http = Bun.spawn([helper, "login", "stencil", "--json"], {
    // No xdg-open is visible, so this proof never opens the parent's browser.
    env: { ...env, PATH: directory, STING_AUTH_STORE: httpStore, STENCIL_AUTH_URL: base, STENCIL_BASE_URL: base, STENCIL_REDIRECT_URI: redirect },
    stdin: "pipe", stdout: "pipe", stderr: "pipe",
  });
  let diagnostic = "";
  const collectDiagnostic = (async () => {
    const reader = http.stderr.getReader();
    try {
      while (true) {
        const chunk = await reader.read();
        if (chunk.done) break;
        diagnostic += new TextDecoder().decode(chunk.value);
      }
    } finally { reader.releaseLock(); }
  })();
  const httpOutput = new Response(http.stdout).text();
  let httpTimedOut = false;
  const httpWatchdog = setTimeout(() => { httpTimedOut = true; http.kill("SIGKILL"); }, 8_000);
  try {
    while (!diagnostic.includes("Paste authorization code or redirect URL:") && http.exitCode === null) await Bun.sleep(10);
    assert(diagnostic.includes("Paste authorization code or redirect URL:"), diagnostic);
    const launch = diagnostic.match(/http:\/\/127\.0\.0\.1:\d+\/launch/);
    assert(launch, diagnostic);
    const callback = await fetch(launch[0], { signal: AbortSignal.timeout(2_000) });
    assert.equal(callback.status, 200);
    const [stdout, status] = await Promise.all([httpOutput, http.exited, collectDiagnostic]);
    assert(!httpTimedOut, "HTTP callback won, but the default manual prompt retained open stdin");
    assert.equal(status, 0, diagnostic);
    assert.equal(object(JSON.parse(stdout)).provider, "stencil");
    assert.equal(stencilExchanges, 1);
    const httpAccounts = array(await run(["accounts", "stencil", "--json"], { STING_AUTH_STORE: httpStore }));
    assert.equal(object(httpAccounts[0]).account_id, "isolated-http-account");
  } finally {
    clearTimeout(httpWatchdog);
    if (http.exitCode === null) http.kill("SIGKILL");
    http.stdin.end();
    await Promise.all([http.exited, httpOutput, collectDiagnostic]);
  }
  // Protocol fault injection is deliberately not evidence of a real Chromium login.
  const browserFixture = join(import.meta.dir, "fixtures/browser-lifetime.mjs");
  const browserConfig = join(directory, "browser-config.json");
  const browserExecutable = join(directory, "browser-fault");
  await writeFile(browserConfig, JSON.stringify({ extensions: [browserFixture] }));
  const browserCommand = [process.execPath, browserFixture].map(value => `'${value.replaceAll("'", "'\\''")}'`).join(" ");
  await writeFile(browserExecutable, `#!/bin/sh\nexec ${browserCommand} "$@"\n`, { mode: 0o700 });
  const browserModes = ["abort-opening", "close-opening", "abort-request", "close-request", "error-request"];
  for (const mode of [...browserModes, "cookie-domain"]) {
    const receiptPath = join(directory, `${mode}.json`);
    const browserEnv = { STING_AUTH_CONFIG: browserConfig, STING_AUTH_STORE: join(directory, `${mode}.db`), STING_AUTH_CHROMIUM: browserExecutable, STING_BROWSER_LIFETIME_MODE: mode, STING_BROWSER_LIFETIME_RECEIPT: receiptPath };
    const child = Bun.spawn([helper, "login", "sting-browser-lifetime-proof", "--headless", "--json"], { env: { ...env, ...browserEnv }, stdin: "ignore", stdout: "pipe", stderr: "pipe" });
    let timedOut = false;
    const watchdog = setTimeout(() => { timedOut = true; child.kill("SIGKILL"); }, 8_000);
    let receipt: ObjectJson | undefined;
    try {
      const [stdout, stderr, status] = await Promise.all([new Response(child.stdout).text(), new Response(child.stderr).text(), child.exited]);
      receipt = object(JSON.parse(await readFile(receiptPath, "utf8")));
      assert.equal(receipt.phase, mode.endsWith("opening") ? "opening" : "request");
      assert(!timedOut, `${mode} retained the helper during CDP setup/request or Chromium termination`);
      if (mode === "cookie-domain") {
        assert.equal(status, 0, stderr);
        assert.equal(object(JSON.parse(stdout)).accountId, "owned-cookie-domain");
      } else {
        assert.equal(status, 1, `${mode}: ${stderr}`);
        assert.equal(stdout, "", `${mode} unexpectedly authorized an account`);
      }
      assert.throws(() => process.kill(Number(receipt!.pid), 0), { code: "ESRCH" }, `${mode} left its private browser child alive`);
      await assert.rejects(stat(text(receipt.profile)), { code: "ENOENT" }, `${mode} retained its private profile`);
      const accounts = array(await run(["accounts", "sting-browser-lifetime-proof", "--json"], browserEnv));
      if (mode === "cookie-domain") assert.equal(object(accounts[0]).account_id, "owned-cookie-domain");
      else assert.equal(accounts.length, 0);
    } finally {
      clearTimeout(watchdog);
      if (child.exitCode === null) child.kill("SIGKILL");
      await child.exited;
      // A failed regression must not itself leak the intentionally stubborn fault child.
      if (!receipt) {
        try { receipt = object(JSON.parse(await readFile(receiptPath, "utf8"))); }
        catch (error) { if (!(error instanceof Error && "code" in error && error.code === "ENOENT")) throw error; }
      }
      if (receipt) {
        try {
          const profileArgument = `--user-data-dir=${text(receipt.profile)}`;
          let owned = false;
          if (process.platform === "darwin") {
            const ps = Bun.spawnSync(["/bin/ps", "-p", String(Number(receipt.pid)), "-o", "command="], { env: { PATH: "/usr/bin:/bin", LC_ALL: "C" } });
            // The profile is a fresh private path. Do not kill an unrelated
            // process if its PID has been reused since the fixture exited.
            owned = ps.exitCode === 0 && ps.stdout.toString().includes(profileArgument);
          } else {
            const command = await readFile(`/proc/${Number(receipt.pid)}/cmdline`, "utf8");
            owned = command.split("\0").includes(profileArgument);
          }
          if (owned) process.kill(Number(receipt.pid), "SIGKILL");
        } catch (error) { if (!(error instanceof Error && "code" in error && (error.code === "ENOENT" || error.code === "ESRCH"))) throw error; }
        await rm(text(receipt.profile), { recursive: true, force: true });
      }
    }
  }
  // A stalled transport is not an authentication result. Cancellation must
  // release both the CLI process and its owned socket in either handshake state.
  const bridgePhases = ["opening", "open"];
  for (const phase of bridgePhases) {
    const received = Promise.withResolvers<void>();
    const closed = Promise.withResolvers<void>();
    let connection: { terminate(): void } | undefined;
    const bridge = Bun.serve({ hostname: "127.0.0.1", port: 0,
      fetch(request, server) {
        assert.equal(request.headers.get("authorization"), `Bearer ${capability}`);
        if (phase === "opening") { received.resolve(); return new Promise<Response>(() => {}); }
        if (server.upgrade(request)) return;
        return new Response("Upgrade required", { status: 426 });
      },
      websocket: {
        message(socket, bytes) {
          if (object(JSON.parse(String(bytes))).type === "start") {
            connection = socket;
            received.resolve();
          }
        },
        close() { closed.resolve(); },
      },
    });
    const child = Bun.spawn([helper, "providers", "--json"], {
      env: { ...env, STING_AUTH_BRIDGE_URL: `ws://127.0.0.1:${bridge.port}/auth/terminal`, STING_AUTH_BRIDGE_TOKEN: capability },
      stdin: "pipe", stdout: "pipe", stderr: "pipe",
    });
    const output = new Response(child.stdout).text();
    const diagnostic = new Response(child.stderr).text();
    const deadline = Promise.withResolvers<never>();
    const watchdog = setTimeout(() => { child.kill("SIGKILL"); deadline.reject(new Error(`${phase} bridge cancellation retained owned work`)); }, 8_000);
    try {
      await Promise.race([received.promise, deadline.promise]);
      child.kill("SIGTERM");
      assert.equal(await Promise.race([child.exited, deadline.promise]), 143);
      if (phase === "open") await Promise.race([closed.promise, deadline.promise]);
    } finally {
      clearTimeout(watchdog);
      if (child.exitCode === null) child.kill("SIGKILL");
      await Promise.all([child.exited, output, diagnostic]);
      connection?.terminate();
      bridge.stop(true);
    }
  }
  console.log(JSON.stringify({ ok: true, provider_entries: providers.length, independent_refresh_processes: 12, refreshes, fake_model_calls: modelCalls, foreign_refreshes: foreignRefreshes, usage_ttl: true, gateway_stream: true, origin_protection: true, source_cas: true, public_health_refresh_secret_redaction: true, non_headless_http_prompt_cleanup: true, browser_lifetime_faults: browserModes, remote_bridge_signal_phases: bridgePhases }));
} finally {
  gateway?.kill(); provider.stop(true); await rm(directory, { recursive: true, force: true });
}
