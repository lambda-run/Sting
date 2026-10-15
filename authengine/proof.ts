import assert from "node:assert/strict";
import { mkdtemp, readFile, stat, writeFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import { array, object, text } from "./json";
import type { Subprocess } from "bun";

const helper = resolve(process.argv[2] || join(import.meta.dir, "../bin/sting-auth"));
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
let gateway: Subprocess<"pipe", "pipe", "pipe"> | undefined;
const provider = Bun.serve({ hostname: "127.0.0.1", port: 0, async fetch(req) {
  const path = new URL(req.url).pathname;
  if (path === "/login") return Response.json({ access: "proof-access-0", refresh: "proof-refresh-0", expires: 1, accountId: "proof-account", email: "proof@example.invalid", orgId: "proof-org", orgName: "Isolated proof" });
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
  assert(providers.length >= 95);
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
  console.log(JSON.stringify({ ok: true, provider_entries: providers.length, independent_refresh_processes: 12, refreshes, fake_model_calls: modelCalls, foreign_refreshes: foreignRefreshes, usage_ttl: true, gateway_stream: true, origin_protection: true, source_cas: true }));
} finally {
  gateway?.kill(); provider.stop(true); await rm(directory, { recursive: true, force: true });
}
