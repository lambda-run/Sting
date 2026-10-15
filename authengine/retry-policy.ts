import { createHash } from "node:crypto";

/**
 * Inference retry ownership for upstream dc37184de9de44a219ddbcb3bf693b1f428d2d45.
 * These are build-time corrections, not replacement providers or an auth policy.
 * Only the five inference fetchWithRetry callers are capped; pi-utils, catalog,
 * login, usage, AuthStorage, auth-retry and gateway dispatch remain untouched.
 *
 * Finite built-in API coverage (16):
 * - openai-completions, openrouter: shared HTTP + replay-safe provider-error gate.
 * - azure-openai-responses: shared HTTP + replay-safe provider-error gate.
 * - openai-responses: shared HTTP + decoded transient-stream budget.
 * - openai-codex-responses: SSE HTTP + generic provider-stream gate ONLY.
 * - anthropic-messages: bottom generic provider/envelope budget; SDK already 0.
 * - bedrock-converse-stream, google-gemini-cli, ollama-chat: inference HTTP caps.
 * - cursor-agent: generic checkpoint-resume budget (not transport negotiation).
 * - gitlab-duo-agent: generic FAILED and idle-timeout fresh-workflow retries.
 * - factory-droid-agent: delegates OpenAI/Responses/Anthropic to the above;
 *   its Gemini route already has a single direct fetch.
 * - google-generative-ai, google-vertex: already single direct inference fetch.
 * - devin-agent: already single chat fetch; assignment/auth setup is separate.
 * - apple-foundation-models: already one native generation bridge invocation.
 * Judgment chat's oneshot wrapper is capped independently of parse corrections.
 *
 * Preserved, not claimed to be one wire request: real 401 refresh / eligible 429
 * credential rotation; empty/thinking-loop/parse correction; strict/reasoning,
 * prefix/signature/version/fast-mode repairs; slow-lane and fallback-credit
 * recovery; Responses stale-chain/ZDR repair and stored-result GET polling;
 * Codex stale-chain, zstd, access-program, steering, whitespace-tool recovery,
 * WS negotiation/reconnect/fallback/compaction; Cursor HTTP2/RunSSE and model-ID
 * negotiation; Gemini/Antigravity endpoint failover and Vertex regional/global
 * fallback; GitLab approval, step-limit and stalled-tool-boundary continuation.
 * Existing abort, replay/commit, checkpoint and side-effect guards are retained.
 * Retained recovery dispatches require the parent's non-fetch attempt ledger.
 */

type Replacement = readonly [anchor: string, replacement: string];
interface InferenceRetryPatch {
  readonly file: string;
  readonly originalSha256: string;
  readonly purpose: string;
  readonly replacements: readonly Replacement[];
}

