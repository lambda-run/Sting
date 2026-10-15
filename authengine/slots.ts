import { Database } from "bun:sqlite";
import { chmodSync } from "node:fs";

export interface RequestSlot { key: string; release(): void }
/** Cross-process admission keyed by the credential selected by upstream AuthStorage. */
export class RequestSlots {
  readonly #db: Database;
  readonly #limit: number;
  readonly #active = new Map<string, RequestSlot>();
  #closed = false;
  constructor(path: string, limit: number) {
    if (!Number.isSafeInteger(limit) || limit < 1) throw new Error("--per-account must be a positive integer");
    this.#limit = limit;
    this.#db = new Database(path);
    chmodSync(path, 0o600);
    this.#db.exec("PRAGMA busy_timeout=10000; PRAGMA journal_mode=WAL; CREATE TABLE IF NOT EXISTS sting_request_slots(credential_key TEXT NOT NULL,owner TEXT NOT NULL,expires_ms INTEGER NOT NULL,PRIMARY KEY(credential_key,owner)); CREATE INDEX IF NOT EXISTS sting_request_slots_expiry ON sting_request_slots(expires_ms)");
  }
  async acquire(key: string, signal: AbortSignal, onLost: () => void): Promise<RequestSlot> {
    const owner = crypto.randomUUID();
    const acquire = this.#db.transaction(() => {
      const now = Date.now();
      this.#db.query("DELETE FROM sting_request_slots WHERE expires_ms<=?").run(now);
      const count = this.#db.query<{ count: number }, [string]>("SELECT count(*) AS count FROM sting_request_slots WHERE credential_key=?").get(key)?.count ?? 0;
      if (count >= this.#limit) return false;
      this.#db.query("INSERT INTO sting_request_slots(credential_key,owner,expires_ms) VALUES(?,?,?)").run(key, owner, now + 30000);
      return true;
    });
    while (true) {
      signal.throwIfAborted();
      if (this.#closed) throw new Error("Request slot store closed");
      if (acquire.immediate()) break;
      await Bun.sleep(25);
    }
    let released = false;
    const timer = setInterval(() => {
      if (released || this.#closed) return;
      try {
        const result = this.#db.query("UPDATE sting_request_slots SET expires_ms=? WHERE credential_key=? AND owner=?").run(Date.now() + 30000, key, owner);
        if (!result.changes) onLost();
      } catch { onLost(); }
    }, 5000);
    const release = () => {
      if (released) return;
      released = true; clearInterval(timer); signal.removeEventListener("abort", release);
      this.#active.delete(owner);
      if (!this.#closed) this.#db.query("DELETE FROM sting_request_slots WHERE credential_key=? AND owner=?").run(key, owner);
    };
    const slot: RequestSlot = { key, release };
    this.#active.set(owner, slot);
    signal.addEventListener("abort", release, { once: true });
    if (signal.aborted) release();
    return slot;
  }
  close(): void {
    if (this.#closed) return;
    for (const slot of this.#active.values()) slot.release();
    this.#closed = true; this.#db.close();
  }
}
