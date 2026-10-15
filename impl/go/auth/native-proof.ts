// Integration-only local provider endpoint. Every credential lifecycle and
// transport operation runs through the real packaged engine; no paid calls.
import assert from "node:assert/strict";
import type { Subprocess } from "bun";
import { mkdtemp, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";

const binaries = process.argv.slice(2).map(path => resolve(path));
assert(binaries.length > 0, "usage: bun auth/native-proof.ts /absolute/go/bin/sting /absolute/c/bin/sting");
const directory = await mkdtemp(join(tmpdir(), "sting-native-auth-proof-"));
const extension = resolve(import.meta.dir, "../../../authengine/fixtures/local-provider.mjs");
let generation = 0;
let refreshes = 0;
let modelCalls = 0;
const active = new Set<Subprocess>();
const endpoint = Bun.serve({ hostname: "127.0.0.1", port: 0, async fetch(request) {
  const path = new URL(request.url).pathname;
  if (path === "/login") return Response.json({ access: "native-proof-access-0", refresh: "native-proof-refresh-0", expires: 1, accountId: "native-account", email: "native@example.invalid" });
  if (path === "/token") {
    const input = await request.json() as { refresh_token?: string };
    assert.equal(input.refresh_token, `native-proof-refresh-${generation}`);
    refreshes++; generation++;
    await Bun.sleep(100);
    return Response.json({ access: `native-proof-access-${generation}`, refresh: `native-proof-refresh-${generation}`, expires: Date.now()+3_600_000, accountId: "native-account", email: "native@example.invalid" });
  }
  if (path === "/usage") {
    assert.equal(request.headers.get("Authorization"), `Bearer native-proof-access-${generation}`);
    return Response.json({ provider: "sting-local-proof", fetchedAt: Date.now(), limits: [] });
  }
  if (path === "/v1/chat/completions") {
    modelCalls++;
    assert.equal(request.headers.get("Authorization"), `Bearer native-proof-access-${generation}`);
    const input = await request.json() as { model?: string };
    assert.equal(input.model, "native-model");
    const sseChunk = (delta: unknown, reason: string | null, usage?: unknown) => `data: ${JSON.stringify({ id: "native-proof", object: "chat.completion.chunk", created: 1, model: "native-model", choices: [{ index: 0, delta, finish_reason: reason }], ...(usage ? { usage } : {}) })}\n\n`;
    return new Response(sseChunk({ role: "assistant", content: "native real-engine round trip" }, null)+sseChunk({}, "stop", { prompt_tokens: 3, completion_tokens: 4, total_tokens: 7 })+"data: [DONE]\n\n", { headers: { "Content-Type": "text/event-stream" } });
  }
  return new Response("No integration fixture route", { status: 404 });
} });
const base = `http://127.0.0.1:${endpoint.port}`;
const deadline = setTimeout(() => {
  for (const child of active) child.kill("SIGKILL");
  console.error("Native authentication proof exceeded 180 seconds");
  process.exit(124);
}, 180_000);
try {
  for (const [index, binary] of binaries.entries()) {
    generation = 0; refreshes = 0; modelCalls = 0;
    const home = join(directory, `native-${index}`);
    const config = join(directory, `config-${index}.json`);
    await writeFile(config, JSON.stringify({ extensions: [extension], models: [{ provider: "sting-local-proof", id: "native-model", api: "openai-completions", baseUrl: `${base}/v1`, maxTokens: 128, contextWindow: 128000 }] }), { mode: 0o600 });
    const env = { PATH: "/usr/bin:/bin", HOME: home, XDG_CONFIG_HOME: join(home, ".config"), STING_AUTH_STORE: join(directory, `native-${index}.sqlite`), STING_AUTH_CONFIG: config, STING_PROOF_PROVIDER: base };
    const run = async (args: string[]) => {
      const child = Bun.spawn([binary, ...args], { env, stdin: "ignore", stdout: "pipe", stderr: "pipe" });
      active.add(child);
      const [stdout, stderr, code] = await Promise.all([new Response(child.stdout).text(), new Response(child.stderr).text(), child.exited]);
      active.delete(child);
      assert.equal(code, 0, `${binary} ${args.join(" ")}: ${stderr}`);
      assert(!stdout.includes("native-proof-refresh-"), "Native frontend exported refresh data");
      return stdout;
    };
    const providers = JSON.parse(await run(["providers", "--json"])) as { id: string }[];
    assert(providers.length >= 95 && providers.some(row => row.id === "sting-local-proof"));
    await run(["login", "sting-local-proof", "--headless"]);
    const accounts = JSON.parse(await run(["accounts", "--json"])) as Record<string, unknown>[];
    assert.equal(accounts.filter(row => row.provider === "sting-local-proof").length, 1);
    assert(accounts.every(row => !("token" in row) && !("refresh" in row) && !("refresh_token" in row)));
    const results = await Promise.all([0, 1].map(() => run(["llm", "--model", "sting-local-proof/native-model", "--json", "isolated unpaid native probe"])));
    for (const output of results) {
      const events = output.trim().split("\n").map(line => JSON.parse(line)) as { kind: string; body: { text?: string; model?: string } }[];
      assert.equal(events.filter(event => event.kind === "llm.delta").map(event => event.body.text).join(""), "native real-engine round trip");
      assert(events.some(event => event.kind === "llm.done" && event.body.model === "sting-local-proof/native-model"));
    }
    assert.equal(refreshes, 1, "Native independent-process OAuth refresh was not fenced");
    assert.equal(modelCalls, 2);
    JSON.parse(await run(["usage", "--json"]));
    JSON.parse(await run(["check", "sting-local-proof", "--json"]));
    await run(["logout", "sting-local-proof", "--all"]);
    assert.equal((JSON.parse(await run(["accounts", "--json"])) as Record<string, unknown>[]).filter(row => row.provider === "sting-local-proof").length, 0);
    console.log(JSON.stringify({ binary, helper: join(dirname(binary), "sting-auth"), providers: providers.length, native_refreshes: refreshes, native_model_calls: modelCalls, lifecycle: "passed" }));
  }
} finally {
  clearTimeout(deadline);
  for (const child of active) child.kill("SIGKILL");
  endpoint.stop(true);
  await rm(directory, { recursive: true, force: true });
}
