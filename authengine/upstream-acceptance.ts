import { object } from "./json";

export interface UpstreamAcceptance { accepted: boolean; ready: Promise<void>; accept(): void }
export interface GatedBody {
  reader: ReadableStreamDefaultReader<Uint8Array>;
  prefix: Uint8Array[];
  pending?: Promise<ReadableStreamReadResult<Uint8Array>>;
}
export function upstreamAcceptance(): UpstreamAcceptance {
  const ready = Promise.withResolvers<void>();
  return { accepted: false, ready: ready.promise, accept() { this.accepted = true; ready.resolve(); } };
}
const PRELUDE: Record<string, true> = {
  start: true, message_start: true, "response.created": true, "response.in_progress": true,
  "response.output_item.added": true, "response.content_part.added": true,
  "response.reasoning_summary_part.added": true, text_start: true, thinking_start: true, toolcall_start: true,
};

/** Do not commit an initial account header while an upstream 401/429 retry can still select another row. */
export async function gateUpstreamHeaders(response: Response, acceptance: UpstreamAcceptance, signal: AbortSignal): Promise<GatedBody | undefined> {
  if (!response.body) return undefined;
  const gate: GatedBody = { reader: response.body.getReader(), prefix: [] };
  const contentType = response.headers.get("Content-Type") ?? "";
  if (acceptance.accepted || (!contentType.includes("text/event-stream") && !contentType.includes("application/x-ndjson"))) return gate;
  const accepted = acceptance.ready.then(() => undefined);
  const cancelled = Promise.withResolvers<never>();
  const onAbort = () => cancelled.reject(signal.reason ?? new Error("Request cancelled before upstream acceptance"));
  signal.addEventListener("abort", onAbort, { once: true });
  if (signal.aborted) onAbort();
  const decoder = new TextDecoder();
  let scan = "";
  try {
    while (!acceptance.accepted) {
      gate.pending = gate.reader.read();
      const next = await Promise.race([accepted, gate.pending, cancelled.promise]);
      if (next === undefined) break;
      gate.pending = undefined;
      if (next.done) break;
      gate.prefix.push(next.value);
      scan += decoder.decode(next.value, { stream: true });
      let newline: number;
      while ((newline = scan.indexOf("\n")) !== -1) {
        const line = scan.slice(0, newline).trim(); scan = scan.slice(newline + 1);
        const data = line.startsWith("data:") ? line.slice(5).trimStart() : line;
        if (data === "[DONE]") return gate;
        let event;
        try { event = object(JSON.parse(data)); } catch { continue; }
        if (typeof event.type === "string") { if (!PRELUDE[event.type]) return gate; continue; }
        if (Array.isArray(event.choices)) for (const rawChoice of event.choices) {
          const choice = object(rawChoice);
          if (choice.finish_reason !== undefined && choice.finish_reason !== null) return gate;
          if (choice.delta && typeof choice.delta === "object" && !Array.isArray(choice.delta)) {
            for (const [key, value] of Object.entries(choice.delta)) if (key !== "role" && value !== "" && value !== null) return gate;
          }
        }
      }
    }
    return gate;
  } catch (error) {
    await gate.reader.cancel(error).catch(() => {});
    throw error;
  } finally { signal.removeEventListener("abort", onAbort); }
}
