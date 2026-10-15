import type { AuthStorage, AuthStorageOptions, AuthCredential } from "@oh-my-pi/pi-ai/auth-storage";
import { isDefinitiveOAuthFailure } from "@oh-my-pi/pi-ai/error/auth-classify";
import { raceSignal } from "@oh-my-pi/pi-ai/auth/abort";

export interface CredentialDescription {
  provider: string; kind: "oauth" | "api_key"; credential_id: number; source: string;
  account_id: string; email: string; org_id: string; org_name: string; expires_ms: number; authorized_at_ms: number;
}
export interface ResolvedCredential extends CredentialDescription { token: string; project_id?: string; enterprise_url?: string; api_endpoint?: string }
export interface ResolveRequest { provider: string; all?: boolean; session?: string; forceRefresh?: boolean; rejectedToken?: string }
export interface ResolveContext { storage: AuthStorage; broker: boolean; refresh?: AuthStorageOptions["refreshOAuthCredential"]; signal: AbortSignal }

export function credentialSource(storage: AuthStorage, provider: string, id: number, credential?: AuthCredential): string {
  if (credential && "stingImportSource" in credential) {
    if (credential.stingImportSource === "claude") return "claude-code";
    if (credential.stingImportSource === "codex") return "codex";
    if (credential.stingImportSource === "sting") return `sting#${"stingLegacyIndex" in credential && typeof credential.stingLegacyIndex === "number" ? credential.stingLegacyIndex : id}`;
  }
  const source = storage.keys.source(provider);
  return source?.kind === "env" ? `env:${source.envVar ?? provider}` : `${source?.kind ?? "credential"}:${provider}#${id}`;
}
export function safeAccount(storage: AuthStorage, provider: string, id: number, credential: AuthCredential): CredentialDescription {
  return { provider, kind: credential.type, credential_id: id, source: credentialSource(storage, provider, id, credential), account_id: credential.type === "oauth" ? credential.accountId ?? "" : "", email: credential.type === "oauth" ? credential.email ?? "" : "", org_id: credential.type === "oauth" ? credential.orgId ?? "" : "", org_name: credential.type === "oauth" ? credential.orgName ?? "" : "", expires_ms: credential.type === "oauth" ? credential.expires : 0, authorized_at_ms: credential.type === "oauth" ? credential.authorizedAt ?? 0 : 0 };
}

export function safeResolutionError(storage: AuthStorage | undefined, error: unknown, knownRefresh: Iterable<string> = []): string {
  let message = error instanceof Error ? error.message : String(error);
  const secrets = new Set(knownRefresh);
  for (const row of storage?.credentials.list() ?? []) {
    if (row.credential.type !== "oauth") continue;
    if (row.credential.refresh) secrets.add(row.credential.refresh);
    if ("refreshToken" in row.credential && typeof row.credential.refreshToken === "string") secrets.add(row.credential.refreshToken);
    if ("refresh_token" in row.credential && typeof row.credential.refresh_token === "string") secrets.add(row.credential.refresh_token);
  }
  for (const secret of secrets) {
    if (!secret) continue;
    message = message.replaceAll(secret, "[REDACTED]");
    const escaped = JSON.stringify(secret).slice(1, -1);
    if (escaped !== secret) message = message.replaceAll(escaped, "[REDACTED]");
  }
  return message;
}

/** Shared by the CLI and private local RPC; every token comes from live AuthStorage. */
export async function resolveCredentials(context: ResolveContext, request: ResolveRequest): Promise<ResolvedCredential[]> {
  const auth = context.storage;
  const target = request.provider === "codex" ? "openai-codex" : request.provider === "claude" ? "anthropic" : request.provider;
  if (!target || target !== target.trim() || /[\u0000-\u001f/]/.test(target)) throw new Error("Invalid provider identifier");
  const targets = target === "openai" ? ["openai", "openai-codex"] : [target];
  const results: ResolvedCredential[] = [];
  const rejected = request.rejectedToken;
  for (const id of targets) {
    context.signal.throwIfAborted();
    for (const row of auth.credentials.list(id)) {
      if (row.credential.type !== "oauth" || !(rejected !== undefined ? row.credential.access === rejected : request.forceRefresh)) continue;
      if (context.broker) {
        const updated = await auth.oauth.refresh(row.id, context.signal, { reuseRecentMint: false });
        if (rejected !== undefined && updated.credential.type === "oauth" && updated.credential.access === rejected) throw new Error("Broker refresh returned the rejected access token");
      } else {
        const refresh = context.refresh;
        if (!refresh) throw new Error("Local refresh engine was not initialized");
        const updated = await auth.oauth.refreshStored(id, {
          credentialId: row.id, observedCredential: row.credential, credentialFromRow: current => current,
          forceRefresh: true, signal: context.signal,
          refresh(current, signal) {
            const combined = AbortSignal.any([context.signal, signal]);
            return raceSignal(refresh(id, row.id, current, combined, rejected === undefined ? undefined : "auth-recovery"), combined, "OAuth token refresh aborted by caller");
          },
          isDefinitiveFailure: error => isDefinitiveOAuthFailure(String(error)),
        });
        if (!updated.credential) throw new Error("Credential could not be refreshed");
        if (rejected !== undefined && updated.credential.access === rejected) throw new Error("Refresh returned the rejected access token");
      }
    }
    if (request.all) {
      const oauth = await auth.oauth.accessAll(id, { signal: context.signal });
      for (const access of oauth) if (access.ok && access.accessToken) {
        const row = auth.credentials.list(id).find(row => row.id === access.credentialId);
        if (row) results.push({ ...safeAccount(auth, id, row.id, row.credential), token: access.accessToken, project_id: access.projectId, enterprise_url: access.enterpriseUrl, api_endpoint: access.apiEndpoint });
      }
      for (const row of auth.credentials.list(id)) if (row.credential.type === "api_key") results.push({ ...safeAccount(auth, id, row.id, row.credential), token: row.credential.key });
      const source = auth.keys.source(id);
      if (source && (source.kind === "env" || source.kind === "runtime" || source.kind === "config")) {
        const token = await auth.keys.get(id, request.session, { signal: context.signal });
        if (token) results.unshift({ provider: id, kind: "api_key", token, source: source.kind === "env" ? `env:${source.envVar ?? id}` : source.kind, account_id: "", credential_id: 0, expires_ms: 0, authorized_at_ms: 0, email: "", org_id: "", org_name: "" });
      }
    } else {
      const access = await auth.oauth.access(id, request.session, { signal: context.signal });
      if (access) {
        const row = auth.credentials.list(id).find(row => row.id === access.credentialId);
        if (row) results.push({ ...safeAccount(auth, id, row.id, row.credential), token: access.accessToken, project_id: access.projectId, enterprise_url: access.enterpriseUrl, api_endpoint: access.apiEndpoint });
      } else {
        const resolved = await auth.keys.getWithCredential(id, request.session, { signal: context.signal });
        if (resolved?.apiKey) results.push({ provider: id, kind: "api_key", token: resolved.apiKey, source: credentialSource(auth, id, resolved.credentialId ?? 0), account_id: "", credential_id: resolved.credentialId ?? 0, expires_ms: 0, authorized_at_ms: 0, email: "", org_id: "", org_name: "" });
      }
      if (results.length) break;
    }
  }
  return results;
}
