import assert from "node:assert/strict";
import { mkdtemp, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import type { Subprocess } from "bun";
import { array, object, text } from "./json";
import type { ObjectJson } from "./json";

const helper = resolve(process.argv[2] || join(import.meta.dir, "../bin/sting-auth"));
const directory = await mkdtemp(join(tmpdir(), "sting-auth-gateway-proof-"));
const children: Subprocess<"pipe", "pipe", "pipe">[] = [];
let active = 0;
let peak = 0;
let calls = 0;
let replayed = false;
const provider = Bun.serve({ hostname: "127.0.0.1", port: 0, async fetch(req) {
  assert.equal(new URL(req.url).pathname, "/v1/messages");
  assert.equal(req.headers.get("x-api-key"), "isolated-proof-key");
  const input = object(await req.json());
  const messages = array(input.messages).map(value => object(value));
  const previous = messages.find(message => message.role === "assistant");
  if (previous) {
    const content = array(previous.content).map(value => object(value));
    assert(content.some(part => part.type === "thinking" && part.signature === "opaque-signature-proof"));
    assert(content.some(part => part.type === "redacted_thinking" && part.data === "opaque-redacted-proof"));
    replayed = true;
  }
  active++; peak = Math.max(peak, active); calls++;
  try { await Bun.sleep(120); } finally { active--; }
  const frame = (type: string, fields: ObjectJson) => `event: ${type}\ndata: ${JSON.stringify({ type, ...fields })}\n\n`;
  const stream = frame("message_start", { message: { id: `msg-${calls}`, role: "assistant", type: "message", model: "local-signature", content: [], usage: { input_tokens: 4, output_tokens: 0 } } })
    + frame("content_block_start", { index: 0, content_block: { type: "thinking", thinking: "" } })
    + frame("content_block_delta", { index: 0, delta: { type: "thinking_delta", thinking: "reasoning-proof" } })
    + frame("content_block_delta", { index: 0, delta: { type: "signature_delta", signature: "opaque-signature-proof" } })
    + frame("content_block_stop", { index: 0 })
    + frame("content_block_start", { index: 1, content_block: { type: "redacted_thinking", data: "opaque-redacted-proof" } })
    + frame("content_block_stop", { index: 1 })
    + frame("content_block_start", { index: 2, content_block: { type: "text", text: "" } })
    + frame("content_block_delta", { index: 2, delta: { type: "text_delta", text: "unpaid-signature-proof" } })
    + frame("content_block_stop", { index: 2 })
    + frame("message_delta", { delta: { stop_reason: "end_turn", stop_sequence: null }, usage: { output_tokens: 3 } })
    + frame("message_stop", {});
  return new Response(stream, { headers: { "Content-Type": "text/event-stream" } });
} });
const config = join(directory, "config.json");
const source = join(directory, "source.json");
const token = "isolated-gateway-proof-capability-not-a-user-secret";
const env: Record<string, string> = { PATH: process.env.PATH ?? "/usr/bin:/bin", HOME: directory, XDG_CONFIG_HOME: directory, XDG_DATA_HOME: directory, STING_AUTH_STORE: join(directory, "auth.db"), STING_AUTH_CONFIG: config, GATEWAY_CAPABILITY: token };
async function start() {
  const child = Bun.spawn([helper, "serve", "--listen", "127.0.0.1:0", "--token-env", "GATEWAY_CAPABILITY", "--stdio-lifetime", "--per-account", "1"], { env, stdin: "pipe", stdout: "pipe", stderr: "pipe" });
  children.push(child);
  const reader = child.stdout.getReader();
  const ready = await reader.read(); assert(ready.value, "Gateway did not emit readiness");
  reader.releaseLock();
  return text(object(JSON.parse(new TextDecoder().decode(ready.value))).url);
}
async function call(url: string, messages: ObjectJson[] = [{ role: "user", parts: [{ type: "text", text: "proof" }] }]) {
  const response = await fetch(`${url}/v1/sting/stream`, { method: "POST", headers: { Authorization: `Bearer ${token}`, "Content-Type": "application/json", "x-session-id": crypto.randomUUID() }, body: JSON.stringify({ model: "anthropic/local-signature", system: "Isolated local proof", messages, max_tokens: 256, thinking: true }) });
  const transcript = await response.text(); assert.equal(response.status, 200, transcript);
  const events = transcript.trim().split("\n").map(line => object(JSON.parse(line)));
  const done = events.find(event => event.type === "done"); assert(done, transcript);
  assert.equal(response.headers.get("X-Sting-Provider"), "anthropic");
  assert(response.headers.get("X-Sting-Account"));
  return object(done.message);
}
try {
  await writeFile(source, JSON.stringify({ anthropic: [{ kind: "api_key", access: "isolated-proof-key" }], unrelated: { preserved: true } }));
  await writeFile(config, JSON.stringify({ imports: [{ source: "sting", file: source }], models: [{ provider: "anthropic", id: "local-signature", api: "anthropic-messages", baseUrl: `http://127.0.0.1:${provider.port}/v1`, maxTokens: 4096, reasoning: true }] }));
  const first = await start(); const second = await start();
  for (const path of ["/v1/sting/resolve", "/v1/sting/resolve-server"]) {
    const denied = await fetch(first + path, { method: "POST", headers: { Authorization: `Bearer ${token}`, "Content-Type": "application/json" }, body: JSON.stringify({ provider: "anthropic", all: true }) });
    const body = await denied.text();
    assert.equal(denied.status, 404, "Stream capability exposed a private credential operation");
    assert(!body.includes("isolated-proof-key"), "Provider credential escaped through a gateway route");
  }
  const message = await call(first);
  const parts = array(message.parts).map(value => object(value));
  assert(parts.some(part => part.type === "thinking" && part.signature === "opaque-signature-proof"));
  assert(parts.some(part => part.type === "thinking" && typeof part.signature === "string" && part.signature.startsWith("sting-auth:content-v1:")));
  await call(first, [{ role: "user", parts: [{ type: "text", text: "proof" }] }, message, { role: "user", parts: [{ type: "text", text: "continue" }] }]);
  assert(replayed, "Opaque reasoning signature/redacted payload did not replay through real Anthropic transport");
  await Promise.all(Array.from({ length: 8 }, (_, index) => call(index % 2 ? first : second)));
  assert.equal(peak, 1, "Independent helper gateways exceeded the actual credential's shared --per-account limit");
  for (const child of children) child.stdin.end();
  for (const child of children) assert.equal(await child.exited, 0);
  console.log(JSON.stringify({ ok: true, helper_gateway_processes: 2, model_calls: calls, per_account_peak: peak, opaque_signature_replay: replayed, provider_headers: true }));
} finally { for (const child of children) child.kill(); provider.stop(true); await rm(directory, { recursive: true, force: true }); }
