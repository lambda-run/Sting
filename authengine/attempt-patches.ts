import { createHash } from "node:crypto";

/** Build-only observations of the original pinned providers; no provider/auth source is modified on disk. */
export const ATTEMPT_PATCHES = [
  { file: "packages/ai/src/providers/openai-codex-responses.ts", originalSha256: "63f575c2010893b01f4993ea43abe28f469ce2e2f4e1f9a763746091427bcac7", purpose: "Request-enqueued Codex ownership; actual WS handshake, generation send, steer and active-request ping dispatches/failures" },
  { file: "packages/ai/src/providers/cursor.ts", originalSha256: "5ed8a56e33cd2488a15fe856e0f83642b9b486e35e7139938fddd2e27b7fe8fe", purpose: "Actual HTTP2 negotiation/request/control writes and request-enqueued RunSSE/BidiAppend fetch classification" },
  { file: "packages/ai/src/providers/gitlab-duo-workflow.ts", originalSha256: "4423bf48c93c1d09e42b110c060d6fcd0c3a0554085f227d8a93b966eec314b1", purpose: "GitLab REST setup/control; WS handshake, workflow start and reused-socket action-response sends with captured request ownership" },
  { file: "packages/ai/src/providers/devin.ts", originalSha256: "d01d19414681cd77ea6a66a16683af2ebae48765a595e8ad26ac611697bfb867", purpose: "Devin auth encoding retries and model assignment are HTTP control, not generation" },
  { file: "packages/ai/src/providers/apple-foundation-models.ts", originalSha256: "9215f1e879a0d6e0cdf6b166f05f4a52c77ffe98dcc21c69a187c1ffaeb05a9c", purpose: "Actual on-device native generation bridge invocation and observed bridge failure/cancellation" },
  { file: "packages/ai/src/providers/cowork-fetch.ts", originalSha256: "2cca586a8dda30b40a38c26288e2f3b25b2cc5df1a16a1c89457e5f3c4f615e9", purpose: "Actual Node HTTPS Cowork dispatch bypassing fetch, retaining response identity and errors" },
  { file: "packages/ai/src/utils/proxy.ts", originalSha256: "fa6171fa17557ad8cef5aa8745200ec964065f078c8b945f3f9ece1bf8eaa112", purpose: "Actual proxy dial, CONNECT write and target TLS negotiation, separate from Cursor generation" },
  { file: "packages/ai/src/providers/gitlab-duo.ts", originalSha256: "b1e6f18a16b071e3101a7d14c861e0a5529de5be64fcb147a226dba0828f7805", purpose: "GitLab direct-access credential acquisition is HTTP control" },
  { file: "packages/ai/src/providers/openai-responses.ts", originalSha256: "70a75c113040a096d7701792d8041c73c878b37791ec16a70a9652e2a92d8e25", purpose: "Stored-response GET recovery polls are HTTP control, not another generation" },
  { file: "packages/ai/src/providers/google-gemini-cli.ts", originalSha256: "ad932c5906f57f862b919f003244b18ac63a6b7f6116f4f076cdd1faf6a500d7", purpose: "Antigravity version-manifest setup is HTTP control without changing endpoint modes" },
] as const;

function one(source: string, anchor: string, replacement: string, purpose: string): string {
  const index = source.indexOf(anchor);
  if (index < 0 || source.indexOf(anchor, index + anchor.length) >= 0) {
    throw new Error(`Pinned attempt observation anchor is missing/ambiguous: ${purpose}`);
  }
  return source.slice(0, index) + replacement + source.slice(index + anchor.length);
}
function within(source: string, start: string, end: string, purpose: string, patch: (section: string) => string): string {
  const first = source.indexOf(start);
  const last = first < 0 ? -1 : source.indexOf(end, first + start.length);
  if (first < 0 || last < 0 || source.indexOf(start, first + start.length) >= 0) {
    throw new Error(`Pinned attempt observation section is missing/ambiguous: ${purpose}`);
  }
  return source.slice(0, first) + patch(source.slice(first, last)) + source.slice(last);
}
function imports(source: string, names: string): string {
  return `import { ${names} } from "sting-auth:attempts";\n${source}`;
}

