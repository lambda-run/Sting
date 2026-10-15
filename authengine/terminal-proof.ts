import assert from "node:assert/strict";
import { mkdtemp, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import type { Subprocess } from "bun";
import { array, object, text } from "./json";
import type { ObjectJson } from "./json";

const helper = resolve(process.argv[2] || join(import.meta.dir, "../bin/sting-auth"));
const directory = await mkdtemp(join(tmpdir(), "sting-auth-terminal-proof-"));
const config = join(directory, "config.json");
const token = "isolated-terminal-proof-gateway-capability";
const claims = Buffer.from(JSON.stringify({ exp: Math.floor(Date.now() / 1000) + 3600, "https://api.openai.com/auth": { chatgpt_account_id: "isolated-account" } })).toString("base64url");
const jwt = `eyJhbGciOiJub25lIn0.${claims}.unsigned-proof`;
let mode: "items" | "terminal" | "failure" = "items";
let replayed = false;
let codexCalls = 0;
let limitedCalls = 0;
let successfulCalls = 0;
let gateway: Subprocess<"pipe", "pipe", "pipe"> | undefined;
const nativeItems: ObjectJson[] = [
  { type: "reasoning", id: "reason-proof", summary: [{ type: "summary_text", text: "terminal reasoning" }], encrypted_content: "opaque-native-reasoning" },
  { type: "message", id: "message-proof", role: "assistant", status: "completed", content: [{ type: "output_text", text: "terminal complete text", annotations: [] }] },
  { type: "function_call", id: "function-proof", call_id: "call-proof", name: "probe", arguments: '{"ok":true}', status: "completed" },
];
const provider = Bun.serve({ hostname: "127.0.0.1", port: 0, async fetch(req) {
  const path = new URL(req.url).pathname;
  if (path === "/usage") return Response.json({ provider: "anthropic", fetchedAt: Date.now(), limits: [] });
  if (path === "/codex/responses") {
    if (req.method !== "POST") return new Response("This isolated fixture serves HTTP SSE only", { status: 426, headers: { Upgrade: "websocket" } });
    codexCalls++;
    if (mode === "failure") return Response.json({ error: { type: "server_error", message: "isolated transient provider failure" } }, { status: 500 });
    const body = object(await req.json());
    assert.equal(req.headers.get("Authorization"), `Bearer ${jwt}`);
    if (mode === "terminal") {
      const input = array(body.input).map(value => object(value));
      const reasoningIndex = input.findIndex(item => item.type === "reasoning" && item.encrypted_content === "opaque-native-reasoning");
      const messageIndex = input.findIndex(item => item.type === "message" && item.role === "assistant" && Array.isArray(item.content) && item.content.some(value => object(value).text === "terminal complete text"));
      const callIndex = input.findIndex(item => item.type === "function_call" && item.name === "probe" && item.call_id === "call-proof");
      const outputIndex = input.findIndex(item => item.type === "function_call_output" && item.call_id === "call-proof");
      assert(reasoningIndex >= 0, "Exact encrypted reasoning payload was not replayed");
      assert(messageIndex > reasoningIndex, "Assistant output content/order was not replayed");
      assert(callIndex > messageIndex, "Tool call identity/order was not replayed");
      assert(outputIndex > callIndex, "Tool result lost its call_id linkage");
      assert.deepEqual(JSON.parse(text(input[callIndex].arguments)), { ok: true });
      assert.equal(input[outputIndex].output, "ok");
      // The real Codex store=false transformer removes per-turn item.id, not call_id.
      replayed = true;
    }
    const frame = (value: ObjectJson) => `data: ${JSON.stringify(value)}\n\n`;
    let stream = frame({ type: "response.created", response: { id: `resp-proof-${codexCalls}`, status: "in_progress" } });
    if (mode === "items") for (const index of [2, 1, 0]) stream += frame({ type: "response.output_item.done", output_index: index, item: nativeItems[index] });
    stream += frame({ type: "response.completed", response: { id: `resp-proof-${codexCalls}`, status: "completed", output: mode === "terminal" ? nativeItems : [], usage: { input_tokens: 9, output_tokens: 3, input_tokens_details: { cached_tokens: 4 } } } });
    return new Response(stream, { headers: { "Content-Type": "text/event-stream" } });
  }
  if (path === "/anthropic/v1/messages") {
    if (req.headers.get("x-api-key") === "limited-proof-key") {
      limitedCalls++;
      return Response.json({ type: "error", error: { type: "rate_limit_error", message: "isolated quota exhausted" } }, { status: 429, headers: { "retry-after": "120" } });
    }
    assert.equal(req.headers.get("x-api-key"), "usable-proof-key");
    successfulCalls++;
    const frame = (value: ObjectJson) => `event: ${text(value.type)}\ndata: ${JSON.stringify(value)}\n\n`;
    const stream = frame({ type: "message_start", message: { id: `msg-quota-${successfulCalls}`, type: "message", role: "assistant", content: [], usage: { input_tokens: 3, output_tokens: 0 } } })
      + frame({ type: "content_block_start", index: 0, content_block: { type: "text", text: "" } })
      + frame({ type: "content_block_delta", index: 0, delta: { type: "text_delta", text: "quota sibling success" } })
      + frame({ type: "content_block_stop", index: 0 })
      + frame({ type: "message_delta", delta: { stop_reason: "end_turn" }, usage: { output_tokens: 2 } })
      + frame({ type: "message_stop" });
    return new Response(stream, { headers: { "Content-Type": "text/event-stream" } });
  }
  return new Response(`Unknown isolated route: ${req.method} ${path}`, { status: 404 });
} });
const base = `http://127.0.0.1:${provider.port}`;
const env: Record<string, string> = { PATH: process.env.PATH ?? "/usr/bin:/bin", HOME: directory, XDG_CONFIG_HOME: directory, XDG_DATA_HOME: directory, STING_AUTH_STORE: join(directory, "auth.db"), STING_AUTH_CONFIG: config, STING_PROOF_PROVIDER: base, CAPABILITY: token };
async function start() {
  gateway = Bun.spawn([helper, "serve", "--listen", "127.0.0.1:0", "--token-env", "CAPABILITY", "--stdio-lifetime"], { env, stdin: "pipe", stdout: "pipe", stderr: "pipe" });
  const reader = gateway.stdout.getReader(); const ready = await reader.read(); assert(ready.value); reader.releaseLock();
  return text(object(JSON.parse(new TextDecoder().decode(ready.value))).url);
}
async function call(url: string, model: string, messages: ObjectJson[], session: string) {
  const response = await fetch(`${url}/v1/sting/stream`, { method: "POST", headers: { Authorization: `Bearer ${token}`, "Content-Type": "application/json", "x-session-id": session }, body: JSON.stringify({ model, system: "Isolated terminal proof", messages, tools: [{ name: "probe", description: "Local test", schema: { type: "object", properties: { ok: { type: "boolean" } } } }], max_tokens: 256, thinking: true }) });
  const transcript = await response.text(); assert.equal(response.status, 200, transcript);
  const events = transcript.trim().split("\n").map(line => object(JSON.parse(line)));
  const done = events.find(event => event.type === "done"); assert(done, transcript);
  return { message: object(done.message), events, account: response.headers.get("X-Sting-Account") };
}
async function stop() {
  if (!gateway) return;
  gateway.stdin.end(); assert.equal(await gateway.exited, 0); gateway = undefined;
}
try {
  await writeFile(config, JSON.stringify({ runtimeKeys: { "openai-codex": jwt }, models: [{ provider: "openai-codex", id: "gpt-5.5", api: "openai-codex-responses", baseUrl: `${base}/codex`, maxTokens: 4096, reasoning: true }] }));
  const firstUrl = await start();
  const first = await call(firstUrl, "openai-codex/gpt-5.5", [{ role: "user", parts: [{ type: "text", text: "terminal proof" }] }], "terminal-session");
  const parts = array(first.message.parts).map(value => object(value));
  assert(parts.some(part => part.type === "text" && part.text === "terminal complete text"));
  assert(parts.some(part => part.type === "thinking" && part.text === "terminal reasoning"));
  assert.equal(first.events.filter(event => event.type === "tool").length, 1);
  assert(first.events.some(event => event.type === "delta" && event.text === "terminal complete text"));
  const tool = parts.find(part => part.type === "tool_call"); assert(tool);
  mode = "terminal";
  const second = await call(firstUrl, "openai-codex/gpt-5.5", [{ role: "user", parts: [{ type: "text", text: "terminal proof" }] }, first.message, { role: "user", parts: [{ type: "tool_result", call_id: tool.call_id ?? "", name: "probe", text: "ok", status: "ok" }] }], "terminal-session");
  assert(array(second.message.parts).some(value => object(value).text === "terminal complete text"));
  assert(replayed);
  mode = "failure";
  const beforeFailure = codexCalls;
  const failed = await fetch(`${firstUrl}/v1/sting/stream`, {
    method: "POST", headers: { Authorization: `Bearer ${token}`, "Content-Type": "application/json", "x-session-id": "failure-owner-proof" },
    body: JSON.stringify({ model: "openai-codex/gpt-5.5", system: "Isolated failure proof", messages: [{ role: "user", parts: [{ type: "text", text: "local failure" }] }], max_tokens: 128 }),
  });
  const failedEvents = (await failed.text()).trim().split("\n").map(line => object(JSON.parse(line)));
  const failure = failedEvents.find(event => event.type === "error");
  assert(failure, "Provider failure did not reach its retry owner");
  assert.equal(failure.status, 500, "Original provider failure status was lost");
  assert.equal(failure.retryable, true, "Uncommitted provider failure lost retry eligibility");
  assert.equal(codexCalls - beforeFailure, 1, "SDK repeated the HTTP500 request behind the native retry owner");
  const attempts = object(failure.upstream_attempts);
  assert.equal(attempts.generation, 1, "Terminal dispatch ledger lost or duplicated the actual HTTP submission");
  assert(typeof attempts.transport === "number" && typeof attempts.control === "number" && typeof attempts.failed === "number");
  assert(Number(attempts.failed) >= 1, "Actual HTTP500 failure was absent from the attempt ledger");
  await stop();
  const source = join(directory, "quota-source.json");
  await writeFile(source, JSON.stringify({ anthropic: [{ kind: "api_key", access: "limited-proof-key" }, { kind: "api_key", access: "usable-proof-key" }] }));
  await writeFile(config, JSON.stringify({ extensions: [join(import.meta.dir, "fixtures/quota-provider.mjs")], imports: [{ source: "sting", file: source }], models: [{ provider: "anthropic", id: "quota-proof", api: "anthropic-messages", baseUrl: `${base}/anthropic`, maxTokens: 4096, reasoning: true }] }));
  const quotaUrl = await start();
  // The real pool hashes explicit sessions, rather than always choosing row zero.
  // Choose a deterministic session whose actual pinned hash prefers the limited row.
  let quotaSession = "";
  for (let index = 0; index < 256; index++) {
    const candidate = `quota-proof-${index}`;
    if (Bun.hash.xxHash32(candidate) % 2 === 0) { quotaSession = candidate; break; }
  }
  assert(quotaSession, "Could not select a deterministic first-account fixture session");
  for (let index = 0; index < 3; index++) {
    const result = await call(quotaUrl, "anthropic/quota-proof", [{ role: "user", parts: [{ type: "text", text: "quota proof" }] }], quotaSession);
    assert(array(result.message.parts).some(value => object(value).text === "quota sibling success"));
    assert.equal(result.account, "api_key:anthropic#2", "Selected response header retained the limited initial account");
  }
  assert.equal(limitedCalls, 1, "The limited credential was retried or its durable block was lost");
  assert.equal(successfulCalls, 3);
  await stop();
  console.log(JSON.stringify({ ok: true, terminal_only_items: true, terminal_response_only: true, native_payload_replay: replayed, codex_calls: codexCalls, limited_calls: limitedCalls, sibling_calls: successfulCalls, selected_account_headers: true }));
} finally { gateway?.kill(); provider.stop(true); await rm(directory, { recursive: true, force: true }); }
