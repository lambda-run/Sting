import { mkdtemp, readFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { createInterface } from "node:readline/promises";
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
  const executable = process.env.STING_AUTH_CHROMIUM || ["chromium", "chromium-browser", "google-chrome", "google-chrome-stable"].map(name => Bun.which(name)).find(Boolean);
  if (!executable) throw new Error("Browser SSO needs Chromium: install chromium or set STING_AUTH_CHROMIUM to its executable path");
  const profile = await mkdtemp(join(tmpdir(), "sting-auth-browser-"));
  const child = Bun.spawn([executable, `--user-data-dir=${profile}`, "--remote-debugging-port=0", "--no-first-run", "--no-default-browser-check", request.url], { stdout: "ignore", stderr: "ignore", env: process.env });
  let socket: WebSocket | undefined;
  try {
    const deadline = Date.now() + 5 * 60_000;
    let endpoint = "";
    while (!endpoint && Date.now() < deadline) {
      signal?.throwIfAborted();
      if (child.exitCode !== null) throw new Error("Chromium exited before its private debugging endpoint was available");
      try {
        const [port, route] = (await readFile(join(profile, "DevToolsActivePort"), "utf8")).trim().split("\n");
        if (port && route) endpoint = `ws://127.0.0.1:${port}${route}`;
      } catch (error) {
        if (!(error instanceof Error && "code" in error && error.code === "ENOENT")) throw error;
      }
      if (!endpoint) await Bun.sleep(100);
    }
    if (!endpoint) throw new Error("Timed out starting Chromium SSO");
    socket = new WebSocket(endpoint);
    const connected = socket;
    await new Promise<void>((resolve, reject) => { connected.onopen = () => resolve(); connected.onerror = () => reject(new Error("Chromium debugging connection failed")); });
    let id = 0;
    const calls = new Map<number, { resolve: (value: unknown) => void; reject: (error: Error) => void }>();
    connected.onmessage = event => {
      const message = object(JSON.parse(String(event.data)));
      if (typeof message.id !== "number") return;
      const pending = calls.get(message.id);
      if (!pending) return;
      calls.delete(message.id);
      if (message.error) pending.reject(new Error("Chromium cookie query failed")); else pending.resolve(message.result);
    };
    connected.onclose = () => { for (const pending of calls.values()) pending.reject(new Error("Login browser closed")); calls.clear(); };
    const cancel = () => connected.close();
    signal?.addEventListener("abort", cancel, { once: true });
    try {
      while (Date.now() < deadline) {
        signal?.throwIfAborted();
        const response = await new Promise<unknown>((resolve, reject) => { const next = ++id; calls.set(next, { resolve, reject }); connected.send(JSON.stringify({ id: next, method: "Storage.getCookies" })); });
        const cookies = array(object(response).cookies).map(cookie => object(cookie));
        const hostname = new URL(request.url).hostname;
        for (const name of request.cookieNames) {
          const cookie = cookies.find(row => row.name === name && hostname.endsWith(text(row.domain).replace(/^\./, "")) && text(row.value).length > 0);
          if (cookie) return text(cookie.value);
        }
        await Bun.sleep(500);
      }
      throw new Error("Browser SSO timed out after five minutes");
    } finally { signal?.removeEventListener("abort", cancel); }
  } finally {
    socket?.close();
    child.kill();
    await child.exited;
    await rm(profile, { recursive: true, force: true });
  }
}