function codex(source: string): string {
  source = imports(source, "beginAttempt as stingBeginAttempt, currentAttemptScope as stingCurrentAttemptScope, type Attempt as StingAttempt, type AttemptScope as StingAttemptScope");
  source = one(source, "\t#activeRequest = false;", "\t#activeRequest = false;\n\t#stingRequestScope?: StingAttemptScope;\n\t#stingPingAttempt?: StingAttempt;", "Codex active-request scope");
  source = within(source, "\tasync connect(signal?: AbortSignal): Promise<void> {", "\n\tasync *streamRequest(", "Codex handshake", part => {
    part = one(part, "\t\tconst { promise, resolve, reject } = Promise.withResolvers<void>();", "\t\tconst { promise, resolve, reject: stingRejectHandshake } = Promise.withResolvers<void>();\n\t\tconst reject = (error: unknown): void => { stingHandshakeAttempt?.fail(); stingRejectHandshake(error); };", "Codex handshake rejection");
    const socket = "\t\tconst socket = new (WebSocket as unknown as new (url: string, opts: Bun.WebSocketOptions) => Bun.WebSocket)(\n\t\t\tthis.#url,\n\t\t\t{ headers: this.#headers, proxy: this.#proxy },\n\t\t);";
    part = one(part, socket, "\t\tconst stingHandshakeAttempt = stingBeginAttempt(stingCurrentAttemptScope(), \"transport\", \"websocket\");\n\t\tlet socket: Bun.WebSocket;\n\t\ttry {\n\t\t\tsocket = new (WebSocket as unknown as new (url: string, opts: Bun.WebSocketOptions) => Bun.WebSocket)(\n\t\t\t\tthis.#url,\n\t\t\t\t{ headers: this.#headers, proxy: this.#proxy },\n\t\t\t);\n\t\t} catch (error) { stingHandshakeAttempt?.fail(); throw error; }", "Codex actual WS construction");
    part = one(part, "\t\t\tthis.#lastInboundAt = Date.now();\n\t\t\tthis.#writeDebugWebSocketFrame(event.data);", "\t\t\tthis.#lastInboundAt = Date.now();\n\t\t\tthis.#stingPingAttempt = undefined;\n\t\t\tthis.#writeDebugWebSocketFrame(event.data);", "Codex ping inbound acknowledgement");
    return part;
  });
  const signature = "\tasync *streamRequest(\n\t\texchange: CodexWebSocketExchange,\n\t\ttimeouts: CodexWebSocketRequestTimeouts,\n\t\tsignal?: AbortSignal,\n\t\tonSseEvent?: (event: RawSseEvent) => void,\n\t): AsyncGenerator<Record<string, unknown>> {";
  source = one(source, signature, "\tstreamRequest(\n\t\texchange: CodexWebSocketExchange,\n\t\ttimeouts: CodexWebSocketRequestTimeouts,\n\t\tsignal?: AbortSignal,\n\t\tonSseEvent?: (event: RawSseEvent) => void,\n\t): AsyncGenerator<Record<string, unknown>> {\n\t\t// Capture at enqueue, not when a consumer resumes this deferred generator.\n\t\treturn this.#stingStreamRequest(exchange, timeouts, stingCurrentAttemptScope(), signal, onSseEvent);\n\t}\n\n\tasync *#stingStreamRequest(\n\t\texchange: CodexWebSocketExchange,\n\t\ttimeouts: CodexWebSocketRequestTimeouts,\n\t\tstingScope: StingAttemptScope | undefined,\n\t\tsignal?: AbortSignal,\n\t\tonSseEvent?: (event: RawSseEvent) => void,\n\t): AsyncGenerator<Record<string, unknown>> {", "Codex deferred stream enqueue");
  source = within(source, "\tasync *#stingStreamRequest(", "\n\t/**\n\t * Submit", "Codex physical request", part => {
    part = one(part, "\t\tthis.#activeRequest = true;", "\t\tthis.#activeRequest = true;\n\t\tthis.#stingRequestScope = stingScope;\n\t\tlet stingRequestAttempt: StingAttempt | undefined;", "Codex current request ownership");
    part = one(part, "\t\t\t\ttry {\n\t\t\t\t\tsocket.send(requestPayload);", "\t\t\t\tstingRequestAttempt = stingBeginAttempt(stingScope, \"generation\", \"websocket\");\n\t\t\t\ttry {\n\t\t\t\t\tsocket.send(requestPayload);", "Codex actual generation send");
    part = one(part, "\t\t\t\tyield next;", "\t\t\t\tif (eventType === \"error\" || eventType === \"response.failed\" ||\n\t\t\t\t\t(eventType === \"response.done\" && asRecord(next.response)?.status === \"failed\")) stingRequestAttempt?.fail();\n\t\t\t\tyield next;", "Codex observed failure frame after dispatch");
    part = one(part, "\t\t} finally {\n\t\t\tthis.#activeRequest = false;", "\t\t} catch (error) {\n\t\t\tstingRequestAttempt?.fail();\n\t\t\tthrow error;\n\t\t} finally {\n\t\t\tthis.#stingRequestScope = undefined;\n\t\t\tthis.#stingPingAttempt = undefined;\n\t\t\tthis.#activeRequest = false;", "Codex observed stream failure and ownership release");
    return part;
  });
  source = within(source, "\tsteer(previousResponseId: string, input: InputItem[]): Promise<CodexSteerAck> {", "\n\t/** True when the server failed", "Codex steer", part => {
    part = one(part, "\t\tconst waiter: CodexSteerWaiter = { previousResponseId, resolve, reject };", "\t\tlet stingSteerAttempt: StingAttempt | undefined;\n\t\tconst waiter: CodexSteerWaiter = {\n\t\t\tpreviousResponseId,\n\t\t\tresolve: ack => { if (!ack.accepted) stingSteerAttempt?.fail(); resolve(ack); },\n\t\t\treject: error => { stingSteerAttempt?.fail(); reject(error); },\n\t\t};", "Codex steer callback ownership");
    part = one(part, "\t\ttry {\n\t\t\tsocket.send(payload);", "\t\tstingSteerAttempt = stingBeginAttempt(stingCurrentAttemptScope(), \"control\", \"websocket\");\n\t\ttry {\n\t\t\tsocket.send(payload);", "Codex actual steer send");
    part = one(part, "\t\t} catch (error) {\n\t\t\tthis.#steerWaiters.splice", "\t\t} catch (error) {\n\t\t\tstingSteerAttempt?.fail();\n\t\t\tthis.#steerWaiters.splice", "Codex steer send failure");
    return part;
  });
  source = within(source, "\t#startHeartbeat(socket: Bun.WebSocket): void {", "\n\t#stopHeartbeat(): void {", "Codex physical ping", part => {
    part = one(part, "\t\t\tthis.#lastInboundAt = Date.now();", "\t\t\tthis.#lastInboundAt = Date.now();\n\t\t\tthis.#stingPingAttempt = undefined;", "Codex pong observation");
    part = one(part, "\t\t\t\tthis.#failQueue(new CodexWebSocketTransportError(`websocket pong timeout`), \"pong-timeout\");", "\t\t\t\tthis.#stingPingAttempt?.fail();\n\t\t\t\tthis.#failQueue(new CodexWebSocketTransportError(`websocket pong timeout`), \"pong-timeout\");", "Codex observed ping timeout");
    part = one(part, "\t\t\ttry {\n\t\t\t\tsocket.ping();", "\t\t\tconst stingPingAttempt = stingBeginAttempt(this.#stingRequestScope, \"control\", \"websocket\");\n\t\t\tthis.#stingPingAttempt = stingPingAttempt;\n\t\t\ttry {\n\t\t\t\tsocket.ping();", "Codex actual active-request ping");
    part = one(part, "\t\t\t} catch (error) {\n\t\t\t\tthis.#failQueue(", "\t\t\t} catch (error) {\n\t\t\t\tstingPingAttempt?.fail();\n\t\t\t\tthis.#failQueue(", "Codex ping write failure");
    return part;
  });
  return source;
}

