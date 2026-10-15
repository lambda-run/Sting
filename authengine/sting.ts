import { readSseEvents } from "@oh-my-pi/pi-utils";
import type { AuthGatewayRouter } from "@oh-my-pi/pi-ai/auth-gateway/server";
import type { Model, Api } from "@oh-my-pi/pi-ai/types";
import { ProviderHttpError } from "@oh-my-pi/pi-ai/error/classes";
import { classifyGatewayError } from "@oh-my-pi/pi-ai/error/gateway";
import { isProviderRetryableError } from "@oh-my-pi/pi-ai/error/retryable";
import { array, number, object, text } from "./json";
import type { ObjectJson } from "./json";
import { currentAttemptScope } from "./attempts";

const OPAQUE_PREFIX = "sting-auth:content-v1:";
const REPLAY_FIELDS = ["api", "provider", "model", "credentialId", "responseId", "upstreamProvider", "upstreamModel", "serviceTier", "providerPayload", "requestControls", "inputTransformations", "timestamp"];
function replayMetadata(signature: unknown, nativeField: string): ObjectJson {
  if (!signature) return {};
  const value = text(signature);
  return value.startsWith(OPAQUE_PREFIX) ? object(JSON.parse(value.slice(OPAQUE_PREFIX.length))) : { [nativeField]: value };
}
function preservedSignature(part: ObjectJson, omitted: string[], nativeField: string): { signature?: string } {
  const metadata = Object.fromEntries(Object.entries(part).filter(([key]) => !omitted.includes(key)));
  const keys = Object.keys(metadata);
  if (!keys.length) return {};
  if (keys.length === 1 && keys[0] === nativeField && typeof metadata[nativeField] === "string") return { signature: text(metadata[nativeField]) };
  return { signature: OPAQUE_PREFIX + JSON.stringify(metadata) };
}
export async function stingStream(req: Request, peer: string, router: AuthGatewayRouter, resolveModel: (id: string) => Model<Api> | undefined): Promise<Response> {
  const attempts = currentAttemptScope();
  const input = object(await req.json());
  const requested = text(input.model);
  const model = resolveModel(requested);
  if (!model) return Response.json({ error: `Unknown model ${requested}` }, { status: 400 });
  const messages: ObjectJson[] = [];
  const emptyUsage = { input: 0, output: 0, cacheRead: 0, cacheWrite: 0, totalTokens: 0, cost: { input: 0, output: 0, cacheRead: 0, cacheWrite: 0, total: 0 } };
  for (const raw of array(input.messages)) {
    const message = object(raw);
    const role = text(message.role);
    if (role !== "user" && role !== "assistant") throw new Error("Invalid message role");
    let content: ObjectJson[] = [];
    let historical: ObjectJson = {};
    const flush = () => {
      if (!content.length) return;
      messages.push(role === "assistant" ? { api: model.api, provider: model.provider, model: model.id, usage: emptyUsage, stopReason: "stop", timestamp: Date.now(), ...historical, role, content } : { role, content, timestamp: Date.now() });
      content = [];
    };
    for (const rawPart of array(message.parts)) {
      const part = object(rawPart);
      const metadata = replayMetadata(part.signature, part.type === "text" ? "textSignature" : part.type === "thinking" ? "thinkingSignature" : "thoughtSignature");
      if (metadata._stingMessage !== undefined) {
        const saved = object(metadata._stingMessage);
        for (const field of REPLAY_FIELDS) if (saved[field] !== undefined) historical[field] = saved[field];
        delete metadata._stingMessage;
      }
      switch (part.type) {
        case "text": content.push({ type: "text", text: text(part.text, ""), ...metadata }); break;
        case "thinking": content.push({ type: "thinking", thinking: text(part.text, ""), ...metadata }); break;
        case "tool_call": {
          const args = object(part.args);
          if (Buffer.byteLength(JSON.stringify(args)) > 1048576) throw new Error("Tool arguments exceed 1 MiB");
          content.push({ type: "toolCall", id: text(part.call_id), name: text(part.name), arguments: args, ...metadata });
          break;
        }
        case "tool_result":
          flush();
          messages.push({ role: "toolResult", toolCallId: text(part.call_id), toolName: text(part.name), content: [{ type: "text", text: text(part.text, "") }], isError: part.status !== "ok", timestamp: Date.now() });
          break;
        default: throw new Error(`Unsupported Sting part ${String(part.type)}`);
      }
    }
    flush();
  }
  const tools = input.tools === undefined ? [] : array(input.tools).map(raw => {
    const tool = object(raw);
    return { name: text(tool.name), description: text(tool.description, ""), parameters: object(tool.schema), strict: input.strict === true };
  });
  const request = new Request(new URL("/v1/pi/stream", req.url), {
    method: "POST", headers: req.headers, signal: req.signal,
    body: JSON.stringify({ modelId: `${model.provider}/${model.id}`, context: { systemPrompt: input.system ? [text(input.system)] : [], messages, tools }, options: {
      maxTokens: number(input.max_tokens, model.maxTokens), disableReasoning: input.thinking !== true,
      ...(input.force_tool ? { toolChoice: { name: text(input.force_tool) } } : {}),
      ...(req.headers.get("x-session-id") || process.env.STING_AUTH_SESSION_ID ? { sessionId: req.headers.get("x-session-id") || process.env.STING_AUTH_SESSION_ID } : {}),
      ...(input.no_cache === true ? { cacheRetention: "none", promptCache: false } : {}),
    } }),
  });
  const response = await router.route(request, peer);
  if (!response.ok || !response.body) return response;
  const source = response.body;
  const encoder = new TextEncoder();
  const abort = new AbortController();
  const body = new ReadableStream<Uint8Array>({
    async start(controller) {
      let committed = false;
      const emit = (event: ObjectJson) => {
        if (event.type === "tool" || (event.type === "delta" && typeof event.text === "string" && event.text.length > 0)) committed = true;
        controller.enqueue(encoder.encode(`${JSON.stringify(event)}\n`));
      };
      const emitted = new Map<string, number>();
      try {
        for await (const sse of readSseEvents(source, abort.signal)) {
          if (sse.data === "[DONE]") break;
          const event = object(JSON.parse(sse.data));
          if (event.type === "text_delta" || event.type === "thinking_delta") {
            const channel = event.type === "text_delta" ? "text" : "thinking";
            const delta = text(event.delta);
            const key = `${channel}:${number(event.contentIndex)}`;
            emitted.set(key, (emitted.get(key) ?? 0) + delta.length);
            emit({ type: "delta", channel, text: delta });
          }
          if (event.type === "text_end" || event.type === "thinking_end") {
            const channel = event.type === "text_end" ? "text" : "thinking";
            const complete = text(event.content, "");
            const key = `${channel}:${number(event.contentIndex)}`;
            const prior = emitted.get(key) ?? 0;
            if (complete.length > prior) emit({ type: "delta", channel, text: complete.slice(prior) });
            emitted.set(key, complete.length);
          }
          if (event.type === "toolcall_end") {
            const tool = object(event.toolCall);
            const args = object(tool.arguments);
            if (Buffer.byteLength(JSON.stringify(args)) > 1048576) throw new Error("Tool arguments exceed 1 MiB");
            emit({ type: "tool", call_id: text(tool.id), name: text(tool.name), args });
          }
          if (event.type === "done") {
            const message = object(event.message);
            const parts: ObjectJson[] = array(message.content).map(raw => {
              const part = object(raw);
              switch (part.type) {
                case "text": return { type: "text", text: text(part.text), ...preservedSignature(part, ["type", "text"], "textSignature") };
                case "thinking": return { type: "thinking", text: text(part.thinking), ...preservedSignature(part, ["type", "thinking"], "thinkingSignature") };
                case "redactedThinking": return { type: "thinking", text: "", ...preservedSignature(part, [], "thinkingSignature") };
                case "toolCall": return { type: "tool_call", call_id: text(part.id), name: text(part.name), args: object(part.arguments), ...preservedSignature(part, ["type", "id", "name", "arguments"], "thoughtSignature") };
                default: throw new Error(`Cannot represent upstream content ${String(part.type)} in Sting message`);
              }
            });
            if (parts.length) {
              const last = parts[parts.length - 1];
              const metadata = replayMetadata(last.signature, last.type === "text" ? "textSignature" : last.type === "thinking" ? "thinkingSignature" : "thoughtSignature");
              const saved: ObjectJson = {};
              for (const field of REPLAY_FIELDS) if (message[field] !== undefined) saved[field] = message[field];
              metadata._stingMessage = saved;
              last.signature = OPAQUE_PREFIX + JSON.stringify(metadata);
            }
            const usage = object(message.usage);
            emit({ type: "done", message: { role: "assistant", parts }, done: { model: `${text(message.provider)}/${text(message.model)}`, stop: text(message.stopReason), usage: { input_tokens: number(usage.input, 0), output_tokens: number(usage.output, 0), cache_read_tokens: number(usage.cacheRead, 0), cache_write_tokens: number(usage.cacheWrite, 0) }, ...(attempts ? { upstream_attempts: attempts.summary() } : {}) } });
          }
          if (event.type === "error") {
            const failure = event.error && typeof event.error === "object" ? object(event.error) : {};
            const message = text(failure.errorMessage ?? event.errorMessage, "Upstream model request failed");
            const status = event.reason === "aborted" ? 499 : typeof failure.errorStatus === "number" ? failure.errorStatus : undefined;
            const original = status === undefined ? new Error(message) : new ProviderHttpError(message, status);
            const classified = classifyGatewayError(original);
            emit({ type: "error", code: classified.type, message, status: classified.status, retryable: !committed && classified.status !== 499 && isProviderRetryableError(original), ...(attempts ? { upstream_attempts: attempts.summary() } : {}) });
          }
        }
        controller.close();
      } catch (error) {
        if (!abort.signal.aborted) {
          emit({ type: "error", code: "gateway_error", message: error instanceof Error ? error.message : String(error), retryable: false, ...(attempts ? { upstream_attempts: attempts.summary() } : {}) });
          controller.close();
        }
      }
    },
    async cancel(reason) { abort.abort(reason); await source.cancel(reason).catch(() => {}); },
  });
  return new Response(body, { headers: { "Content-Type": "application/x-ndjson", "Cache-Control": "no-store" } });
}