const patches: readonly InferenceRetryPatch[] = [
  {
    file: "packages/ai/src/utils/openai-http.ts",
    originalSha256: "ce20fa99ffa019df49a9680f8291d07f2b2b0050b0e7475cc369396dd4eb3e39",
    purpose: "One HTTP send per OpenAI/Azure inference attempt; retain original HTTP errors and semantic repair callers",
    replacements: [
      [
        " * - Retries: `fetchWithRetry` (Retry-After/quota-hint aware; 5xx/408/429 and\n *   transient network errors). Default 6 total attempts — parity with the\n *   SDK's former `maxRetries: 5`.",
        " * - Inference HTTP: one fetchWithRetry attempt. Native owns generic retries;\n *   original HTTP status/body/headers remain available to auth and recovery.",
      ],
      [
        "/**\n * Total attempts (initial + retries). Parity with the removed SDK clients'\n * `maxRetries: 5`, i.e. 6 requests. Callers arming a first-event watchdog\n * stay bounded: the watchdog aborts the request `signal`, which\n * `fetchWithRetry` races on every attempt and every backoff sleep, so\n * transient 408/429/5xx retries can never extend the caller's deadline.\n */\nconst DEFAULT_MAX_ATTEMPTS = 6;\n\n",
        "",
      ],
      [
        "/**\n * LiteLLM (and compatible proxies) shed over-concurrency requests *before* the\n * upstream call with an immediate HTTP 429 marked `rate_limit_type:\n * max_parallel_requests` — as a response header and/or a structured body field.\n * This is an admission failure, not an upstream rate/quota limit: the request\n * never reached a model. Retrying it inside the transport (honoring the proxy's\n * `Retry-After`, up to {@link DEFAULT_MAX_ATTEMPTS} times) duplicates — worse,\n * at 60s per sleep instead of 5s — the concurrency backoff and model fallback\n * that `TurnRecovery` already owns, stalling one turn for up to ~300s\n * (issue #8854). {@link isConcurrencyAdmissionRejection} lets the transport\n * surface it on the first attempt so session recovery runs promptly. Genuine\n * RPM/quota 429s carry no such marker and keep honoring `Retry-After`.\n */",
        "/** Distinguish proxy concurrency admission from quota; native owns generic retry/backoff. */",
      ],
      ["\t\tmaxAttempts: DEFAULT_MAX_ATTEMPTS,", "\t\tmaxAttempts: 1, // Native owns generic inference retries, including fetch exceptions."],
    ],
  },
  {
    file: "packages/ai/src/utils/empty-completion-retry.ts",
    originalSha256: "708ff97b526c683ab2e189dabc129febd80f30ab89c301c4ba5487d4b05478bc",
    purpose: "Disable shared generic provider-error replay while preserving empty-result retry and terminal event forwarding",
    replacements: [
      [
        "\t\t\t\tproviderErrorRetries < (policy.maxProviderErrorRetries ?? 0) &&",
        "\t\t\t\tproviderErrorRetries < 0 /* Native owns generic inference retries. */ &&",
      ],
      [
        " * valid provider result. Transient-error retries use the shared provider error\n * classifier and are separately bounded by the caller's policy.",
        " * valid provider result. Generic provider-error replay is disabled by the\n * native inference retry policy, independently of the caller's empty policy.",
      ],
    ],
  },
  {
    file: "packages/ai/src/providers/openai-codex-responses.ts",
    originalSha256: "63f575c2010893b01f4993ea43abe28f469ce2e2f4e1f9a763746091427bcac7",
    purpose: "One SSE HTTP send and no generic provider-error replay; keep CODEX_MAX_RETRIES for stale-chain and WS recovery",
    replacements: [
      [
        "function resolveCodexSseMaxAttempts(value: number | undefined): number {\n\tif (value === undefined) return CODEX_MAX_RETRIES + 1;\n\tif (!Number.isFinite(value)) return 1;\n\treturn Math.max(1, Math.trunc(value));\n}\n",
        "",
      ],
      ["\t\t\t\toptions?.codexSseMaxAttempts,\n", ""],
      ["\tcodexSseMaxAttempts: number | undefined,\n", ""],
      [
        "\t\t\tmaxAttempts: resolveCodexSseMaxAttempts(codexSseMaxAttempts),",
        "\t\t\tmaxAttempts: 1, // Native owns generic inference retries; zstd repair still uses send().",
      ],
      [
        "\t\t\t!this.runtime.canSafelyReplayWebsocketOverSse ||\n\t\t\tthis.runtime.providerRetryAttempt >= CODEX_MAX_RETRIES ||\n\t\t\tthis.options?.signal?.aborted",
        "\t\t\t!this.runtime.canSafelyReplayWebsocketOverSse ||\n\t\t\tthis.runtime.providerRetryAttempt >= 0 /* Native owns generic provider-error retries only. */ ||\n\t\t\tthis.options?.signal?.aborted",
      ],
    ],
  },
  {
    file: "packages/ai/src/providers/amazon-bedrock.ts",
    originalSha256: "81fd8d2335791c57d73bbd8229d072434286b15b33db8cf376e08c7a08a24100",
    purpose: "One signed inference HTTP send; retain stale credential invalidation and thinking-prefix repair",
    replacements: [
      [
        "\t\t\t\t\treturn await fetchWithRetry(url, {\n\t\t\t\t\t\tmethod: \"POST\",",
        "\t\t\t\t\treturn await fetchWithRetry(url, {\n\t\t\t\t\t\tmaxAttempts: 1, // Native owns generic inference retries.\n\t\t\t\t\t\tmethod: \"POST\",",
      ],
    ],
  },
  {
    file: "packages/ai/src/providers/google-gemini-cli.ts",
    originalSha256: "ad932c5906f57f862b919f003244b18ac63a6b7f6116f4f076cdd1faf6a500d7",
    purpose: "One HTTP send per Gemini CLI endpoint attempt; retain Antigravity endpoint mode/failover and empty-result recovery",
    replacements: [
      ["const MAX_RETRIES = 3;\n", ""],
      [
        "\t\t\t\t\t\t\tmaxAttempts: isLastEndpoint ? MAX_RETRIES + 1 : 1,",
        "\t\t\t\t\t\t\tmaxAttempts: 1, // Native owns generic retries; endpoint failover remains separate.",
      ],
    ],
  },
  {
    file: "packages/ai/src/providers/ollama.ts",
    originalSha256: "e46b296e8f6bb8c270415a92609798337b9c89373e561edd956cfd91c91c60cd",
    purpose: "One Ollama chat HTTP send, not a catalog/discovery fetch cap; retain empty-result recovery",
    replacements: [
      [
        "\t\t\t\tresponse = await fetchWithRetry(`${baseUrl}/api/chat`, {\n\t\t\t\t\tmethod: \"POST\",",
        "\t\t\t\tresponse = await fetchWithRetry(`${baseUrl}/api/chat`, {\n\t\t\t\t\tmaxAttempts: 1, // Native owns generic inference retries.\n\t\t\t\t\tmethod: \"POST\",",
      ],
    ],
  },
  {
    file: "packages/ai/src/providers/anthropic.ts",
    originalSha256: "67667945dfe4e86007d71ea85c6d88ee1da7594606a1f9eb2f0378867c9231bc",
    purpose: "Zero only the bottom generic provider/envelope budget, not earlier protocol, slow-mode or fallback-credit recovery",
    replacements: [
      ["const PROVIDER_MAX_RETRIES = 10;", "const PROVIDER_MAX_RETRIES = 0; // Native owns generic inference retries; protocol branches precede this gate."],
    ],
  },
  {
    file: "packages/ai/src/providers/openai-responses.ts",
    originalSha256: "70a75c113040a096d7701792d8041c73c878b37791ec16a70a9652e2a92d8e25",
    purpose: "Zero transient decoded-stream replay budget; retain GET stored-result adoption, semantic repairs and event forwarding",
    replacements: [
      ["const OPENAI_RESPONSES_MAX_TRANSIENT_STREAM_RETRIES = 1;", "const OPENAI_RESPONSES_MAX_TRANSIENT_STREAM_RETRIES = 0; // Native owns generic inference retries."],
    ],
  },
  {
    file: "packages/ai/src/providers/cursor.ts",
    originalSha256: "5ed8a56e33cd2488a15fe856e0f83642b9b486e35e7139938fddd2e27b7fe8fe",
    purpose: "Zero generic checkpoint retries; retain HTTP2/RunSSE negotiation, model discovery and in-flight side-effect draining",
    replacements: [
      ["const CURSOR_MAX_STREAM_RETRIES = 5;", "const CURSOR_MAX_STREAM_RETRIES = 0; // Native owns generic inference retries, not wire/model negotiation."],
    ],
  },
  {
    file: "packages/ai/src/providers/gitlab-duo-workflow.ts",
    originalSha256: "4423bf48c93c1d09e42b110c060d6fcd0c3a0554085f227d8a93b966eec314b1",
    purpose: "Disable generic FAILED and idle-timeout restarts; preserve original terminal emission, workflow cleanup and semantic continuation",
    replacements: [
      [
        "/**\n * How many times a single stream may restart on a FRESH workflow after the server\n * returns its de-identified catch-all FAILED (transient upstream fault wrapper).\n * Kept low because, unlike the step limit, a generic failure that repeats is more\n * likely deterministic; one bounded retry covers the common transient case without\n * looping on quota.\n */\nconst GITLAB_DUO_WORKFLOW_MAX_GENERIC_ERROR_RETRIES = 1;",
        "/** Native owns generic FAILED retries; semantic workflow continuation is separate. */\nconst GITLAB_DUO_WORKFLOW_MAX_GENERIC_ERROR_RETRIES = 0;",
      ],
      ["\tlet timeoutReconnected = false;\n", ""],
      [
        "\t\t\t// A silent half-open socket (no frame within the idle window) leaves the\n\t\t\t// remote workflow stuck. Same-id reconnect is NOT recoverable on an inline\n\t\t\t// flow: a second connection re-compiles the flow from the live `flowConfig`\n\t\t\t// and the LangGraph checkpoint replay rejects the rebuilt graph topology\n\t\t\t// (server-side FAILED, agent never runs — verified live). So recover the\n\t\t\t// same way step_limit does: stop the dead workflow and create a FRESH one\n\t\t\t// (status CREATED → START branch, no checkpoint replay), then reopen the\n\t\t\t// socket. The accumulated conversation replays through the goal transcript.\n\t\t\t// Bounded to a single retry so a persistently dead endpoint can't loop on quota.\n\t\t\tif (lastSocketResult === \"timeout\" && !timeoutReconnected) {\n\t\t\t\ttimeoutReconnected = true;\n\t\t\t\ttraceGitLabDuoWorkflow(\"websocket.idle_restart\", { workflowId });\n\t\t\t\tawait stopGitLabDuoWorkflow(fetchImpl, baseUrl, apiKey, workflowId);\n\t\t\t\tworkflowId = await createGitLabDuoWorkflow(\n\t\t\t\t\tfetchImpl,\n\t\t\t\t\tbaseUrl,\n\t\t\t\t\tapiKey,\n\t\t\t\t\tcreateNamespaceId,\n\t\t\t\t\tgoal,\n\t\t\t\t\trestProjectId,\n\t\t\t\t\tworkflowDefinition,\n\t\t\t\t\toptions.signal,\n\t\t\t\t);\n\t\t\t\tstartPayload = { ...startPayload, workflowID: workflowId };\n\t\t\t\tcontinue;\n\t\t\t}\n",
        "\t\t\t// Native owns idle-timeout retries; retain terminal finalization and remote workflow cleanup.\n",
      ],
      [
        "\t\t\t// (a new id resets the step budget — unlike the timeout case, resending on\n\t\t\t// the same id would not), then reopen the socket. The conversation so far",
        "\t\t\t// (a new id resets the step budget; resending on the same id would not),\n\t\t\t// then reopen the socket. The conversation so far",
      ],
      [
        "\t\t// `\"timeout\"` (idle deadline, retry already exhausted), or `\"stalled\"` (the",
        "\t\t// `\"timeout\"` (idle deadline, native owns retry), or `\"stalled\"` (the",
      ],
    ],
  },
  {
    file: "packages/ai/src/judgment/chat.ts",
    originalSha256: "852b49be1b132063ee2d52b3f2ab99cc61d99e0ca36a58a42cb96c4afff3f037",
    purpose: "One generic oneshot attempt for judgment chat; preserve parseRetries: 2 and forced-tool parse corrections",
    replacements: [
      [
        "/** Chat completions with reasoning disabled, temperature 0, and transient-failure retry. */",
        "/** Chat completions with reasoning disabled and temperature 0; native owns transient retries. */",
      ],
      [
        "\t\t\t\t{ signal: judge.signal, provider: model.provider },",
        "\t\t\t\t{ signal: judge.signal, provider: model.provider, maxAttempts: 1 },",
      ],
    ],
  },
];