function cursor(source: string): string {
  source = imports(source, "beginAttempt as stingBeginAttempt, currentAttemptScope as stingCurrentAttemptScope, bindAttemptFetch as stingBindAttemptFetch, observeAttemptFetch as stingObserveAttemptFetch, responseAttempt as stingResponseAttempt, type Attempt as StingAttempt, type AttemptKind as StingAttemptKind, type AttemptScope as StingAttemptScope");
  source = one(source, "function wrapHttp2RunTransport(request: http2.ClientHttp2Stream): CursorRunTransport {\n\treturn {", "function wrapHttp2RunTransport(request: http2.ClientHttp2Stream, stingScope: StingAttemptScope | undefined): CursorRunTransport {\n\tlet stingInitialFrame = true;\n\treturn {", "Cursor HTTP2 writer ownership");
  source = within(source, "function wrapHttp2RunTransport(", "\ninterface CursorHttp1RunTransportOptions", "Cursor HTTP2 writes", part => one(part, "\t\t\tif (!request.writableEnded) request.write(frame);", "\t\t\tif (!request.writableEnded) {\n\t\t\t\tconst stingControlAttempt = stingInitialFrame ? undefined : stingBeginAttempt(stingScope, \"control\", \"http2\");\n\t\t\t\tstingInitialFrame = false;\n\t\t\t\ttry { request.write(frame); } catch (error) { stingControlAttempt?.fail(); throw error; }\n\t\t\t}", "Cursor actual control frame write"));
  source = one(source, "interface CursorPendingAppend {\n\tseqno: bigint;", "interface CursorPendingAppend {\n\tstingKind: StingAttemptKind;\n\tseqno: bigint;", "Cursor append enqueue category");
  source = within(source, "function createHttp1RunTransport(options: CursorHttp1RunTransportOptions): CursorRunTransport {", "\nfunction isHttp2Unavailable(", "Cursor deferred HTTP1", part => {
    part = one(part, "\tconst fetchImpl = wrapFetchForProxy(globalThis.fetch, \"cursor\");", "\tconst stingScope = stingCurrentAttemptScope();\n\tconst fetchImpl = wrapFetchForProxy(stingObserveAttemptFetch(globalThis.fetch, undefined, stingScope), \"cursor\");\n\tconst stingGenerationFetch = stingBindAttemptFetch(fetchImpl, \"generation\", stingScope);\n\tconst stingControlFetch = stingBindAttemptFetch(fetchImpl, \"control\", stingScope);\n\tconst stingReaderFetch = stingBindAttemptFetch(fetchImpl, \"transport\", stingScope);\n\tlet stingInitialAppend = true;\n\tlet stingReaderAttempt: StingAttempt | undefined;", "Cursor actual bypass fetch ownership");
    part = one(part, "\t\tconst response = await fetchImpl(new URL(CURSOR_BIDI_APPEND_PATH, options.baseUrl), {", "\t\tconst response = await (append.stingKind === \"generation\" ? stingGenerationFetch : stingControlFetch)(new URL(CURSOR_BIDI_APPEND_PATH, options.baseUrl), {", "Cursor physical append classification");
    part = one(part, "\t\t\tconst response = await fetchImpl(new URL(CURSOR_RUN_SSE_PATH, options.baseUrl), {", "\t\t\tconst response = await stingReaderFetch(new URL(CURSOR_RUN_SSE_PATH, options.baseUrl), {", "Cursor RunSSE transport classification");
    part = one(part, "\t\t\tconst responseHeaders: http2.IncomingHttpHeaders = { \":status\": String(response.status) };", "\t\t\tstingReaderAttempt = stingResponseAttempt(response);\n\t\t\tconst responseHeaders: http2.IncomingHttpHeaders = { \":status\": String(response.status) };", "Cursor reader failure handle");
    part = one(part, "\t\t} catch (error) {\n\t\t\tif (!closed) fail(error);", "\t\t} catch (error) {\n\t\t\tif (!closed) { stingReaderAttempt?.fail(); fail(error); }", "Cursor observed read-stream failure");
    part = one(part, "\t\t\tpendingAppends.push({\n\t\t\t\tseqno: appendSeqno++,\n\t\t\t\tdata: readConnectFrameMessage(frame),\n\t\t\t});", "\t\t\tpendingAppends.push({\n\t\t\t\tstingKind: stingInitialAppend ? \"generation\" : \"control\",\n\t\t\t\tseqno: appendSeqno++,\n\t\t\t\tdata: readConnectFrameMessage(frame),\n\t\t\t});\n\t\t\tstingInitialAppend = false;", "Cursor append category captured at enqueue");
    return part;
  });
  source = within(source, "function streamCursorWithWireMode(", "\n/** Streams a Cursor Agent turn,", "Cursor logical dispatch", part => {
    part = one(part, "): AssistantMessageEventStream {\n\tconst stream = new AssistantMessageEventStream();", "): AssistantMessageEventStream {\n\tconst stingScope = stingCurrentAttemptScope();\n\tconst stream = new AssistantMessageEventStream();", "Cursor scope captured at logical enqueue");
    part = one(part, "\t\tlet h2Client: http2.ClientHttp2Session | null = null;", "\t\tlet stingHandshakeAttempt: StingAttempt | undefined;\n\t\tlet stingGenerationAttempt: StingAttempt | undefined;\n\t\tlet stingH2Connected = false;\n\t\tlet h2Client: http2.ClientHttp2Session | null = null;", "Cursor dispatched H2 handles");
    part = one(part, "\t\t\t\t\th2Completion.reject(error ?? endStreamError);", "\t\t\t\t\tstingGenerationAttempt?.fail();\n\t\t\t\t\th2Completion.reject(error ?? endStreamError);", "Cursor observed terminal H2 failure");
    part = one(part, "\t\t\t\th2Completion.reject(\n\t\t\t\t\tnew AIError.ProviderResponseError", "\t\t\t\tstingGenerationAttempt?.fail();\n\t\t\t\th2Completion.reject(\n\t\t\t\t\tnew AIError.ProviderResponseError", "Cursor observed H2 truncation");
    part = one(part, "\t\t\t\t\tclient = http2.connect(baseUrl, {", "\t\t\t\t\tstingHandshakeAttempt = stingBeginAttempt(stingScope, \"transport\", \"http2\");\n\t\t\t\t\tclient = http2.connect(baseUrl, {", "Cursor proxied H2 connect dispatch");
    part = one(part, "\t\t\t\t\tclient = http2.connect(baseUrl);", "\t\t\t\t\tstingHandshakeAttempt = stingBeginAttempt(stingScope, \"transport\", \"http2\");\n\t\t\t\t\tclient = http2.connect(baseUrl);", "Cursor direct H2 connect dispatch");
    part = one(part, "\t\t\t\tclient.on(\"error\", error => settleH2(mapH2TransportError(error, baseUrl)));\n\t\t\t\trunTransport = wrapHttp2RunTransport(client.request(requestHeaders));", "\t\t\t\tclient.once(\"connect\", () => { stingH2Connected = true; });\n\t\t\t\tclient.on(\"error\", error => {\n\t\t\t\t\tif (!stingH2Connected) stingHandshakeAttempt?.fail();\n\t\t\t\t\tsettleH2(mapH2TransportError(error, baseUrl));\n\t\t\t\t});\n\t\t\t\tstingGenerationAttempt = stingBeginAttempt(stingScope, \"generation\", \"http2\");\n\t\t\t\trunTransport = wrapHttp2RunTransport(client.request(requestHeaders), stingScope);", "Cursor actual H2 request dispatch");
    part = one(part, "\t\t\trunTransport.onResponse(headers => {", "\t\t\trunTransport.onResponse(headers => {\n\t\t\t\tconst stingStatus = Number(headers[\":status\"]);\n\t\t\t\tif (stingStatus < 200 || stingStatus >= 300) stingGenerationAttempt?.fail();", "Cursor observed H2 HTTP rejection");
    part = one(part, "\t\t} catch (caughtError) {\n\t\t\tlet error = caughtError;", "\t\t} catch (caughtError) {\n\t\t\tif (!h2Settled) stingGenerationAttempt?.fail();\n\t\t\tif (!stingH2Connected) stingHandshakeAttempt?.fail();\n\t\t\tlet error = caughtError;", "Cursor failure before protocol fallback");
    return part;
  });
  return source;
}

