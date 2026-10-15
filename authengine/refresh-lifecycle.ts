import type { AuthCredentialStore, CredentialRefreshLeaseStore } from "@oh-my-pi/pi-ai/auth-storage";

export interface RefreshLeaseLifecycle { track<T>(operation: Promise<T>): Promise<T>; drain(): Promise<void> }
/** Observe the real store lease API; never replace refresh ownership or delete another owner's lease. */
export function trackRefreshLeases(store: AuthCredentialStore & CredentialRefreshLeaseStore): RefreshLeaseLifecycle {
  const owned = new Map<number, string>();
  const operations = new Set<Promise<unknown>>();
  const waiters = new Set<{ resolve(): void; reject(error: unknown): void }>();
  const acquire = store.tryAcquireCredentialRefreshLease.bind(store);
  const release = store.releaseCredentialRefreshLease.bind(store);
  let failure: unknown;
  function idle() {
    if (owned.size || operations.size) return;
    for (const waiter of waiters) { if (failure !== undefined) waiter.reject(failure); else waiter.resolve(); }
    waiters.clear();
  }
  store.tryAcquireCredentialRefreshLease = (id, owner, expires) => {
    const acquired = acquire(id, owner, expires);
    if (acquired) owned.set(id, owner);
    return acquired;
  };
  store.releaseCredentialRefreshLease = (id, owner) => {
    try { release(id, owner); }
    catch (error) { failure = error; throw error; }
    finally {
      if (owned.get(id) === owner) owned.delete(id);
      idle();
    }
  };
  return {
    track<T>(operation: Promise<T>): Promise<T> {
      operations.add(operation);
      return operation.finally(() => { operations.delete(operation); idle(); });
    },
    drain() {
      if (!owned.size && !operations.size) return failure === undefined ? Promise.resolve() : Promise.reject(failure);
      return new Promise<void>((resolve, reject) => { waiters.add({ resolve, reject }); });
    },
  };
}
