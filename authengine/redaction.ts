import type { AuthStorage } from "@oh-my-pi/pi-ai/auth-storage";

export function rememberRefreshSecrets(storage: AuthStorage | undefined, secrets = new Set<string>()): Set<string> {
  for (const row of storage?.credentials.list() ?? []) {
    if (row.credential.type !== "oauth") continue;
    if (row.credential.refresh) secrets.add(row.credential.refresh);
    if ("refreshToken" in row.credential && typeof row.credential.refreshToken === "string") secrets.add(row.credential.refreshToken);
    if ("refresh_token" in row.credential && typeof row.credential.refresh_token === "string") secrets.add(row.credential.refresh_token);
  }
  return secrets;
}

export function safeResolutionError(storage: AuthStorage | undefined, error: unknown, knownRefresh: Iterable<string> = []): string {
  return redactRefresh(error instanceof Error ? error.message : String(error), rememberRefreshSecrets(storage, new Set(knownRefresh)));
}

function redactRefresh(message: string, secrets: Iterable<string>): string {
  for (const secret of secrets) {
    if (!secret) continue;
    message = message.replaceAll(secret, "[REDACTED]");
    const escaped = JSON.stringify(secret).slice(1, -1);
    if (escaped !== secret) message = message.replaceAll(escaped, "[REDACTED]");
  }
  return message;
}

/** Redact string values, not serialized JSON syntax: public response shapes stay intact. */
export function publicAuthJson(storage: AuthStorage | undefined, value: unknown, knownRefresh = new Set<string>()): string {
  const secrets = rememberRefreshSecrets(storage, knownRefresh);
  return JSON.stringify(value, (_key, item) => typeof item === "string" ? redactRefresh(item, secrets) : item);
}

/** The helper owns this boundary; refresh grants never leave it for host-side redaction. */
export async function publicAuthResponse(storage: AuthStorage, response: Response, knownRefresh: Set<string>): Promise<Response> {
  if (!response.body) return response;
  const type = response.headers.get("content-type") ?? "";
  const headers = new Headers(response.headers);
  headers.delete("content-length");
  if (type.includes("application/json")) {
    return new Response(publicAuthJson(storage, await response.json(), knownRefresh), { status: response.status, statusText: response.statusText, headers });
  }
  const sse = type.includes("text/event-stream");
  if (!sse && !type.includes("application/x-ndjson")) return response;
  const decoder = new TextDecoder();
  const encoder = new TextEncoder();
  let pending = "";
  function line(value: string): string {
    if (sse && !value.startsWith("data:")) return value;
    const prefix = sse ? value.slice(0, value[5] === " " ? 6 : 5) : "";
    const data = value.slice(prefix.length);
    if (!data.trim() || data.trim() === "[DONE]") return value;
    return prefix + publicAuthJson(storage, JSON.parse(data), knownRefresh);
  }
  const body = response.body.pipeThrough(new TransformStream<Uint8Array, Uint8Array>({
    transform(chunk, controller) {
      pending += decoder.decode(chunk, { stream: true });
      let end;
      while ((end = pending.indexOf("\n")) !== -1) {
        controller.enqueue(encoder.encode(line(pending.slice(0, end)) + "\n"));
        pending = pending.slice(end + 1);
      }
    },
    flush(controller) {
      pending += decoder.decode();
      if (pending) controller.enqueue(encoder.encode(line(pending)));
    },
  }));
  return new Response(body, { status: response.status, statusText: response.statusText, headers });
}