function gitlabWorkflow(source: string): string {
  source = imports(source, "beginAttempt as stingBeginAttempt, currentAttemptScope as stingCurrentAttemptScope, bindAttemptFetch as stingBindAttemptFetch, type Attempt as StingAttempt");
  source = one(source, "const GITLAB_DUO_WORKFLOW_CLIENT_TYPE = \"node-websocket\";", "const GITLAB_DUO_WORKFLOW_CLIENT_TYPE = \"node-websocket\";\nconst stingGitLabHandshakes = new WeakMap<GitLabDuoWorkflowWebSocketLike, { attempt?: StingAttempt; opened: boolean }>();", "GitLab weak socket handshake ownership");
  source = one(source, "\tconst fetchImpl = options.fetch ?? fetch;", "\tconst fetchImpl = stingBindAttemptFetch(options.fetch ?? fetch, \"control\");", "GitLab REST setup/control source category");
  source = one(source, "export interface GitLabDuoWorkflowStreamState {\n\tstream:", "export interface GitLabDuoWorkflowStreamState {\n\tstingWireAttempt?: StingAttempt;\n\tstream:", "GitLab bounded live wire failure handle");
  source = one(source, "\t\t\t\t\t\tvoid stopGitLabDuoWorkflow(fetchImpl, baseUrl, apiKey, stopWorkflowId);", "\t\t\t\t\t\tvoid stopGitLabDuoWorkflow(stingBindAttemptFetch(options.fetch ?? fetch, \"control\"), baseUrl, apiKey, stopWorkflowId);", "GitLab session disposal scope captured at disposal enqueue");
  source = one(source, "\tif (status === \"FAILED\" || status === \"STOPPED\") {", "\tif (status === \"FAILED\" || status === \"STOPPED\") {\n\t\tstate.stingWireAttempt?.fail();", "GitLab wire failure recorded before terminal projection");
  source = one(source, "\treturn factory(url, { headers });", "\tconst stingHandshakeAttempt = stingBeginAttempt(stingCurrentAttemptScope(), \"transport\", \"websocket\");\n\ttry {\n\t\tconst socket = factory(url, { headers });\n\t\tstingGitLabHandshakes.set(socket, { attempt: stingHandshakeAttempt, opened: false });\n\t\treturn socket;\n\t} catch (error) { stingHandshakeAttempt?.fail(); throw error; }", "GitLab actual socket factory dispatch");
  source = within(source, "export function runGitLabDuoWorkflowSocket(", "\ntype GitLabDuoWorkflowMessageResult", "GitLab request-bound socket callbacks", part => {
    part = one(part, "\tconst { promise, resolve, reject } = Promise.withResolvers<GitLabDuoWorkflowSocketResult>();", "\tconst stingScope = stingCurrentAttemptScope();\n\tconst stingHandshake = stingGitLabHandshakes.get(ws);\n\tlet stingWireAttempt: StingAttempt | undefined;\n\tlet stingLocalClose = false;\n\tconst { promise, resolve, reject } = Promise.withResolvers<GitLabDuoWorkflowSocketResult>();", "GitLab logical socket enqueue scope");
    part = one(part, "\t\tif (settled) return;\n\t\tsettled = true;", "\t\tif (settled) return;\n\t\tif (error || result === \"timeout\") {\n\t\t\tstingWireAttempt?.fail();\n\t\t\tif (stingHandshake && !stingHandshake.opened) stingHandshake.attempt?.fail();\n\t\t}\n\t\tsettled = true;", "GitLab observed socket error/abort/timeout");
    part = one(part, "\tconst close = (): void => {\n\t\ttry {", "\tconst close = (): void => {\n\t\tstingLocalClose = true;\n\t\ttry {", "GitLab distinguishing local socket close");
    part = one(part, "\t): boolean => {\n\t\tif (result === \"pause\") {", "\t): boolean => {\n\t\tif (result === \"retryable_error\" || result === \"step_limit\" ||\n\t\t\t(result === \"terminal\" && state.output.stopReason === \"error\")) stingWireAttempt?.fail();\n\t\tif (result === \"pause\") {", "GitLab observed FAILED workflow dispatch");
    part = one(part, "\tws.onclose = event => {", "\tws.onclose = event => {\n\t\tif (stingHandshake && !stingHandshake.opened) stingHandshake.attempt?.fail();\n\t\tif (!stingLocalClose && !state.lastApprovalStatus) stingWireAttempt?.fail();", "GitLab observed remote socket closure");
    part = one(part, "\t\t\tws.send(JSON.stringify(response));", "\t\t\tconst stingPayload = JSON.stringify(response);\n\t\t\tstingWireAttempt = stingBeginAttempt(stingScope, \"control\", \"websocket\");\n\t\t\tstate.stingWireAttempt = stingWireAttempt;\n\t\t\ttry { ws.send(stingPayload); } catch (error) { stingWireAttempt?.fail(); throw error; }", "GitLab actual reused-socket action-response send");
    part = one(part, "\t\tws.onopen = () => {", "\t\tws.onopen = () => {\n\t\t\tif (stingHandshake) stingHandshake.opened = true;", "GitLab observed handshake success");
    part = one(part, "\t\t\tws.send(JSON.stringify({ startRequest: startPayload }));", "\t\t\tconst stingPayload = JSON.stringify({ startRequest: startPayload });\n\t\t\tstingWireAttempt = stingBeginAttempt(stingScope, \"generation\", \"websocket\");\n\t\t\tstate.stingWireAttempt = stingWireAttempt;\n\t\t\ttry { ws.send(stingPayload); } catch (error) { stingWireAttempt?.fail(); throw error; }", "GitLab actual workflow start send");
    return part;
  });
  return source;
}

