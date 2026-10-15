// Explicit proof.ts private-browser protocol injection, not a Chromium/OAuth replacement.
// The child ignores SIGTERM to exercise owned cleanup on faults and cookie-domain selection.
import { readFileSync, writeFileSync } from "node:fs";
import { createServer } from "node:http";
import { join } from "node:path";

export function register({ registerOAuthProvider }) {
  registerOAuthProvider({
    id: "sting-browser-lifetime-proof", name: "Isolated browser lifetime faults",
    async login(callbacks) {
      const cancel = new AbortController();
      const mode = process.env.STING_BROWSER_LIFETIME_MODE;
      const phase = mode === "abort-opening" ? "opening" : "request";
      const timer = mode.startsWith("abort-") ? setInterval(() => {
        try {
          const receipt = JSON.parse(readFileSync(process.env.STING_BROWSER_LIFETIME_RECEIPT, "utf8"));
          if (receipt.phase === phase) cancel.abort(new Error("Isolated browser flow cancelled"));
        } catch (error) { if (error.code !== "ENOENT") cancel.abort(error); }
      }, 10) : undefined;
      try {
        const cookie = await callbacks.onBrowserSession({ url: mode === "cookie-domain" ? "http://sub.example.invalid/browser-domain-proof" : "http://127.0.0.1/browser-lifetime-proof", cookieNames: ["fixture-session"] }, callbacks.signal ? AbortSignal.any([callbacks.signal, cancel.signal]) : cancel.signal);
        if (mode !== "cookie-domain") throw new Error("A browser fault fixture must not authorize an account");
        if (cookie !== "owned-domain-cookie") throw new Error("A similarly suffixed unrelated cookie domain was accepted");
        return { access: "domain-proof-access", refresh: "domain-proof-refresh", expires: Date.now() + 3_600_000, accountId: "owned-cookie-domain" };
      } finally { clearInterval(timer); }
    },
  });
}

const profileArgument = process.argv.find(argument => argument.startsWith("--user-data-dir="));
if (profileArgument) {
  const profile = profileArgument.slice("--user-data-dir=".length);
  const mode = process.env.STING_BROWSER_LIFETIME_MODE;
  const receipt = process.env.STING_BROWSER_LIFETIME_RECEIPT;
  const publish = phase => writeFileSync(receipt, JSON.stringify({ pid: process.pid, profile, mode, phase }));
  process.on("SIGTERM", () => {});
  publish("starting");
  let port;
  if (mode.endsWith("opening")) {
    const server = createServer();
    server.on("upgrade", (_request, socket) => {
      publish("opening");
      if (mode === "close-opening") socket.end();
    });
    await new Promise(resolve => server.listen(0, "127.0.0.1", resolve));
    port = server.address().port;
  } else {
    const server = Bun.serve({
      hostname: "127.0.0.1", port: 0,
      fetch(request, server) {
        if (server.upgrade(request)) return;
        return new Response("Expected a private CDP WebSocket", { status: 400 });
      },
      websocket: {
        message(socket, data) {
          const message = JSON.parse(String(data));
          if (message.method !== "Storage.getCookies") throw new Error("Unexpected fixture CDP method");
          publish("request");
          if (mode === "close-request") socket.close();
          else if (mode === "error-request") socket.send("invalid CDP JSON");
          else if (mode === "cookie-domain") socket.send(JSON.stringify({ id: message.id, result: { cookies: [
            { name: "fixture-session", domain: "ample.invalid", value: "wrong-domain-cookie" },
            { name: "fixture-session", domain: ".example.invalid", value: "owned-domain-cookie" },
          ] } }));
        },
      },
    });
    port = server.port;
  }
  writeFileSync(join(profile, "DevToolsActivePort"), `${port}\n/devtools/browser/lifetime-proof\n`);
}
