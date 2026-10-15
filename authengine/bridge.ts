import { number, object, text } from "./json";

/** Explicit host-owned PTY bridge: refresh grants never enter guest VM storage. */
export async function remoteAuthCli(args: string[]): Promise<number> {
  const endpoint = process.env.STING_AUTH_BRIDGE_URL;
  const token = process.env.STING_AUTH_BRIDGE_TOKEN;
  if (!endpoint || !token || token.length < 24) throw new Error("Remote auth requires STING_AUTH_BRIDGE_URL and a capability of at least 24 characters");
  const url = new URL(endpoint);
  if (url.protocol !== "ws:" && url.protocol !== "wss:") throw new Error("Auth CLI bridge URL must use ws(s)");
  const command = args[0] ?? "help";
  const allowed: Record<string, true> = { providers: true, accounts: true, login: true, logout: true, usage: true, check: true };
  if (!allowed[command]) throw new Error("Remote auth bridge permits only providers/accounts/login/logout/usage/check; provider credentials remain host-only");
  const argv = [command];
  let provider: string | undefined;
  for (let index = 1; index < args.length; index++) {
    const value = args[index];
    if (value === "--json") { argv.push(value); continue; }
    if (value === "--headless" && command === "login") { argv.push(value); continue; }
    if (value === "--all" && command === "logout") { argv.push(value); continue; }
    if (value === "--account" && command === "logout") {
      const account = args[++index];
      if (!account || account.startsWith("-") || account.length > 256 || /[\u0000-\u001f]/.test(account)) throw new Error("Invalid remote account identifier");
      argv.push("--account", account); continue;
    }
    if (!provider && ["login", "logout", "accounts", "check"].includes(command) && /^[a-zA-Z0-9][a-zA-Z0-9._-]{0,127}$/.test(value)) {
      provider = value; argv.splice(1, 0, value); continue;
    }
    throw new Error(`Remote auth rejects nonsemantic argument ${value}`);
  }
  if (command === "logout" && !provider) throw new Error("Remote logout requires a provider");
  return await new Promise<number>((resolve, reject) => {
    const socket = new WebSocket(url, { headers: { Authorization: `Bearer ${token}` } });
    let finished = false;
    const wasRaw = process.stdin.isTTY && process.stdin.isRaw;
    const stop = () => {
      process.stdin.off("data", input);
      process.stdout.off("resize", resize);
      process.off("SIGINT", interrupt);
      process.off("SIGTERM", terminate);
      process.stdin.pause();
      if (process.stdin.isTTY) process.stdin.setRawMode(Boolean(wasRaw));
    };
    const input = (chunk: Buffer) => { if (socket.readyState === WebSocket.OPEN) socket.send(JSON.stringify({ type: "stdin", data: chunk.toString("base64") })); };
    const resize = () => { if (socket.readyState === WebSocket.OPEN) socket.send(JSON.stringify({ type: "resize", cols: process.stdout.columns || 80, rows: process.stdout.rows || 24 })); };
    const cancel = (code: number) => {
      if (finished) return;
      finished = true; stop(); socket.close(); resolve(code);
    };
    const interrupt = () => cancel(130);
    const terminate = () => cancel(143);
    process.once("SIGINT", interrupt);
    process.once("SIGTERM", terminate);
    socket.onopen = () => {
      if (finished) { socket.close(); return; }
      socket.send(JSON.stringify({ type: "start", argv, cols: process.stdout.columns || 80, rows: process.stdout.rows || 24 }));
      if (process.stdin.isTTY) process.stdin.setRawMode(true);
      process.stdin.on("data", input); process.stdout.on("resize", resize); process.stdin.resume();
    };
    socket.onmessage = event => {
      try {
        const message = object(JSON.parse(String(event.data)));
        if (message.type === "stdout") process.stdout.write(Buffer.from(text(message.data), "base64"));
        else if (message.type === "exit") { finished = true; stop(); socket.close(); resolve(number(message.code)); }
        else if (message.type === "error") throw new Error(text(message.message, "Host auth bridge failed"));
      } catch (error) { finished = true; stop(); socket.close(); reject(error); }
    };
    socket.onerror = () => { if (!finished) { finished = true; stop(); socket.close(); reject(new Error("Host auth bridge connection failed")); } };
    socket.onclose = () => { if (!finished) { finished = true; stop(); reject(new Error("Host auth bridge closed before command completion")); } };
  });
}