function devin(source: string): string {
  source = imports(source, "bindAttemptFetch as stingBindAttemptFetch");
  source = one(source, "): Promise<DevinAuthAttempt> {", "): Promise<DevinAuthAttempt> {\n\tfetchImpl = stingBindAttemptFetch(fetchImpl, \"control\");", "Devin auth source category");
  return one(source, "): Promise<ModelAssignment> {", "): Promise<ModelAssignment> {\n\tfetchImpl = stingBindAttemptFetch(fetchImpl, \"control\");", "Devin assignment source category");
}

function apple(source: string): string {
  source = imports(source, "beginAttempt as stingBeginAttempt, currentAttemptScope as stingCurrentAttemptScope");
  source = within(source, "async function* generate(request: GenerateRequest, signal: AbortSignal | undefined): AsyncGenerator<BridgeEvent> {", "\n/** Streams one turn", "Apple native dispatch", part => {
    part = one(part, "\tconst handle = appleFmGenerate(JSON.stringify(request), (error, event) => {", "\tconst stingPayload = JSON.stringify(request);\n\tconst stingAttempt = stingBeginAttempt(stingCurrentAttemptScope(), \"generation\", \"native\");\n\tlet handle: number;\n\ttry { handle = appleFmGenerate(stingPayload, (error, event) => {\n\t\tif (error) stingAttempt?.fail();", "Apple actual generation bridge invocation");
    part = one(part, "\t\twake?.();\n\t});", "\t\twake?.();\n\t}); } catch (error) { stingAttempt?.fail(); throw error; }", "Apple observed bridge invocation failure");
    part = one(part, "\t\tif (!finished) appleFmCancel(handle);", "\t\tif (!finished) {\n\t\t\tif (signal?.aborted) stingAttempt?.fail();\n\t\t\tappleFmCancel(handle);\n\t\t}", "Apple observed cancellation of dispatched work");
    part = one(part, "\t\t\tif (event.type === \"done\" || event.type === \"error\") finished = true;", "\t\t\tif (event.type === \"error\") stingAttempt?.fail();\n\t\t\tif (event.type === \"done\" || event.type === \"error\") finished = true;", "Apple observed native error event");
    return part;
  });
  return source;
}

