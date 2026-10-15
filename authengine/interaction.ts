import { mkdtemp, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { createInterface } from "node:readline/promises";
import { setTimeout as delay } from "node:timers/promises";
import type { Subprocess } from "bun";
import type { OAuthBrowserSessionRequest, OAuthPrompt } from "@oh-my-pi/pi-ai/registry/oauth/types";
import { array, object, text } from "./json";

export async function prompt(question: OAuthPrompt, signal: AbortSignal, secretEnv?: string): Promise<string> {
  if (question.secret && secretEnv) {
    const value = process.env[secretEnv];
    if (value === undefined) throw new Error(`Secret environment variable ${secretEnv} is unset`);
    return value;
  }
  if (!question.secret) {
    const reader = createInterface({ input: process.stdin, output: process.stderr, terminal: Boolean(process.stdin.isTTY) });
    try { return await reader.question(`${question.message} `, { signal }); } finally { reader.close(); }
  }
  if (!process.stdin.isTTY) throw new Error("Secret input requires a terminal or --secret-env NAME");
  process.stderr.write(`${question.message} `);
  return await new Promise<string>((resolve, reject) => {
    let value = "";
    const priorRaw = process.stdin.isRaw;
    process.stdin.setRawMode(true);
    process.stdin.resume();
    const finish = (error?: Error) => {
      process.stdin.off("data", receive);
      signal.removeEventListener("abort", cancel);
      process.stdin.setRawMode(priorRaw);
      process.stdin.pause();
      process.stderr.write("\n");
      if (error) reject(error); else resolve(value);
    };
    const cancel = () => finish(new Error("Login cancelled"));
    const receive = (data: Buffer) => {
      for (const ch of data.toString("utf8")) {
        if (ch === "\u0003" || ch === "\u0004") { cancel(); return; }
        if (ch === "\r" || ch === "\n") { finish(); return; }
        if (ch === "\u007f") value = value.slice(0, -1); else if (ch >= " ") value += ch;
      }
    };
    signal.addEventListener("abort", cancel, { once: true });
    process.stdin.on("data", receive);
  });
}

/** Launch an isolated Chromium profile; no user browser cookies are inspected. */
export async function browserSession(request: OAuthBrowserSessionRequest, signal?: AbortSignal): Promise<string> {
  signal?.throwIfAborted();
  const executable = process.env.STING_AUTH_CHROMIUM || ["chromium", "chromium-browser", "google-chrome", "google-chrome-stable"].map(name => Bun.which(name)).find(Boolean);
  if (!executable) throw new Error("Browser SSO needs Chromium: install chromium or set STING_AUTH_CHROMIUM to its executable path");
  const profile = await mkdtemp(join(tmpdir(), "sting-auth-browser-"));
  const lifetime = new AbortController();
  const cancel = () => lifetime.abort(signal?.reason ?? new Error("Login cancelled"));
  signal?.addEventListener("abort", cancel, { once: true });
  if (signal?.aborted) cancel();
  // One deadline owns startup, the WebSocket handshake, every CDP call, and polling.
  const timeout = setTimeout(() => lifetime.abort(new Error("Browser SSO timed out after five minutes")), 5 * 60_000);
  let child: Subprocess<"ignore", "ignore", "ignore"> | undefined;
  let socket: WebSocket | undefined;
  let disconnect: (() => void) | undefined;
  try {
    lifetime.signal.throwIfAborted();
    child = Bun.spawn([executable, `--user-data-dir=${profile}`, "--remote-debugging-port=0", "--no-first-run", "--no-default-browser-check", request.url], { stdin: "ignore", stdout: "ignore", stderr: "ignore", env: process.env });
    void child.exited.then(
      () => lifetime.abort(new Error("Login browser closed")),
      error => lifetime.abort(error),
    );
    let endpoint = "";
    while (!endpoint) {
      lifetime.signal.throwIfAborted();
      if (child.exitCode !== null) throw new Error("Chromium exited before its private debugging endpoint was available");
      try {
        const [port, route] = (await readFile(join(profile, "DevToolsActivePort"), "utf8")).trim().split("\n");
        if (port && route) endpoint = `ws://127.0.0.1:${port}${route}`;
      } catch (error) {
        if (!(error instanceof Error && "code" in error && error.code === "ENOENT")) throw error;
      }
      if (!endpoint) await delay(100, undefined, { signal: lifetime.signal });
    }
    lifetime.signal.throwIfAborted();
    socket = new WebSocket(endpoint);
    const connected = socket;
    const opened = Promise.withResolvers<void>();
    let failure: Error | undefined;
    let id = 0;
    const calls = new Map<number, { resolve: (value: unknown) => void; reject: (error: Error) => void }>();
    const fail = (reason: unknown) => {
      if (!failure) failure = reason instanceof Error ? reason : new Error(String(reason));
      opened.reject(failure);
      for (const pending of calls.values()) pending.reject(failure);
      calls.clear();
    };
    const onOpen = () => opened.resolve();
    const onError = () => fail(new Error("Chromium debugging connection failed"));
    const onClose = () => fail(new Error("Login browser closed"));
    const onAbort = () => fail(lifetime.signal.reason);
    const onMessage = (event: MessageEvent) => {
      try {
        const message = object(JSON.parse(String(event.data)));
        if (typeof message.id !== "number") return;
        const pending = calls.get(message.id);
        if (!pending) return;
        calls.delete(message.id);
        if (message.error) pending.reject(new Error("Chromium cookie query failed")); else pending.resolve(message.result);
      } catch (error) { fail(error); }
    };
    connected.addEventListener("open", onOpen);
    connected.addEventListener("error", onError);
    connected.addEventListener("close", onClose);
    connected.addEventListener("message", onMessage);
    lifetime.signal.addEventListener("abort", onAbort, { once: true });
    disconnect = () => {
      lifetime.signal.removeEventListener("abort", onAbort);
      connected.removeEventListener("open", onOpen);
      connected.removeEventListener("error", onError);
      connected.removeEventListener("close", onClose);
      connected.removeEventListener("message", onMessage);
      fail(new Error("Chromium debugging connection closed"));
    };
    // Observe cancellation and an already closed socket even before the opening await.
    if (lifetime.signal.aborted) onAbort();
    else if (connected.readyState === WebSocket.OPEN) onOpen();
    else if (connected.readyState !== WebSocket.CONNECTING) onClose();
    await opened.promise;
    while (true) {
      lifetime.signal.throwIfAborted();
      if (failure) throw failure;
      if (connected.readyState !== WebSocket.OPEN) throw new Error("Login browser closed");
      const response = await new Promise<unknown>((resolve, reject) => {
        const next = ++id;
        calls.set(next, { resolve, reject });
        try { connected.send(JSON.stringify({ id: next, method: "Storage.getCookies" })); }
        catch (error) { calls.delete(next); reject(error); }
      });
      const cookies = array(object(response).cookies).map(cookie => object(cookie));
      const hostname = new URL(request.url).hostname;
      for (const name of request.cookieNames) {
        const cookie = cookies.find(row => {
          if (row.name !== name || !text(row.value).length) return false;
          let domain = text(row.domain);
          if (domain.startsWith(".")) domain = domain.slice(1);
          return domain.length > 0 && hostname.endsWith(domain)
            && (hostname.length === domain.length || hostname[hostname.length - domain.length - 1] === ".");
        });
        if (cookie) return text(cookie.value);
      }
      await delay(500, undefined, { signal: lifetime.signal });
    }
  } finally {
    clearTimeout(timeout);
    signal?.removeEventListener("abort", cancel);
    disconnect?.();
    try { socket?.close(); }
    finally {
      try {
        if (child) {
          // A private Chromium that ignores graceful termination cannot hold login open.
          const ownedChild = child;
          const force = setTimeout(() => { if (ownedChild.exitCode === null) ownedChild.kill("SIGKILL"); }, 1_000);
          try {
            if (ownedChild.exitCode === null) ownedChild.kill("SIGTERM");
            await ownedChild.exited;
          } finally { clearTimeout(force); }
        }
      } finally { await rm(profile, { recursive: true, force: true }); }
    }
  }
}
