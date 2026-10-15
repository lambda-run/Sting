#!/usr/bin/env bun
import assert from "node:assert/strict";
import { Database } from "bun:sqlite";
import { mkdtemp, rm, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import type { Subprocess } from "bun";
import { object, text } from "./json";

// Run against the real built helper, never against a resolver mock:
// bun worktrees/go/authengine/ipc-proof.ts worktrees/go/bin/sting-auth
// All credentials, extensions, imports and token endpoints are isolated and unpaid.
const helper = resolve(process.argv[2] || join(import.meta.dir, "../bin/sting-auth"));
const directory = await mkdtemp(join(tmpdir(), "sting-auth-ipc-proof-"));
const store = join(directory, "auth.db");
const source = join(directory, "import.json");
const config = join(directory, "config.json");
const children: Subprocess<"pipe", "pipe", "pipe">[] = [];
const MAX_FRAME = 1024 * 1024;
const MAX_OUTPUT = 16 * MAX_FRAME;
type Frame = { id: number | null; result?: unknown; error?: { code: string; message: string } };
type Pending = PromiseWithResolvers<Frame>;
let generation = 0;
let refreshes = 0;
let active = 0;
let peak = 0;
let aborted = 0;
let expiredLogin = true;
let hold: { started: PromiseWithResolvers<void>; released: PromiseWithResolvers<void>; aborted: PromiseWithResolvers<void> } | undefined;
let providerFailure: unknown;
const provider = Bun.serve({ hostname: "127.0.0.1", port: 0, async fetch(request) {
  try {
    const path = new URL(request.url).pathname;
    if (path === "/login") return Response.json({ access: `proof-access-${generation}`, refresh: `proof-refresh-${generation}`, expires: expiredLogin ? 1 : Date.now() + 3_600_000, accountId: "proof-account", email: "proof@example.invalid" });
    if (path === "/usage") return Response.json({ provider: "sting-local-proof", fetchedAt: Date.now(), limits: [] });
    assert.equal(path, "/token", "The proof helper attempted an unexpected local route");
    const input = object(await request.json());
    assert.equal(input.refresh_token, `proof-refresh-${generation}`);
    refreshes++; active++; peak = Math.max(peak, active);
    const gate = hold;
    const disconnected = Promise.withResolvers<void>();
    const onAbort = () => { aborted++; disconnected.resolve(); gate?.aborted.resolve(); };
    request.signal.addEventListener("abort", onAbort, { once: true });
    try {
      if (request.signal.aborted) onAbort();
      gate?.started.resolve();
      if (gate) await Promise.race([gate.released.promise, disconnected.promise]);
      if (request.signal.aborted) return new Response("Isolated request cancelled", { status: 499 });
      generation++;
      return Response.json({ access: `proof-access-${generation}`, refresh: `proof-refresh-${generation}`, expires: Date.now() + 3_600_000, accountId: "proof-account", email: "proof@example.invalid" });
    } finally { request.signal.removeEventListener("abort", onAbort); active--; }
  } catch (error) { providerFailure = error; return new Response("Isolated provider assertion failed", { status: 500 }); }
} });
const env: Record<string, string> = {
  PATH: process.env.PATH ?? "/usr/bin:/bin", HOME: directory, XDG_CONFIG_HOME: directory, XDG_DATA_HOME: directory,
  CLAUDE_CONFIG_DIR: join(directory, "claude"), CODEX_HOME: join(directory, "codex"),
  STING_AUTH_STORE: store, STING_AUTH_CONFIG: config, STING_PROOF_PROVIDER: `http://127.0.0.1:${provider.port}`,
};

function safeOutput(value: string) {
  assert(!value.includes("proof-refresh-") && !value.includes("ipc-import-refresh-"), "Refresh secret appeared in helper output");
  assert(!/"(?:refresh|refresh_token|refreshToken)"\s*:/.test(value), "Refresh field appeared in helper output");
}
async function capture(stream: ReadableStream<Uint8Array>): Promise<string> {
  const reader = stream.getReader();
  const chunks: Uint8Array[] = [];
  let bytes = 0;
  try {
    while (true) {
      const item = await reader.read(); if (item.done) break;
      bytes += item.value.byteLength; assert(bytes <= MAX_OUTPUT, "Helper output exceeded the proof bound");
      chunks.push(item.value);
    }
  } finally { reader.releaseLock(); }
  const value = Buffer.concat(chunks).toString("utf8"); safeOutput(value); return value;
}
async function cli(args: string[], expected = 0) {
  const child = Bun.spawn([helper, ...args], { env, stdin: "pipe", stdout: "pipe", stderr: "pipe" });
  children.push(child); child.stdin.end();
  const [stdout, stderr, status] = await Promise.all([capture(child.stdout), capture(child.stderr), child.exited]);
  assert.equal(status, expected, `${args.join(" ")}: ${stderr}`);
  return stdout;
}
function success(frame: Frame): unknown {
  assert.equal(frame.error, undefined, frame.error?.message);
  assert(Object.hasOwn(frame, "result"), "Missing resolver result envelope");
  return frame.result;
}
function resolvedToken(frame: Frame): string {
  return text(object(success(frame)).token);
}
function assertNoLeases() {
  const db = new Database(store, { readonly: true });
  try { assert.equal(db.query<{ count: number }, []>("SELECT COUNT(*) AS count FROM auth_credential_refresh_leases").get()?.count, 0, "Cancelled resolver retained a refresh lease"); }
  finally { db.close(); }
}
function start(extra: Record<string, string> = {}) {
  const child = Bun.spawn([helper, "resolve-server", "--stdio"], { env: { ...env, ...extra }, stdin: "pipe", stdout: "pipe", stderr: "pipe" });
  children.push(child);
  const waiting = new Map<number | null, Pending[]>();
  const order: (number | null)[] = [];
  let failed: unknown;
  let output = "";
  let writing = Promise.resolve();
  const stderr = capture(child.stderr);
  const reading = (async () => {
    const reader = child.stdout.getReader();
    const decoder = new TextDecoder("utf-8", { fatal: true });
    let buffered = "";
    let total = 0;
    try {
      while (true) {
        const item = await reader.read(); if (item.done) break;
        total += item.value.byteLength; assert(total <= MAX_OUTPUT, "IPC output exceeded the proof bound");
        buffered += decoder.decode(item.value, { stream: true });
        while (true) {
          const newline = buffered.indexOf("\n"); if (newline < 0) break;
          const line = buffered.slice(0, newline + 1); buffered = buffered.slice(newline + 1);
          assert(Buffer.byteLength(line) <= MAX_FRAME, "Resolver emitted an oversized frame"); safeOutput(line);
          const input = object(JSON.parse(line));
          assert(Object.hasOwn(input, "id") && !("ready" in input), "Unexpected startup/readiness frame on the native protocol");
          const id = input.id;
          assert(id === null || (typeof id === "number" && Number.isInteger(id) && id >= 0 && id <= 0xffffffff));
          assert(Object.hasOwn(input, "result") !== Object.hasOwn(input, "error"), "Invalid reply envelope");
          const frame: Frame = { id };
          if (Object.hasOwn(input, "error")) {
            const error = object(input.error);
            const code = text(error.code);
            assert(["invalid_request", "resolve_failed", "cancelled", "no_credential"].includes(code));
            frame.error = { code, message: text(error.message) };
          } else frame.result = input.result;
          const pending = waiting.get(frame.id); assert(pending?.length, `Unexpected response ID ${frame.id}`);
          pending.shift()!.resolve(frame); if (!pending.length) waiting.delete(frame.id);
          order.push(frame.id); output += line;
        }
        assert(Buffer.byteLength(buffered) < MAX_FRAME, "Unterminated resolver output exceeded the frame bound");
      }
      assert.equal(buffered + decoder.decode(), "", "Resolver emitted an incomplete NDJSON frame");
      assert.equal(waiting.size, 0, `Resolver exited without completing accepted requests: ids=${JSON.stringify([...waiting.keys()])}, exit=${child.exitCode}, signal=${child.signalCode}`);
    } finally { reader.releaseLock(); }
  })().catch(error => {
    failed = error;
    for (const pending of waiting.values()) for (const reply of pending) reply.reject(error);
    waiting.clear();
  });
  async function send(value: unknown) {
    writing = writing.then(async () => { child.stdin.write(`${JSON.stringify(value)}\n`); await child.stdin.flush(); });
    await writing;
  }
  function raw(line: string, id: number | null): Promise<Frame> {
    const pending = Promise.withResolvers<Frame>();
    if (failed) { pending.reject(failed); return pending.promise; }
    const rows = waiting.get(id) ?? []; rows.push(pending); waiting.set(id, rows);
    writing = writing.then(async () => { child.stdin.write(line); await child.stdin.flush(); });
    void writing.catch(error => pending.reject(error));
    return pending.promise;
  }
  async function request(value: { id: number; [key: string]: unknown }, responseId: number | null = value.id) {
    return raw(`${JSON.stringify(value)}\n`, responseId);
  }
  async function finish(closeInput = true, expectedStatus = 0) {
    await writing;
    if (closeInput) { await child.stdin.flush(); await child.stdin.end(); }
    const [status, errors] = await Promise.all([child.exited, stderr, reading]);
    if (failed) throw failed;
    assert.equal(status, expectedStatus, errors); safeOutput(output);
    if (providerFailure) throw providerFailure;
  }
  return { child, request, raw, send, finish, order };
}

const deadline = Promise.withResolvers<never>();
const timer = setTimeout(() => deadline.reject(new Error("Isolated resolver IPC proof exceeded 90 seconds")), 90_000);
try {
  await Promise.race([deadline.promise, (async () => {
    await writeFile(config, JSON.stringify({ extensions: [join(import.meta.dir, "fixtures/ipc-provider.mjs")], imports: [{ source: "sting", file: source, optional: true }] }));
    await cli(["login", "sting-local-proof", "--headless"]);
    const first = start();
    // The first actual response, not a readiness side channel, proves initialized storage.
    assert.equal(success(await first.request({ id: 0, provider: "sting-ipc-no-such-provider" })), null);
    const race = await Promise.all(Array.from({ length: 12 }, (_, index) => first.request({ id: index + 1, provider: "sting-local-proof", session: "ipc-race" })));
    assert.equal(refreshes, 1, "Concurrent resolver IDs did not share the actual stored refresh");
    for (const frame of race) assert.equal(resolvedToken(frame), "proof-access-1");
    const force = await Promise.all(Array.from({ length: 6 }, (_, index) => first.request({ id: 20 + index, provider: "sting-local-proof", force_refresh: true })));
    assert.equal(refreshes, 7, "Forced jobs were coalesced instead of serialized");
    force.forEach((frame, index) => assert.equal(resolvedToken(frame), `proof-access-${index + 2}`));
    assert.deepEqual(first.order.slice(0, 19), [0, ...Array.from({ length: 12 }, (_, i) => i + 1), ...Array.from({ length: 6 }, (_, i) => i + 20)]);
    assert.equal(peak, 1, "Serialized resolver performed overlapping local refresh requests");

    for (const version of [1, 2]) {
      await writeFile(source, JSON.stringify({ "sting-local-proof": [{ kind: "oauth", access: `ipc-import-access-${version}`, refresh: `ipc-import-refresh-${version}`, expires: Date.now() + 3_600_000, accountId: "proof-account", email: "proof@example.invalid" }] }));
      assert.equal(resolvedToken(await first.request({ id: 40 + version, provider: "sting-local-proof" })), `ipc-import-access-${version}`, "Reusable helper returned a stale explicit import");
    }
    expiredLogin = false;
    await cli(["login", "sting-local-proof", "--headless"]);
    const errorPeer = start({ STING_IPC_PROOF_REFRESH_ERROR: "1" });
    const redacted = await errorPeer.request({ id: 50, provider: "sting-local-proof", force_refresh: true });
    assert(redacted.error); assert.equal(redacted.error.code, "resolve_failed"); assert(redacted.error.message.includes("[REDACTED]"), "Stored refresh secret was not redacted from the real provider error");
    await errorPeer.finish(); assertNoLeases();

    hold = { started: Promise.withResolvers<void>(), released: Promise.withResolvers<void>(), aborted: Promise.withResolvers<void>() };
    const cancelled = first.request({ id: 100, provider: "sting-local-proof", force_refresh: true });
    await hold.started.promise;
    const queued = Array.from({ length: 64 }, (_, index) => first.request({ id: 101 + index, provider: "sting-local-proof" }));
    const overflow = await first.request({ id: 165, provider: "sting-local-proof" });
    assert(overflow.error); assert.equal(overflow.error.code, "invalid_request"); assert(overflow.error.message.includes("queue"));
    await first.send({ cancel: 164 }); await first.send({ cancel: 100 });
    assert.equal((await cancelled).error?.code, "cancelled");
    await hold.aborted.promise;
    const queuedResults = await Promise.all(queued);
    for (const frame of queuedResults.slice(0, -1)) assert.equal(resolvedToken(frame), `proof-access-${generation}`);
    assert.equal(queuedResults.at(-1)?.error?.code, "cancelled");
    hold.released.resolve(); hold = undefined; assertNoLeases();

    hold = { started: Promise.withResolvers<void>(), released: Promise.withResolvers<void>(), aborted: Promise.withResolvers<void>() };
    const callsBeforeEOF = refreshes;
    const eofActive = first.request({ id: 200, provider: "sting-local-proof", force_refresh: true });
    await hold.started.promise;
    const eofQueued = first.request({ id: 201, provider: "sting-local-proof", force_refresh: true });
    const eofFinished = first.finish();
    assert.equal((await eofActive).error?.code, "cancelled"); assert.equal((await eofQueued).error?.code, "cancelled");
    await eofFinished; await hold.aborted.promise;
    assert.equal(refreshes, callsBeforeEOF + 1, "EOF started queued refresh work");
    hold.released.resolve(); hold = undefined; assertNoLeases();

    const signalPeer = start();
    hold = { started: Promise.withResolvers<void>(), released: Promise.withResolvers<void>(), aborted: Promise.withResolvers<void>() };
    const signalled = signalPeer.request({ id: 300, provider: "sting-local-proof", force_refresh: true });
    await hold.started.promise; process.kill(signalPeer.child.pid, "SIGTERM");
    assert.equal((await signalled).error?.code, "cancelled");
    await signalPeer.finish(false, 143); await hold.aborted.promise;
    hold.released.resolve(); hold = undefined; assertNoLeases();

    const protocol = start();
    assert.equal((await protocol.request({ id: 400, provider: "sting-local-proof", argv: ["serve"] })).error?.code, "invalid_request");
    assert.equal((await protocol.request({ id: 401, provider: "sting-local-proof", env: {} })).error?.code, "invalid_request");
    assert.equal((await protocol.request({ id: 402, provider: "sting-local-proof", all: "true" })).error?.code, "invalid_request");
    for (const field of ["store", "config", "broker", "path"]) {
      assert.equal((await protocol.request({ id: 405, provider: "sting-local-proof", [field]: "/not-an-rpc-capability" })).error?.code, "invalid_request");
    }
    assert.equal((await protocol.request({ id: 0x100000000, provider: "sting-local-proof" }, null)).error?.code, "invalid_request");
    assert.equal((await protocol.raw("{\n", null)).error?.code, "invalid_request");
    const base = { id: 403, provider: "sting-ipc-no-such-provider", session: "" };
    const padding = MAX_FRAME - Buffer.byteLength(JSON.stringify(base)) - 1;
    assert.equal(success(await protocol.request({ ...base, session: "x".repeat(padding) })), null, "Exactly 1 MiB including newline was rejected");
    const oversized = JSON.stringify({ ...base, session: "x".repeat(padding + 1) }) + "\n";
    assert.equal((await protocol.raw(oversized, null)).error?.code, "invalid_request");
    assert.deepEqual(success(await protocol.request({ id: 0xffffffff, provider: "sting-ipc-no-such-provider", all: true })), [], "Oversized-frame discard lost NDJSON synchronization");
    const beforeRecovery = generation;
    assert.equal(resolvedToken(await protocol.request({ id: 404, provider: "sting-local-proof", rejected_token: `proof-access-${generation}` })), `proof-access-${beforeRecovery + 1}`, "Fresh worker failed real rejected-token refresh after cancellation");
    // The reusable private worker remains alive while a separate real CLI mutates
    // the same SQLite store. Its very next request must observe the logout.
    await cli(["logout", "sting-local-proof", "--all", "--json"]);
    assert.equal(success(await protocol.request({ id: 410, provider: "sting-local-proof" })), null, "Reusable worker retained an externally logged-out credential");
    assert.deepEqual(success(await protocol.request({ id: 411, provider: "sting-local-proof", all: true })), []);
    await cli(["login", "sting-local-proof", "--headless"]);
    assert.equal(resolvedToken(await protocol.request({ id: 412, provider: "sting-local-proof" })), `proof-access-${generation}`, "Reusable worker missed an external CLI login");
    await protocol.finish(); assertNoLeases();
    assert.equal(active, 0); assert.equal(aborted, 3); assert.equal(peak, 1);
    if (providerFailure) throw providerFailure;
    console.log(JSON.stringify({ ok: true, native_ndjson_no_startup_frame: true, concurrent_ids: 12, forced_serial_refreshes: 6, queue_bound: 64, fresh_import_versions: 2, external_cli_logout_and_login: true, actual_refresh_cancellations: aborted, eof_shutdown: true, sigterm_shutdown: true, frame_limit_bytes_including_newline: MAX_FRAME, refresh_secret_redaction: true, refreshes }));
  })()]);
} finally {
  clearTimeout(timer); hold?.released.resolve();
  for (const child of children) {
    try { child.kill("SIGKILL"); } catch {}
    // SIGTERM closes the backend side; release the proof's corresponding sink too.
    try { void Promise.resolve(child.stdin.end()).catch(() => {}); } catch {}
  }
  await Promise.allSettled(children.map(child => child.exited));
  provider.stop(true); await rm(directory, { recursive: true, force: true });
}