function cowork(source: string): string {
  source = imports(source, "beginAttempt as stingBeginAttempt, currentAttemptScope as stingCurrentAttemptScope, currentAttemptKind as stingCurrentAttemptKind, currentHttpAttempt as stingCurrentHttpAttempt, type Attempt as StingAttempt");
  source = one(source, "import type { IncomingMessage } from \"node:http\";", "import type { ClientRequest, IncomingMessage } from \"node:http\";", "Cowork named request contract");
  source = one(source, "\tsignal: AbortSignal | undefined,\n): ReadableStream<Uint8Array> {", "\tsignal: AbortSignal | undefined,\n\tstingAttempt: StingAttempt | undefined,\n): ReadableStream<Uint8Array> {", "Cowork existing reader observation handle");
  source = within(source, "function withFetchParityErrors(", "\nfunction createResponse(", "Cowork existing body error boundary", part => one(part, "\t\t\t} catch (error) {", "\t\t\t} catch (error) {\n\t\t\t\tstingAttempt?.fail();", "Cowork observed body-reader failure without adding an error listener"));
  source = one(source, "function createResponse(message: IncomingMessage, method: string, signal: AbortSignal | undefined): Response {", "function createResponse(message: IncomingMessage, method: string, signal: AbortSignal | undefined, stingAttempt: StingAttempt | undefined): Response {", "Cowork response reader ownership");
  source = one(source, "withFetchParityErrors(stream.Readable.toWeb(decodedResponseStream(message)), signal)", "withFetchParityErrors(stream.Readable.toWeb(decodedResponseStream(message)), signal, stingAttempt)", "Cowork original body reader ownership");
  return within(source, "async function sendCoworkRequest(", "\n/**\n * Sends Cowork-profiled", "Cowork physical HTTPS", part => {
    part = one(part, "\tconst result = Promise.withResolvers<Response>();", "\tconst result = Promise.withResolvers<Response>();\n\tlet stingAttempt: StingAttempt | undefined;", "Cowork request-local observation handle");
    part = one(part, "\tconst abort = (): void => {", "\tconst abort = (): void => {\n\t\tstingAttempt?.fail();", "Cowork observed request abort");
    part = one(part, "\tconst request = https.request(", "\tstingAttempt = stingCurrentHttpAttempt() ?? stingBeginAttempt(stingCurrentAttemptScope(), stingCurrentAttemptKind(url, init), \"http\");\n\tlet request: ClientRequest;\n\ttry { request = https.request(", "Cowork actual HTTPS dispatch");
    part = one(part, "\t\tmessage => {\n\t\t\tmessage.once(\"close\", release);", "\t\tmessage => {\n\t\t\tmessage.once(\"aborted\", () => stingAttempt?.fail());\n\t\t\tmessage.once(\"close\", release);", "Cowork actual response abortion observation");
    part = one(part, "\t\t\tconst status = message.statusCode ?? 0;", "\t\t\tconst status = message.statusCode ?? 0;\n\t\t\tif (status < 200 || status >= 300) stingAttempt?.fail();", "Cowork actual HTTP failure status");
    part = one(part, "\t\t\t} catch (error) {\n\t\t\t\tmessage.destroy();", "\t\t\t} catch (error) {\n\t\t\t\tstingAttempt?.fail();\n\t\t\t\tmessage.destroy();", "Cowork actual response construction failure");
    part = one(part, "result.resolve(createResponse(message, method, signal));", "result.resolve(createResponse(message, method, signal, stingAttempt));", "Cowork actual body-reader handle binding");
    part = one(part, "\t);\n\trequest.once(\"error\", error => {", "\t); } catch (error) { stingAttempt?.fail(); throw error; }\n\trequest.once(\"error\", error => {\n\t\tstingAttempt?.fail();", "Cowork actual request failure");
    return one(part, "\trequest.end(body);", "\ttry { request.end(body); } catch (error) { stingAttempt?.fail(); throw error; }", "Cowork actual HTTPS body dispatch failure");
  });
}

