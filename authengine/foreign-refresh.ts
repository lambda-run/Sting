import { open, readFile, rename, stat, unlink } from "node:fs/promises";
import { dirname } from "node:path";
import { Database } from "bun:sqlite";
import { createHash } from "node:crypto";
import { getOAuthProvider, refreshOAuthToken } from "@oh-my-pi/pi-ai/registry/oauth";
import type { OAuthProvider, OAuthCredentials } from "@oh-my-pi/pi-ai/registry/oauth/types";
import type { AuthStorageOptions, OAuthCredential } from "@oh-my-pi/pi-ai/auth-storage";
import { claims, number, object, optionalText, text } from "./json";
import type { ObjectJson } from "./json";

interface ForeignSnapshot { bytes: Buffer; document: ObjectJson; entry: ObjectJson; credential: OAuthCredentials; mode: number; source: string; path: string }
async function snapshot(current: OAuthCredential): Promise<ForeignSnapshot | undefined> {
  if (!("stingImportSource" in current) || !("stingImportPath" in current) || typeof current.stingImportSource !== "string" || typeof current.stingImportPath !== "string") return undefined;
  const source = current.stingImportSource;
  const path = current.stingImportPath;
  const bytes = await readFile(path);
  const document = object(JSON.parse(bytes.toString("utf8")), path);
  const mode = (await stat(path)).mode & 0o777;
  let entry: ObjectJson;
  let access: string;
  let refresh: string;
  let expires: number;
  if (source === "claude") {
    entry = object(document.claudeAiOauth);
    access = text(entry.accessToken); refresh = text(entry.refreshToken, ""); expires = number(entry.expiresAt, 0);
  } else if (source === "codex") {
    entry = object(document.tokens);
    access = text(entry.access_token); refresh = text(entry.refresh_token, ""); expires = number(claims(access).exp, 0) * 1000;
  } else if (source === "sting") {
    const candidates = Object.values(document).flatMap(value => Array.isArray(value) ? value : [value]);
    const selected = candidates.find(value => {
      if (!value || typeof value !== "object" || Array.isArray(value)) return false;
      return value.refresh === current.refresh || (current.accountId && (value.account_id === current.accountId || value.accountId === current.accountId)) || (current.email && value.email === current.email);
    });
    if (!selected) return undefined;
    entry = object(selected);
    access = text(entry.access); refresh = text(entry.refresh, ""); expires = number(entry.expires, 0);
  } else throw new Error(`Unknown trusted foreign source ${source}`);
  return { bytes, document, entry, mode, source, path, credential: { access, refresh, expires, accountId: optionalText(entry.accountId ?? entry.account_id) ?? current.accountId, email: optionalText(entry.email) ?? current.email, orgId: current.orgId, orgName: current.orgName, authorizedAt: current.authorizedAt } };
}

/** Runs inside upstream's durable refresh lease; no second OAuth implementation. */
export function foreignAwareRefresh(storePath: string): NonNullable<AuthStorageOptions["refreshOAuthCredential"]> {
  return async (provider, _id, current, signal) => {
    const before = await snapshot(current);
    let effective: OAuthCredentials = current;
    if (before && before.credential.refresh !== current.refresh) {
      // The owning foreign CLI already rotated: adopt it before sending any old grant.
      effective = before.credential;
      if (effective.expires > Date.now() + 60_000) return effective;
    }
    const custom = getOAuthProvider(provider);
    const refreshed = custom?.refreshToken ? await custom.refreshToken(effective, signal) : await refreshOAuthToken(provider as OAuthProvider, effective, signal);
    if (!before || refreshed.refresh === effective.refresh && refreshed.access === effective.access) return refreshed;
    signal?.throwIfAborted();
    const latest = await snapshot(current);
    if (!latest || latest.credential.refresh !== effective.refresh || latest.credential.access !== effective.access) return refreshed;
    if (latest.source === "claude") {
      latest.entry.accessToken = refreshed.access; latest.entry.refreshToken = refreshed.refresh; latest.entry.expiresAt = refreshed.expires;
    } else if (latest.source === "codex") {
      latest.entry.access_token = refreshed.access; latest.entry.refresh_token = refreshed.refresh;
      if (refreshed.accountId) latest.entry.account_id = refreshed.accountId;
      latest.document.last_refresh = new Date().toISOString();
    } else {
      latest.entry.access = refreshed.access; latest.entry.refresh = refreshed.refresh; latest.entry.expires = refreshed.expires;
      if (refreshed.accountId) latest.entry.account_id = refreshed.accountId;
      if (refreshed.email) latest.entry.email = refreshed.email;
    }
    const replacement = Buffer.from(`${JSON.stringify(latest.document, null, 2)}\n`);
    const temp = `${latest.path}.sting-${process.pid}-${crypto.randomUUID()}`;
    try {
      const file = await open(temp, "wx", latest.mode);
      try { await file.writeFile(replacement); await file.chmod(latest.mode); await file.sync(); } finally { await file.close(); }
      // Conditional replacement: do not clobber any foreign writer's newer document.
      const observed = await readFile(latest.path);
      if (!observed.equals(latest.bytes)) return refreshed;
      await rename(temp, latest.path);
      const directory = await open(dirname(latest.path), "r");
      try { await directory.sync(); } finally { await directory.close(); }
      const ledger = new Database(storePath);
      try {
        ledger.exec("PRAGMA busy_timeout=10000");
        ledger.query("UPDATE sting_auth_imports SET digest=?, imported_ms=? WHERE path=?").run(createHash("sha256").update(replacement).digest("hex"), Date.now(), latest.path);
      } finally { ledger.close(); }
    } finally {
      await unlink(temp).catch(error => { if (!(error instanceof Error && "code" in error && error.code === "ENOENT")) throw error; });
    }
    return refreshed;
  };
}
