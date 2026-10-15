import { AsyncLocalStorage } from "node:async_hooks";

export type AttemptKind = "generation" | "transport" | "control";
export type AttemptTransport = "http" | "websocket" | "http2" | "proxy" | "native";
export type AttemptSummary = { generation: number; transport: number; control: number; failed: number };
export interface Attempt { fail(): void }

/** Client dispatches, not model invocations, token usage, or billing. No request data is retained. */
export class AttemptScope {
  #generation = 0;
  #transport = 0;
  #control = 0;
  #failed = 0;

  summary(): AttemptSummary {
    return { generation: this.#generation, transport: this.#transport, control: this.#control, failed: this.#failed };
  }

  begin(kind: AttemptKind, _transport: AttemptTransport): Attempt {
    if (kind === "generation") this.#generation++;
    else if (kind === "transport") this.#transport++;
    else this.#control++;
    let failed = false;
    return { fail: () => { if (!failed) { failed = true; this.#failed++; } } };
  }
}

const scopes = new AsyncLocalStorage<AttemptScope | undefined>();
const kinds = new AsyncLocalStorage<AttemptKind | undefined>();
export function createAttemptScope(): AttemptScope { return new AttemptScope(); }
export function currentAttemptScope(): AttemptScope | undefined { return scopes.getStore(); }
export function withAttemptScope<T>(scope: AttemptScope | undefined, fn: () => T): T {
  // A reused socket's creation context must not leak its old HTTP phase into a new logical request.
  return scopes.run(scope, () => kinds.run(undefined, fn));
}
export function withAttemptKind<T>(kind: AttemptKind, fn: () => T): T { return kinds.run(kind, fn); }
export function beginAttempt(scope: AttemptScope | undefined, kind: AttemptKind, transport: AttemptTransport): Attempt | undefined {
  return scope?.begin(kind, transport);
}

type FetchInput = string | URL | Request;
export type AttemptFetch = ((input: FetchInput, init?: RequestInit) => Promise<Response>) & {
  preconnect?: typeof fetch.preconnect;
};

/**
 * Audited HTTP categories at the pinned upstream:
 * - POST inference requests default to generation (including retained credential/semantic replays).
 * - GET/HEAD are recovery reads or discovery/setup, never another generation submission.
 * - Devin GetUserJwt/AssignModel and GitLab workflow REST/direct-access are source-bound control.
 * - Cursor RunSSE opens the reader (transport); its first BidiAppend submits generation;
 *   subsequent queued appends carry heartbeat/tool/KV/control replies.
 * The kind is carried by source callsites, not guessed from URL substrings or request bodies.
 */
export function currentAttemptKind(input?: FetchInput, init?: RequestInit): AttemptKind {
  const explicit = kinds.getStore();
  if (explicit !== undefined) return explicit;
  if (input === undefined && init === undefined) return "generation";
  const method = (init?.method ?? (input instanceof Request ? input.method : "GET")).toUpperCase();
  return method === "GET" || method === "HEAD" ? "control" : "generation";
}

/** Captures ownership when the logical request enqueues work, including an explicitly absent scope. */
export function bindAttemptFetch<F extends AttemptFetch>(fetchImpl: F, kind: AttemptKind, scope?: AttemptScope): F {
  const owner = arguments.length >= 3 ? scope : currentAttemptScope();
  const bound: AttemptFetch = (input, init) => withAttemptScope(owner, () => withAttemptKind(kind, () => fetchImpl(input, init)));
  if (fetchImpl.preconnect) bound.preconnect = fetchImpl.preconnect;
  return bound as F;
}

interface ForwardedHttp {
  scope: AttemptScope | undefined;
  input: FetchInput | undefined;
  init: RequestInit | undefined;
  attempt: Attempt | undefined;
  active: boolean;
  forwarded: boolean;
}
const forwardingHttp = new AsyncLocalStorage<ForwardedHttp>();
const responseAttempts = new WeakMap<Response, Attempt>();
/** A body-reader boundary can record its own observed failure without wrapping the body. */
export function responseAttempt(response: Response): Attempt | undefined { return responseAttempts.get(response); }

/** Only the synchronous, identical forwarded call is already observed, not its async descendants. */
export function currentHttpAttempt(): Attempt | undefined {
  const forwarded = forwardingHttp.getStore();
  return forwarded?.active ? forwarded.attempt : undefined;
}

/**
 * Observes the actual fetch seam, without replacing its Response, body, headers, or errors.
 * Omitted scope is resolved per invocation (the root gateway); a third argument captures
 * request enqueue ownership (deferred Cursor work). Nested synchronous forwarding of the
 * identical input/init shares a handle once. The guard expires as soon as fetch returns
 * its promise, so later polls/retries/callbacks are independent physical dispatches.
 */
export function observeAttemptFetch<F extends AttemptFetch>(fetchImpl: F, kind?: AttemptKind, scope?: AttemptScope): F {
  const captured = arguments.length >= 3;
  const observed: AttemptFetch = (input, init) => {
    const owner = captured ? scope : currentAttemptScope();
    const parent = forwardingHttp.getStore();
    const sameForward = parent?.active && !parent.forwarded && parent.scope === owner && parent.input === input && parent.init === init;
    if (sameForward && parent) parent.forwarded = true;
    const attempt = sameForward ? parent?.attempt : beginAttempt(owner, kind ?? currentAttemptKind(input, init), "http");
    const forwarded: ForwardedHttp = { scope: owner, input, init, attempt, active: true, forwarded: false };
    let pending: Promise<Response>;
    try {
      pending = withAttemptScope(owner, () => forwardingHttp.run(forwarded, () => fetchImpl(input, init)));
    } catch (error) {
      attempt?.fail();
      return Promise.reject(error);
    } finally {
      forwarded.active = false;
      // Async descendants may retain the context; never retain URL/body/credential references there.
      forwarded.input = undefined;
      forwarded.init = undefined;
    }
    return pending.then(response => {
      if (!response.ok) attempt?.fail();
      if (attempt) responseAttempts.set(response, attempt);
      return response;
    }, error => {
      attempt?.fail();
      throw error;
    });
  };
  if (fetchImpl.preconnect) observed.preconnect = fetchImpl.preconnect;
  return observed as F;
}