function proxy(source: string): string {
  source = imports(source, "beginAttempt as stingBeginAttempt, currentAttemptScope as stingCurrentAttemptScope, type Attempt as StingAttempt");
  return within(source, "export async function connectProxiedSocket(", "\n}", "Proxy physical negotiation", part => {
    part = one(part, "\tlet settled = false;", "\tlet settled = false;\n\tconst stingScope = stingCurrentAttemptScope();\n\tlet stingDialAttempt: StingAttempt | undefined;\n\tlet stingConnectAttempt: StingAttempt | undefined;\n\tlet stingTunnelAttempt: StingAttempt | undefined;\n\tlet stingDialReady = false;\n\tlet stingConnectReady = false;\n\tlet stingTunnelReady = false;", "Proxy request ownership and active negotiations");
    part = one(part, "\t\tif (settled) return;\n\t\tsettled = true;\n\t\tcleanup();\n\t\tdestroyInProgress();", "\t\tif (settled) return;\n\t\tif (!stingDialReady) stingDialAttempt?.fail();\n\t\tif (!stingConnectReady) stingConnectAttempt?.fail();\n\t\tif (!stingTunnelReady) stingTunnelAttempt?.fail();\n\t\tsettled = true;\n\t\tcleanup();\n\t\tdestroyInProgress();", "Proxy observed negotiation failure");
    part = one(part, "\t\tresolveOnce(tunnelSocket);", "\t\tstingTunnelReady = true;\n\t\tresolveOnce(tunnelSocket);", "Proxy actual TLS negotiation success");
    part = one(part, "\t\tconst tlsOptions = options?.tls;\n\t\tconst newTunnelSocket: tls.TLSSocket = tls.connect({", "\t\tstingConnectReady = true;\n\t\tconst tlsOptions = options?.tls;\n\t\tstingTunnelAttempt = stingBeginAttempt(stingScope, \"transport\", \"proxy\");\n\t\tlet newTunnelSocket: tls.TLSSocket;\n\t\ttry { newTunnelSocket = tls.connect({", "Proxy actual target TLS negotiation");
    part = one(part, "\t\t\tALPNProtocols: tlsOptions?.ALPNProtocols ?? [\"h2\"],\n\t\t});", "\t\t\tALPNProtocols: tlsOptions?.ALPNProtocols ?? [\"h2\"],\n\t\t}); } catch (error) { stingTunnelAttempt?.fail(); throw error; }", "Proxy synchronous target TLS failure");
    part = one(part, "\tconst onProxyReady = (): void => {\n\t\tif (!rawSocket) return;", "\tconst onProxyReady = (): void => {\n\t\tif (!rawSocket) return;\n\t\tstingDialReady = true;", "Proxy observed dial success");
    part = one(part, "\t\trawSocket.write(connectReq);", "\t\tstingConnectAttempt = stingBeginAttempt(stingScope, \"transport\", \"proxy\");\n\t\ttry { rawSocket.write(connectReq); } catch (error) { stingConnectAttempt?.fail(); throw error; }", "Proxy actual CONNECT write");
    part = one(part, "\tconst rawSocket = useProxySsl", "\tstingDialAttempt = stingBeginAttempt(stingScope, \"transport\", \"proxy\");\n\tlet rawSocket: net.Socket | tls.TLSSocket;\n\ttry { rawSocket = useProxySsl", "Proxy actual TCP/TLS dial");
    return one(part, "\t\t\t\tport: proxyPort,\n\t\t\t});\n\trawSocket.once(\"error\", onRawError);", "\t\t\t\tport: proxyPort,\n\t\t\t}); } catch (error) { stingDialAttempt?.fail(); throw error; }\n\trawSocket.once(\"error\", onRawError);", "Proxy synchronous dial failure");
  });
}