/** Build provenance intentionally excludes executable replacement details. */
export const INFERENCE_RETRY_PATCHES = patches.map(({ file, originalSha256, purpose }) => ({
  file,
  originalSha256,
  purpose,
}));

/**
 * Validate unmodified upstream bytes, then patch current bytes so terminal-item,
 * opaque-content and attempt-observation transforms can compose. Unknown files
 * pass through; a targeted file with a drifted/duplicate anchor fails closed.
 */
export function applyInferenceRetryPolicy(file: string, original: string, current: string): string {
  const patch = patches.find(candidate => file === candidate.file || file.endsWith(`/${candidate.file}`));
  if (!patch) return current;
  const actual = createHash("sha256").update(original).digest("hex");
  if (actual !== patch.originalSha256) {
    throw new Error(`Pinned inference retry source changed: ${patch.file}; expected ${patch.originalSha256}, got ${actual}`);
  }
  for (const [anchor, replacement] of patch.replacements) {
    const index = current.indexOf(anchor);
    if (index < 0 || current.indexOf(anchor, index + 1) >= 0) {
      throw new Error(`Pinned inference retry anchor missing or ambiguous in ${patch.file}: ${JSON.stringify(anchor)}`);
    }
    current = current.slice(0, index) + replacement + current.slice(index + anchor.length);
  }
  return current;
}
