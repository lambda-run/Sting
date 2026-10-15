import { Database } from "bun:sqlite";
import { createHash } from "node:crypto";
import { readFile } from "node:fs/promises";
import { homedir } from "node:os";
import { join } from "node:path";
import type { AuthStorage, AuthCredential, OAuthCredential } from "@oh-my-pi/pi-ai/auth-storage";
import { claims, number, object, optionalText, text } from "./json";
import type { ObjectJson } from "./json";

export interface ImportSource { source: string; file: string; optional?: boolean }
export function legacySources(): ImportSource[] {
  const config = process.env.XDG_CONFIG_HOME || join(homedir(), ".config");
  return [
    { source: "sting", file: join(config, "sting/auth.json"), optional: true },
    { source: "claude", file: join(process.env.CLAUDE_CONFIG_DIR || join(homedir(), ".claude"), ".credentials.json"), optional: true },
    { source: "codex", file: join(process.env.CODEX_HOME || join(homedir(), ".codex"), "auth.json"), optional: true },
  ];
}
export async function importSources(storage: AuthStorage, storePath: string, sources: ImportSource[]): Promise<number> {
  const ledger = new Database(storePath);
  ledger.exec("PRAGMA busy_timeout=10000; CREATE TABLE IF NOT EXISTS sting_auth_imports(path TEXT PRIMARY KEY, digest TEXT NOT NULL, imported_ms INTEGER NOT NULL)");
  let imported = 0;
  try {
    for (const source of sources) {
      let bytes: Buffer;
      try { bytes = await readFile(source.file); }
      catch (error) { if (source.optional && error instanceof Error && "code" in error && error.code === "ENOENT") continue; throw error; }
      const digest = createHash("sha256").update(bytes).digest("hex");
      const prior = ledger.query<{ digest: string }, [string]>("SELECT digest FROM sting_auth_imports WHERE path=?").get(source.file);
      if (prior?.digest === digest) continue;
      const doc = object(JSON.parse(bytes.toString("utf8")), source.file);
      const rows: { provider: string; credential: AuthCredential }[] = [];
      function oauth(provider: string, data: ObjectJson, access: string, refresh: string, expires: number) {
        if (!access) return;
        const jwt = claims(access);
        const auth = jwt["https://api.openai.com/auth"];
        const identity = auth && typeof auth === "object" && !Array.isArray(auth) ? auth : {};
        const credential: OAuthCredential & { stingImportSource: string; stingImportPath: string } = { ...data, type: "oauth", access, refresh, expires,
          accountId: optionalText(data.accountId ?? data.account_id ?? identity.chatgpt_account_id),
          email: optionalText(data.email ?? jwt.email), orgId: optionalText(data.orgId ?? data.org_id), orgName: optionalText(data.orgName ?? data.org_name),
          authorizedAt: typeof data.authorizedAt === "number" ? data.authorizedAt : typeof data.authorized_at_ms === "number" ? data.authorized_at_ms : undefined,
          stingImportSource: source.source, stingImportPath: source.file,
        };
        rows.push({ provider, credential });
      }
      if (source.source === "claude") {
        if (doc.claudeAiOauth) {
          const data = object(doc.claudeAiOauth);
          oauth("anthropic", data, text(data.accessToken, ""), text(data.refreshToken, ""), number(data.expiresAt, 0));
        }
      } else if (source.source === "codex") {
        if (doc.tokens) {
          const data = object(doc.tokens);
          const token = text(data.access_token, "");
          const id = claims(text(data.id_token, ""));
          const auth = id["https://api.openai.com/auth"];
          if (!data.account_id && auth && typeof auth === "object" && !Array.isArray(auth)) data.account_id = auth.chatgpt_account_id ?? "";
          oauth("openai-codex", data, token, text(data.refresh_token, ""), number(claims(token).exp, 0) * 1000);
        } else if (typeof doc.OPENAI_API_KEY === "string" && doc.OPENAI_API_KEY) rows.push({ provider: "openai", credential: { type: "api_key", key: doc.OPENAI_API_KEY } });
      } else if (source.source === "sting") {
        for (const [provider, values] of Object.entries(doc)) {
          for (const [index, value] of (Array.isArray(values) ? values : [values]).entries()) {
            if (!value || typeof value !== "object" || Array.isArray(value)) continue;
            const data = object(value);
            if (typeof data.access !== "string" && typeof data.key !== "string") continue;
            data.stingLegacyIndex = index;
            const kind = text(data.kind ?? data.type, "oauth");
            if (kind === "api_key") rows.push({ provider, credential: { type: "api_key", key: text(data.access ?? data.key) } });
            else oauth(provider === "openai" ? "openai-codex" : provider, data, text(data.access), text(data.refresh, ""), number(data.expires, 0));
          }
        }
      } else throw new Error(`Unknown import source ${source.source}`);
      for (const row of rows) { await storage.credentials.upsert(row.provider, row.credential); imported++; }
      ledger.query("INSERT INTO sting_auth_imports(path,digest,imported_ms) VALUES(?,?,?) ON CONFLICT(path) DO UPDATE SET digest=excluded.digest, imported_ms=excluded.imported_ms").run(source.file, digest, Date.now());
    }
  } finally { ledger.close(); }
  return imported;
}