/** Hash the untouched original, but anchor against current so retry/terminal/opaque transforms compose. */
export function applyAttemptPatches(file: string, original: string, current: string): string {
  const normalized = file.replaceAll("\\", "/");
  const patch = ATTEMPT_PATCHES.find(candidate => normalized === candidate.file || normalized.endsWith(`/${candidate.file}`));
  if (!patch) return current;
  const hash = createHash("sha256").update(original).digest("hex");
  if (hash !== patch.originalSha256) throw new Error(`Pinned attempt source changed: ${patch.file}; review ${patch.purpose}`);
  switch (patch.file) {
    case "packages/ai/src/providers/openai-codex-responses.ts": return codex(current);
    case "packages/ai/src/providers/cursor.ts": return cursor(current);
    case "packages/ai/src/providers/gitlab-duo-workflow.ts": return gitlabWorkflow(current);
    case "packages/ai/src/providers/devin.ts": return devin(current);
    case "packages/ai/src/providers/apple-foundation-models.ts": return apple(current);
    case "packages/ai/src/providers/cowork-fetch.ts": return cowork(current);
    case "packages/ai/src/utils/proxy.ts": return proxy(current);
    case "packages/ai/src/providers/gitlab-duo.ts":
      return one(imports(current, "bindAttemptFetch as stingBindAttemptFetch"), "): Promise<DirectAccessToken> {", "): Promise<DirectAccessToken> {\n\tfetchImpl = stingBindAttemptFetch(fetchImpl, \"control\");", "GitLab direct-access control source category");
    case "packages/ai/src/providers/openai-responses.ts": {
      const source = one(imports(current, "bindAttemptFetch as stingBindAttemptFetch"), "\tconst deadline = Date.now() + OPENAI_RESPONSES_RESUME_DEADLINE_MS;", "\tconst stingRecoveryFetch = stingBindAttemptFetch(args.fetchImpl, \"control\");\n\tconst deadline = Date.now() + OPENAI_RESPONSES_RESUME_DEADLINE_MS;", "Responses recovery scope");
      return one(source, "\t\t\tconst response = await args.fetchImpl(args.url, {", "\t\t\tconst response = await stingRecoveryFetch(args.url, {", "Responses actual recovery GET classification");
    }
    case "packages/ai/src/providers/google-gemini-cli.ts":
      return one(imports(current, "bindAttemptFetch as stingBindAttemptFetch"), "\t\t\tif (isAntigravity) await ensureAntigravityVersion(options?.fetch ?? fetch, options?.signal);", "\t\t\tif (isAntigravity) await ensureAntigravityVersion(stingBindAttemptFetch(options?.fetch ?? fetch, \"control\"), options?.signal);", "Antigravity setup control source category");
  }
  throw new Error("Missing pinned attempt patch transform");
}
