import { fstatSync } from "node:fs";
import { resolveCredentials } from "./resolution";
import { safeResolutionError } from "./redaction";
import type { ResolveContext, ResolvedCredential, ResolveRequest } from "./resolution";

// Private inherited pipes only. There is deliberately no startup frame or network route.
// NDJSON frames include their newline in the 1 MiB limit; at most 64 jobs wait
// behind one active job. IDs are uint32 and may be reused after their response.
export const RESOLVE_MAX_FRAME_BYTES = 1024 * 1024;
export const RESOLVE_MAX_QUEUED = 64;
const requestFields: Record<string, true> = { id: true, provider: true, all: true, session: true, force_refresh: true, rejected_token: true };
type ErrorCode = "invalid_request" | "resolve_failed" | "cancelled";
interface Job { id: number; request: ResolveRequest; abort: AbortController }
type Reply = { id: number | null; result: ResolvedCredential[] | ResolvedCredential | null }
  | { id: number | null; error: { code: ErrorCode; message: string } };
function validId(value: unknown): value is number { return typeof value === "number" && Number.isInteger(value) && value >= 0 && value <= 0xffffffff; }
function errorReply(id: number | null, code: ErrorCode, message: string): Reply { return { id, error: { code, message } }; }


/**
 * Serve semantic resolve requests on stdin/stdout after main initializes storage.
 * Main supplies reload (explicit imports followed by current-storage polling).
 * Input: {id,provider,all?,session?,force_refresh?,rejected_token?}, or {cancel:id}.
 * Output: {id,result:object|null} (single), {id,result:array} (all), or
 * {id,error:{code,message}}. Unidentifiable protocol errors use id:null.
 * EOF/owner abort cancels accepted work, awaits actual resolver cleanup, and drains
 * responses. This function owns neither AuthStorage.close nor process exit.
 */
