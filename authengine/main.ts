import { AuthStorage, SqliteAuthCredentialStore } from "@oh-my-pi/pi-ai/auth-storage";
import type { AuthStorageOptions } from "@oh-my-pi/pi-ai/auth-storage";
import { PROVIDER_REGISTRY } from "@oh-my-pi/pi-ai/registry/registry";
import { authPolicyFor } from "@oh-my-pi/pi-catalog/compat/auth";
import { getBundledModel, getBundledModels, getBundledProviders } from "@oh-my-pi/pi-catalog/models";
import { getOAuthProviders, registerOAuthProvider } from "@oh-my-pi/pi-ai/registry/oauth";
import { registerCustomApi } from "@oh-my-pi/pi-ai/api-registry";
import { createAuthGatewayRouter } from "@oh-my-pi/pi-ai/auth-gateway/server";
import { AuthBrokerClient } from "@oh-my-pi/pi-ai/auth-broker/client";
import { RemoteAuthCredentialStore } from "@oh-my-pi/pi-ai/auth-broker/remote-store";
import type { Api, Model } from "@oh-my-pi/pi-ai/types";
import type { UsageProvider } from "@oh-my-pi/pi-ai/usage";
import { defaultUsageProvider } from "@oh-my-pi/pi-ai/usage/registry";
import { createHash, timingSafeEqual } from "node:crypto";
import { chmod, mkdir, readFile } from "node:fs/promises";
import { homedir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { pathToFileURL } from "node:url";
import { AsyncLocalStorage } from "node:async_hooks";
import { array, number, object, optionalText, text } from "./json";
import type { ObjectJson } from "./json";
import { importSources, legacySources } from "./imports";
import type { ImportSource } from "./imports";
import { browserSession, prompt } from "./interaction";
import { stingStream } from "./sting";
import { foreignAwareRefresh } from "./foreign-refresh";
import { remoteAuthCli } from "./bridge";
import { RequestSlots } from "./slots";
import type { RequestSlot } from "./slots";
import { gateUpstreamHeaders, upstreamAcceptance } from "./upstream-acceptance";
import type { UpstreamAcceptance } from "./upstream-acceptance";
import { credentialSource, safeAccount, safeResolutionError, resolveCredentials } from "./resolution";
import { runResolveServer } from "./resolve-server";
import { trackRefreshLeases } from "./refresh-lifecycle";
import type { RefreshLeaseLifecycle } from "./refresh-lifecycle";
import { createAttemptScope, withAttemptScope, observeAttemptFetch } from "./attempts";
import type { AttemptScope } from "./attempts";
import { Reason, register as registerCleanup } from "@oh-my-pi/pi-utils/postmortem";
interface GatewaySelection { provider?: string; credentialId?: number; slot?: RequestSlot; abort: AbortController; signal: AbortSignal; acceptance: UpstreamAcceptance; attempts: AttemptScope }

const args = process.argv.slice(2);
const booleanFlags: Record<string, true> = { json: true, all: true, headless: true, "force-refresh": true, "stdio-lifetime": true, stdio: true, help: true };
// Explicit endpoint overrides keep private/local deployments on the upstream engine.
const upstreamFetch = globalThis.fetch;
const endpointOverrides: Record<string, string | undefined> = {
  "https://api.anthropic.com/v1/oauth/token": process.env.STING_ANTHROPIC_TOKEN_URL,
  "https://auth.openai.com/oauth/token": process.env.STING_OPENAI_TOKEN_URL,
};
globalThis.fetch = Object.assign((input: Parameters<typeof fetch>[0], init?: Parameters<typeof fetch>[1]) => {
  const original = input instanceof Request ? input.url : String(input);
  const replacement = endpointOverrides[original];
  return upstreamFetch(replacement ? (input instanceof Request ? new Request(replacement, input) : replacement) : input, init);
}, { preconnect: upstreamFetch.preconnect });
const valueFlags: Record<string, true> = { store: true, config: true, broker: true, session: true, account: true, listen: true, origin: true, "token-env": true, "secret-env": true, "rejected-token-env": true, source: true, file: true, "per-account": true };
const options: Record<string, string> = {};
const positionals: string[] = [];
const baseArguments: string[] = [];
for (let i = 0; i < args.length; i++) {
  const arg = args[i];
  if (!arg.startsWith("--")) { positionals.push(arg); continue; }
  const flag = arg.slice(2);
  if (booleanFlags[flag]) options[flag] = "1";
  else if (flag === "base" && args[i + 1] !== undefined) baseArguments.push(args[++i]);
  else if (valueFlags[flag] && args[i + 1] !== undefined && !args[i + 1].startsWith("--")) options[flag] = args[++i];
  else { console.error(`Unknown flag or missing value: ${arg}`); process.exit(2); }
}
const command = positionals[0] ?? "help";
const providerArgument = positionals[1];
const provider = providerArgument === "codex" ? "openai-codex" : providerArgument === "claude" ? "anthropic" : providerArgument;
const configPath = options.config || process.env.STING_AUTH_CONFIG;
let config: ObjectJson = {};
let storage: AuthStorage | undefined;
let refreshLifecycle: RefreshLeaseLifecycle | undefined;
let exitCode = 0;
const cancel = new AbortController();
const shutdownComplete = Promise.withResolvers<void>();
// pi-utils owns signal exit. Its cleanup pass must join this runtime's FIFO/lease cleanup.
const unregisterCleanup = registerCleanup("sting-auth:owned-runtime", reason => {
  if (reason === Reason.EXIT) return;
  cancel.abort();
  return shutdownComplete.promise;
}, { exitOnly: true });

function requireProvider(): string {
  if (!provider) throw new Error(`${command} requires PROVIDER`);
  return provider;
}
function emit(value: unknown) { process.stdout.write(`${JSON.stringify(value)}\n`); }

try {
  if (process.env.STING_AUTH_BRIDGE_URL && command !== "help" && !options.help) exitCode = await remoteAuthCli(args);
  else if (command === "help" || options.help) {
    console.log("sting-auth providers|login [PROVIDER]|logout PROVIDER [--all|--account ID]|accounts|resolve PROVIDER [--all] [--session ID]|usage|check [PROVIDER]|import --source claude|codex|sting --file PATH|serve --listen 127.0.0.1:0 [--token-env NAME] [--origin URL] [--stdio-lifetime] [--per-account N] [--base PROVIDER=URL ...]|resolve-server --stdio\nGlobal: --json --store SQLITE_PATH --config JSON_PATH --broker URL. Login: --headless --secret-env NAME. Resolve: --force-refresh --rejected-token-env NAME. Store defaults to $XDG_CONFIG_HOME/sting/auth.db; no refresh token is exported. resolve-server accepts bounded semantic NDJSON requests only over private owner-controlled pipes; it has no HTTP endpoint. Guest auth CLI uses explicit STING_AUTH_BRIDGE_URL/TOKEN and permits only semantic auth operations.");
  } else {
    if (configPath) config = object(JSON.parse(await readFile(configPath, "utf8")), "authentication config");
    const storePath = resolve(options.store || process.env.STING_AUTH_STORE || text(config.store, join(process.env.XDG_CONFIG_HOME || join(homedir(), ".config"), "sting/auth.db")));
    await mkdir(dirname(storePath), { recursive: true, mode: 0o700 });
    const configuredUsage = new Map<string, UsageProvider>();
    const authOptions: AuthStorageOptions = { usageProviderResolver: provider => configuredUsage.get(provider) ?? defaultUsageProvider(provider) };
    if (config.accountPolicies !== undefined) {
      authOptions.accountPolicies = array(config.accountPolicies).map(raw => {
        const row = object(raw); const account = object(row.account);
        return { provider: text(row.provider), account: { email: optionalText(account.email), accountId: optionalText(account.accountId), projectId: optionalText(account.projectId), orgId: optionalText(account.orgId) }, ...(row.priority === undefined ? {} : { priority: number(row.priority) }), ...(row.reservePct === undefined ? {} : { reservePct: number(row.reservePct) }) };
      });
    }
    if (config.defaultReservePct !== undefined) authOptions.defaultReservePct = number(config.defaultReservePct);
    const brokerUrl = options.broker || process.env.STING_AUTH_BROKER_URL || optionalText(config.brokerUrl);
    if (brokerUrl) {
      const token = process.env.STING_AUTH_BROKER_TOKEN;
      if (!token) throw new Error("STING_AUTH_BROKER_TOKEN is required for broker access");
      const client = new AuthBrokerClient({ url: brokerUrl, token });
      const snapshot = await client.fetchSnapshot();
      if (snapshot.status !== 200) throw new Error("Broker returned no credential snapshot");
      storage = new AuthStorage(new RemoteAuthCredentialStore({ client, initialSnapshot: snapshot.snapshot }), { ...authOptions, sourceLabel: `broker ${brokerUrl}` });
    } else {
      const store = await SqliteAuthCredentialStore.open(storePath);
      const lifecycle = trackRefreshLeases(store);
      refreshLifecycle = lifecycle;
      const refresh = foreignAwareRefresh(storePath);
      authOptions.refreshOAuthCredential = (provider, id, credential, signal, reason) => lifecycle.track(refresh(provider, id, credential, signal, reason));
      storage = new AuthStorage(store, authOptions);
      await chmod(storePath, 0o600);
    }
    const auth = storage;
    await auth.credentials.reload();
    if (config.configKeys !== undefined) for (const [id, value] of Object.entries(object(config.configKeys))) auth.keys.setConfig(id, text(value));
    if (config.runtimeKeys !== undefined) for (const [id, value] of Object.entries(object(config.runtimeKeys))) auth.keys.setRuntime(id, text(value));
    // User-selected trusted extension code runs in the helper, never the static browser frontend.
    if (config.extensions !== undefined) for (const extension of array(config.extensions)) {
      const modulePath = resolve(configPath ? dirname(configPath) : process.cwd(), text(extension));
      const module = await import(pathToFileURL(modulePath).href);
      if (typeof module.register !== "function") throw new Error(`Auth extension ${modulePath} must export register`);
      const implementationHash = Bun.hash(await readFile(modulePath)).toString(16);
      const setRuntimeProvider = auth.usage.setProvider.bind(auth.usage);
      // Bootstrap declarations are configuration, not a live implementation replacement.
      // Feeding them through the upstream resolver preserves its durable usage TTL.
      auth.usage.setProvider = (provider, usageProvider, apiKey) => {
        if (apiKey !== undefined) { setRuntimeProvider(provider, usageProvider, apiKey); return; }
        const cacheVersion = Number.parseInt(Bun.hash(`${implementationHash}:${usageProvider.cacheVersion ?? 0}`).toString(16).slice(0, 8), 16);
        configuredUsage.set(provider, {
          id: usageProvider.id, cacheVersion, fetchUsage: usageProvider.fetchUsage.bind(usageProvider),
          ...(usageProvider.parseRateLimitHeaders ? { parseRateLimitHeaders: usageProvider.parseRateLimitHeaders.bind(usageProvider) } : {}),
          ...(usageProvider.supports ? { supports: usageProvider.supports.bind(usageProvider) } : {}),
          validatesCredentials: usageProvider.validatesCredentials,
          retainLastGoodOnFailure: usageProvider.retainLastGoodOnFailure,
          failureBackoffMs: usageProvider.failureBackoffMs,
        });
      };
      try { await module.register({ storage: auth, registerOAuthProvider, registerCustomApi }); }
      finally { auth.usage.setProvider = setRuntimeProvider; }
    }
    const sources: ImportSource[] = [];
    if (process.env.STING_AUTH_IMPORT_LEGACY === "1") sources.push(...legacySources());
    if (config.imports !== undefined) for (const raw of array(config.imports)) { const item = object(raw); sources.push({ source: text(item.source), file: text(item.file), optional: item.optional === true }); }
    if (command === "import") {
      if (!options.source || !options.file) throw new Error("import requires --source and --file");
      sources.push({ source: options.source, file: options.file });
    }
    if (sources.length && !brokerUrl) {
      const count = await importSources(auth, storePath, sources);
      if (command === "import") emit({ imported: count });
    } else if (command === "import") throw new Error("Foreign import requires a local SQLite store; broker mutations use broker login");

    if (command === "resolve-server") {
      if (!options.stdio) throw new Error("resolve-server requires --stdio and private owner-controlled pipes");
      await runResolveServer({
        context: { storage: auth, broker: Boolean(brokerUrl), refresh: authOptions.refreshOAuthCredential, signal: cancel.signal },
        reload: async () => {
          if (sources.length && !brokerUrl) await importSources(auth, storePath, sources);
          await auth.credentials.revalidate();
        },
      });
    } else if (command === "providers") {
      const builtin = PROVIDER_REGISTRY.map(entry => ({ id: entry.id, name: entry.name, login_kind: authPolicyFor(entry.id)?.login?.kind ?? "ambient", login: Boolean(entry.login), available: entry.available ?? true, store_credentials_as: entry.storeCredentialsAs ?? entry.id, callback_port: entry.callbackPort ?? null, paste_code: entry.pasteCodeFlow ?? false }));
      const ids = new Set(builtin.map(entry => entry.id));
      emit([...builtin, ...getOAuthProviders().filter(entry => !ids.has(entry.id)).map(entry => ({ id: entry.id, name: entry.name, login_kind: "custom", login: true, available: entry.available, store_credentials_as: entry.storeCredentialsAs ?? entry.id }))]);
    } else if (command === "accounts") {
      emit(auth.credentials.list(provider).map(row => safeAccount(auth, row.provider, row.id, row.credential)));
    } else if (command === "login") {
      let loginProvider = provider;
      if (!loginProvider) {
        const choices = getOAuthProviders().filter(entry => entry.available);
        for (const [index, entry] of choices.entries()) console.error(`${index + 1}. ${entry.name} (${entry.id})`);
        const answer = (await prompt({ message: "Provider number or identifier:" }, cancel.signal)).trim();
        loginProvider = /^\d+$/.test(answer) ? choices[Number(answer) - 1]?.id : choices.find(entry => entry.id === answer)?.id;
        if (!loginProvider) throw new Error("Unknown provider selection");
      }
      const identity = await auth.oauth.login(loginProvider, {
        signal: cancel.signal,
        onAuth(info) {
          console.error(`${info.launchUrl ?? info.url}${info.instructions ? `\n${info.instructions}` : ""}`);
          if (!options.headless) {
            const opener = Bun.which("xdg-open");
            if (opener) { const child = Bun.spawn([opener, info.launchUrl ?? info.url], { stdout: "ignore", stderr: "ignore" }); child.unref(); }
          }
        },
        onProgress(message) { console.error(message); },
        onPrompt(question) { return prompt(question, cancel.signal, options["secret-env"]); },
        ...(options.headless ? { onManualCodeInput: (signal?: AbortSignal) => prompt({ message: "Paste authorization code or redirect URL:" }, signal ?? cancel.signal) } : {}),
        onBrowserSession: browserSession,
      });
      emit({ provider: loginProvider, ...(identity ?? { type: "none" }) });
    } else if (command === "logout") {
      const target = requireProvider();
      const targets = target === "openai" ? ["openai", "openai-codex"] : [target];
      let removed = 0;
      for (const id of targets) {
        const rows = auth.credentials.list(id);
        if (options.account) {
          const row = rows.find(row => String(row.id) === options.account || (row.credential.type === "oauth" && row.credential.accountId === options.account));
          if (row && await auth.credentials.removeById(id, row.id)) removed++;
        } else {
          if (!options.all && rows.length > 1) throw new Error("Multiple accounts: use --account ID or --all");
          await auth.credentials.remove(id); removed += rows.length;
        }
      }
      emit({ provider: target, removed });
    } else if (command === "resolve") {
      const rejectedToken = options["rejected-token-env"] ? process.env[options["rejected-token-env"]] : undefined;
      if (options["rejected-token-env"] && rejectedToken === undefined) throw new Error("Rejected-token environment variable is unset");
      const results = await resolveCredentials(
        { storage: auth, broker: Boolean(brokerUrl), refresh: authOptions.refreshOAuthCredential, signal: cancel.signal },
        { provider: requireProvider(), all: Boolean(options.all), session: options.session, forceRefresh: Boolean(options["force-refresh"]), rejectedToken },
      );
      emit(options.all ? results : results[0] ?? null);
      if (!results.length) exitCode = 3;
    } else if (command === "usage") {
      emit(await auth.usage.reports({ signal: cancel.signal }) ?? []);
    } else if (command === "check") {
      const result = await auth.health.check({ signal: cancel.signal, ...(provider ? { excludeProviders: new Set(auth.credentials.list().map(row => row.provider).filter(id => id !== provider)) } : {}) });
      emit(provider ? result.filter(row => row.provider === provider) : result);
    } else if (command === "serve") {
      const providerBases: Record<string, string> = {};
      if (config.providerBases !== undefined) for (const [id, value] of Object.entries(object(config.providerBases))) providerBases[id] = text(value);
      for (const entry of baseArguments) {
        const separator = entry.indexOf("=");
        if (separator < 1) throw new Error("--base requires PROVIDER=URL");
        const base = new URL(entry.slice(separator + 1));
        if (base.protocol !== "http:" && base.protocol !== "https:") throw new Error("Upstream bases require http(s)");
        providerBases[entry.slice(0, separator)] = base.href.replace(/\/$/, "");
      }
      const custom = new Map<string, Model<Api>>();
      if (config.models !== undefined) for (const raw of array(config.models)) {
        const row = object(raw);
        const api = text(row.api);
        const provider = text(row.provider);
        const base = getBundledModels(provider).find(model => model.api === api) ?? getBundledProviders().flatMap(id => getBundledModels(id)).find(model => model.api === api);
        const model = { ...base, ...row, id: text(row.id), provider, name: text(row.name, text(row.id)), api, baseUrl: text(row.baseUrl), contextWindow: number(row.contextWindow, base?.contextWindow ?? 128000), maxTokens: number(row.maxTokens, base?.maxTokens ?? 4096), reasoning: row.reasoning === undefined ? base?.reasoning ?? false : row.reasoning === true, input: row.input === undefined ? base?.input ?? ["text"] : array(row.input).map(value => text(value)), cost: row.cost === undefined ? base?.cost ?? { input: 0, output: 0, cacheRead: 0, cacheWrite: 0 } : object(row.cost) };
        // JSON boundary and core routing fields are validated above; optional metadata
        // is forwarded to the actual upstream API/custom extension that owns its schema.
        custom.set(`${model.provider}/${model.id}`, model as unknown as Model<Api>);
      }
      const resolveModel = (id: string): Model<Api> | undefined => {
        const explicit = custom.get(id);
        if (explicit) return providerBases[explicit.provider] ? { ...explicit, baseUrl: providerBases[explicit.provider] } : explicit;
        const slash = id.indexOf("/");
        if (slash < 1) return undefined;
        let provider = id.slice(0, slash); const modelId = id.slice(slash + 1);
        if (provider === "openai" && !auth.keys.source("openai") && auth.credentials.hasOAuth("openai-codex")) provider = "openai-codex";
        let model = getBundledModel(provider, modelId);
        if (!model && providerBases[provider] && (provider === "anthropic" || provider === "openai" || provider === "openai-codex")) {
          const template = getBundledModels(provider)[0];
          if (template) model = { ...template, id: modelId, name: modelId };
        }
        return model && providerBases[provider] ? { ...model, baseUrl: providerBases[provider] } : model;
      };
      const slots = new RequestSlots(`${storePath}.requests.db`, Number(options["per-account"] ?? 4));
      const selections = new AsyncLocalStorage<GatewaySelection>();
      const getWithCredential = auth.keys.getWithCredential.bind(auth.keys);
      auth.keys.getWithCredential = async (provider, session, options) => {
        const resolved = await getWithCredential(provider, session, options);
        const selected = selections.getStore();
        if (selected && resolved) {
          selected.provider = provider; selected.credentialId = resolved.credentialId;
          const identity = resolved.credentialId === undefined ? `key:${createHash("sha256").update(resolved.apiKey).digest("hex")}` : `row:${resolved.credentialId}`;
          const key = `${brokerUrl ?? "local"}:${provider}:${identity}`;
          if (selected.slot?.key !== key) {
            selected.slot?.release();
            selected.slot = await slots.acquire(key, selected.signal, () => selected.abort.abort(new Error("Account request slot ownership lost")));
          }
        }
        return resolved;
      };
      const router = createAuthGatewayRouter({
        storage: auth, resolveModel, listModels: () => [...getBundledProviders().flatMap(id => getBundledModels(id)), ...custom.values()],
        fetch: observeAttemptFetch(async (input, init) => {
          const response = await globalThis.fetch(input, init);
          if (response.ok) selections.getStore()?.acceptance.accept();
          return response;
        }),
      });
      const binding = new URL(`http://${options.listen ?? "127.0.0.1:0"}`);
      if (!["127.0.0.1", "localhost", "[::1]"].includes(binding.hostname)) throw new Error("Authentication gateway must bind loopback; use a trusted host reverse proxy for remote access");
      const tokenEnv = options["token-env"];
      const token = tokenEnv ? process.env[tokenEnv] : crypto.randomUUID() + crypto.randomUUID();
      if (!token || token.length < 24) throw new Error("Gateway capability must be at least 24 characters");
      const expected = Buffer.from(`Bearer ${token}`);
      const origin = options.origin;
      if (origin && new URL(origin).origin !== origin) throw new Error("--origin must be an exact serialized origin");
      const server = Bun.serve({ hostname: binding.hostname.replace(/^\[|\]$/g, ""), port: Number(binding.port || 80), idleTimeout: 255,
        async fetch(req, server) {
          const suppliedOrigin = req.headers.get("Origin");
          if (suppliedOrigin && suppliedOrigin !== origin) return new Response("Forbidden origin", { status: 403 });
          const headers = new Headers({ "Cache-Control": "no-store", "Vary": "Origin" });
          if (suppliedOrigin && suppliedOrigin === origin) { headers.set("Access-Control-Allow-Origin", suppliedOrigin); headers.set("Access-Control-Allow-Headers", "Authorization, Content-Type"); headers.set("Access-Control-Allow-Methods", "GET, POST, OPTIONS"); }
          if (req.method === "OPTIONS") return new Response(null, { status: 204, headers });
          const candidate = Buffer.from(req.headers.get("Authorization") ?? "");
          if (candidate.length !== expected.length || !timingSafeEqual(candidate, expected)) return new Response("Unauthorized", { status: 401, headers });
          const url = new URL(req.url);
          if (url.search || req.headers.get("x-api-key")) return new Response("Capabilities are accepted only in Authorization", { status: 400, headers });
          const requestAbort = new AbortController();
          req = new Request(req, { signal: AbortSignal.any([req.signal, requestAbort.signal, cancel.signal]) });
          const selected: GatewaySelection = { abort: requestAbort, signal: req.signal, acceptance: upstreamAcceptance(), attempts: createAttemptScope() };
          try {
            if (sources.length && !brokerUrl) await importSources(auth, storePath, sources);
            await auth.credentials.poll();
            const peer = server.requestIP(req)?.address ?? "loopback";
            const response = await withAttemptScope(selected.attempts, () => selections.run(selected, () => url.pathname === "/healthz" ? Promise.resolve(Response.json({ ok: true, upstream: "dc37184de9de44a219ddbcb3bf693b1f428d2d45" })) : url.pathname === "/v1/sting/stream" && req.method === "POST" ? stingStream(req, peer, router, resolveModel) : router.route(req, peer)));
            const gated = await gateUpstreamHeaders(response, selected.acceptance, req.signal);
            if (selected.provider) {
              const row = auth.credentials.list(selected.provider).find(row => row.id === selected.credentialId);
              headers.set("X-Sting-Provider", selected.provider);
              headers.set("X-Sting-Account", credentialSource(auth, selected.provider, selected.credentialId ?? 0, row?.credential));
            }
            for (const [key, value] of headers) response.headers.set(key, value);
            if (!gated) { selected.slot?.release(); return response; }
            const reader = gated.reader;
            let prefixIndex = 0;
            const body = new ReadableStream<Uint8Array>({
              async pull(controller) {
                try {
                  if (prefixIndex < gated.prefix.length) { controller.enqueue(gated.prefix[prefixIndex++]); return; }
                  const pending = gated.pending; gated.pending = undefined;
                  const result = await (pending ?? reader.read());
                  if (result.done) { selected.slot?.release(); controller.close(); }
                  else controller.enqueue(result.value);
                } catch (error) { selected.slot?.release(); controller.error(error); }
              },
              async cancel(reason) { requestAbort.abort(reason); try { await reader.cancel(reason); } finally { selected.slot?.release(); } },
            });
            return new Response(body, { status: response.status, statusText: response.statusText, headers: response.headers });
          } catch (error) {
            selected.slot?.release();
            return Response.json({ error: error instanceof Error ? error.message : String(error) }, { status: 400, headers });
          }
        },
      });
      emit({ url: `http://${server.hostname?.includes(":") ? `[${server.hostname}]` : server.hostname}:${server.port}`, ...(tokenEnv ? {} : { token }) });
      if (options["stdio-lifetime"]) { process.stdin.resume(); process.stdin.once("end", () => cancel.abort()); }
      const poll = setInterval(() => { void auth.credentials.poll().catch(error => console.error(`Credential reload: ${String(error)}`)); }, 1000);
      await new Promise<void>(resolve => { if (cancel.signal.aborted) resolve(); else cancel.signal.addEventListener("abort", () => resolve(), { once: true }); });
      clearInterval(poll);
      server.stop(true); router.close(); slots.close(); process.stdin.pause();
    } else if (command !== "import") throw new Error(`Unknown command ${command}`);
  }
} catch (error) {
  console.error(`sting-auth: ${safeResolutionError(storage, error)}`);
  exitCode = 1;
} finally {
  try { await refreshLifecycle?.drain(); }
  catch (error) { console.error(`sting-auth: ${safeResolutionError(storage, error)}`); exitCode = 1; }
  finally { storage?.close(); }
}
// Join the actual upstream signal cleanup before it calls exitProcess(143/130).
try {
  if (!process.stdout.destroyed && !process.stdout.writableFinished) {
    await new Promise<void>(resolve => {
      const failed = () => { exitCode = 1; done(); };
      const done = () => { process.stdout.off("error", failed); resolve(); };
      process.stdout.once("error", failed);
      try { process.stdout.end(done); } catch { failed(); }
    });
  }
  process.exitCode = exitCode;
} finally {
  shutdownComplete.resolve();
  unregisterCleanup();
}