export async function runResolveServer({ context, reload }: { context: ResolveContext; reload: () => Promise<void> }): Promise<void> {
  const inputDescriptor = fstatSync(0);
  const outputDescriptor = fstatSync(1);
  const uid = process.getuid?.();
  if ((!inputDescriptor.isFIFO() && !inputDescriptor.isSocket()) || (!outputDescriptor.isFIFO() && !outputDescriptor.isSocket())
    || (uid !== undefined && (inputDescriptor.uid !== uid || outputDescriptor.uid !== uid))) {
    throw new Error("Private resolver requires same-user pipe or socket stdin and stdout");
  }
  const queue: Job[] = [];
  const jobs = new Map<number, Job>();
  const frame = Buffer.allocUnsafe(RESOLVE_MAX_FRAME_BYTES - 1);
  const decoder = new TextDecoder("utf-8", { fatal: true });
  let frameBytes = 0;
  let discarding = false;
  let stopped = false;
  let active: Job | undefined;
  let worker: Promise<void> | undefined;
  let output = Promise.resolve();
  let transportError: Error | undefined;

  function stop() {
    if (stopped) return;
    stopped = true;
    active?.abort.abort();
    for (const job of queue) job.abort.abort();
    // Unblock the independent reader on SIGTERM/context abort or broken stdout.
    process.stdin.destroy();
  }
  function outputFailed() {
    transportError ??= new Error("Private resolver output failed");
    stop();
  }
  function outputClosed() { if (!stopped) outputFailed(); }
  function write(line: string): Promise<void> {
    const { promise, resolve, reject } = Promise.withResolvers<void>();
    if (transportError || process.stdout.destroyed || process.stdout.writableEnded) {
      outputFailed(); reject(transportError); return promise;
    }
    // The write callback waits for the stream to consume this frame, including
    // backpressure. One reader and one serialized worker bound pending writes.
    try { process.stdout.write(line, error => { if (error) { outputFailed(); reject(transportError); } else resolve(); }); }
    catch { outputFailed(); reject(transportError); }
    return promise;
  }
  function send(reply: Reply): Promise<void> {
    let line = `${JSON.stringify(reply)}\n`;
    if (Buffer.byteLength(line) > RESOLVE_MAX_FRAME_BYTES) line = `${JSON.stringify(errorReply(reply.id, "resolve_failed", "Resolver response exceeds the frame limit"))}\n`;
    const pending = output.then(() => write(line));
    output = pending.catch(() => {});
    return pending;
  }
  function failureMessage(error: unknown, knownRefresh: ReadonlySet<string>): string {
    try { return safeResolutionError(context.storage, error, knownRefresh).slice(0, 4096) || "Credential resolution failed"; }
    catch { return "Credential resolution failed"; }
  }
  function rememberRefreshSecrets(known: Set<string>) {
    for (const { credential } of context.storage.credentials.list()) {
      if (credential.type !== "oauth") continue;
      if (credential.refresh) known.add(credential.refresh);
      if ("refreshToken" in credential && typeof credential.refreshToken === "string" && credential.refreshToken) known.add(credential.refreshToken);
      if ("refresh_token" in credential && typeof credential.refresh_token === "string" && credential.refresh_token) known.add(credential.refresh_token);
    }
  }
  async function drain() {
    while (queue.length) {
      const job = queue.shift()!;
      active = job;
      if (stopped) job.abort.abort();
      const signal = AbortSignal.any([context.signal, job.abort.signal]);
      const knownRefresh = new Set<string>();
      let reply: Reply;
      try {
        signal.throwIfAborted();
        rememberRefreshSecrets(knownRefresh);
        await reload();
        rememberRefreshSecrets(knownRefresh);
        signal.throwIfAborted();
        const rows = await resolveCredentials({ ...context, signal }, job.request);
        signal.throwIfAborted();
        reply = { id: job.id, result: job.request.all ? rows : rows[0] ?? null };
        // Compare semantic exported values, not JSON key/substrings: a refresh
        // value like "r" must not collide with harmless keys such as "provider".
        for (const row of rows) for (const value of Object.values(row)) {
          if (typeof value === "string" && knownRefresh.has(value)) throw new Error("Resolver result contains a private refresh credential");
        }
      } catch (error) {
        reply = signal.aborted ? errorReply(job.id, "cancelled", "Credential resolution cancelled")
          : errorReply(job.id, "resolve_failed", failureMessage(error, knownRefresh));
      }
      try { if (!transportError) await send(reply); }
      finally { jobs.delete(job.id); active = undefined; }
    }
  }
  function startWorker() {
    if (worker) return;
    worker = drain().catch(() => { outputFailed(); }).finally(() => { worker = undefined; if (queue.length) startWorker(); });
  }
  async function accept(bytes: Uint8Array) {
    let value: unknown;
    try { value = JSON.parse(decoder.decode(bytes)); }
    catch { await send(errorReply(null, "invalid_request", "Expected a UTF-8 JSON object")); return; }
    if (!value || typeof value !== "object" || Array.isArray(value)) {
      await send(errorReply(null, "invalid_request", "Expected a request object")); return;
    }
    const input = value as Record<string, unknown>;
    const fields = Object.keys(input);
    if (fields.length === 1 && fields[0] === "cancel" && validId(input.cancel)) {
      jobs.get(input.cancel)?.abort.abort(); return;
    }
    const id = validId(input.id) ? input.id : null;
    if (id === null || fields.some(key => !Object.hasOwn(requestFields, key))
      || typeof input.provider !== "string" || !input.provider || input.provider !== input.provider.trim() || /[\u0000-\u001f/]/.test(input.provider)
      || ("all" in input && typeof input.all !== "boolean")
      || ("session" in input && typeof input.session !== "string")
      || ("force_refresh" in input && typeof input.force_refresh !== "boolean")
      || ("rejected_token" in input && typeof input.rejected_token !== "string")) {
      await send(errorReply(id, "invalid_request", "Invalid resolver request fields")); return;
    }
    if (jobs.has(id)) { await send(errorReply(id, "invalid_request", "Request ID is already active")); return; }
    if (queue.length >= RESOLVE_MAX_QUEUED) { await send(errorReply(id, "invalid_request", "Resolver queue is full")); return; }
    const job: Job = { id, abort: new AbortController(), request: { provider: input.provider,
      all: input.all as boolean | undefined, session: input.session as string | undefined,
      forceRefresh: input.force_refresh as boolean | undefined, rejectedToken: input.rejected_token as string | undefined } };
    jobs.set(id, job); queue.push(job); startWorker();
  }

  process.stdout.on("error", outputFailed);
  process.stdout.on("close", outputClosed);
  context.signal.addEventListener("abort", stop, { once: true });
  try {
    if (context.signal.aborted) stop();
    if (!stopped) for await (const input of process.stdin) {
      const chunk: Buffer = Buffer.isBuffer(input) ? input : Buffer.from(input);
      let offset = 0;
      while (offset < chunk.length && !stopped) {
        const newline = chunk.indexOf(10, offset);
        const end = newline < 0 ? chunk.length : newline;
        const length = end - offset;
        if (!discarding && frameBytes + length > frame.length) {
          discarding = true; frameBytes = 0;
          await send(errorReply(null, "invalid_request", "Resolver frame exceeds 1 MiB including newline"));
        }
        if (!discarding) { chunk.copy(frame, frameBytes, offset, end); frameBytes += length; }
        if (newline >= 0) {
          if (!discarding) await accept(frame.subarray(0, frameBytes));
          frameBytes = 0; discarding = false;
        }
        offset = newline < 0 ? chunk.length : newline + 1;
      }
    }
    if (!stopped && frameBytes) {
      stop();
      await send(errorReply(null, "invalid_request", "Resolver frame is missing its newline"));
    }
  } catch {
    // destroy() on owner cancellation can interrupt an in-progress read.
    if (!stopped) transportError = new Error("Private resolver input failed");
  } finally {
    stop();
    while (worker || queue.length) { if (!worker) startWorker(); await worker; }
    await output;
    context.signal.removeEventListener("abort", stop);
    process.stdout.removeListener("error", outputFailed);
    process.stdout.removeListener("close", outputClosed);
  }
  if (transportError) throw transportError;
}
