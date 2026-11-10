// Every lifecycle in the browser Linux surfaces, written down once.
// `bun browser-linux/states.mjs` renders these tables into STATES.md.
import {defineMachine} from './machine.mjs';

// Page-level VM lifecycle owned by app.mjs. Disk-only operations (recovery,
// discard) are states too: they hold the origin lock, so nothing else may start.
export const hostMachine = defineMachine({
  name: 'host',
  initial: 'stopped',
  states: {
    stopped: {on: {start: 'starting', inspect: 'inspecting', discard: 'discarding'}},
    inspecting: {on: {done: 'stopped'}},
    discarding: {on: {done: 'stopped'}},
    // Relay session and committed disk are being prepared; no iframe exists yet.
    starting: {on: {frame: 'booting', fail: 'stopped', stop: 'stopping'}},
    // The guest frame exists and Linux is loading; shell signals are recorded
    // but only count once STING_LINUX_READY has been observed.
    booting: {on: {startup: 'booting', idle: 'booting', busy: 'booting', ready: 'foreground', stop: 'stopping'}},
    // Bash is running a foreground command or its idleness is not yet observed.
    foreground: {on: {idle: 'idle', busy: 'foreground', stop: 'stopping'}},
    // Observed top-level Bash prompt: Save is legal.
    idle: {on: {idle: 'idle', busy: 'foreground', save: 'saving', stop: 'stopping'}},
    // One save transaction (saveMachine) owns the terminal and the disk lock.
    saving: {on: {idle: 'saving', busy: 'saving', saved: 'foreground', stop: 'stopping'}},
    // Stop was requested; the owned operation finishes before the frame is torn down.
    stopping: {on: {idle: 'stopping', busy: 'stopping', startup: 'stopping', ready: 'stopping', saved: 'stopping', frame: 'stopping', done: 'stopped'}},
  },
});

// Host side of one Freeze + save disk transaction.
export const saveMachine = defineMachine({
  name: 'save',
  initial: 'pending',
  states: {
    pending: {on: {lock: 'locked', fail: 'failed'}},
    locked: {on: {request: 'requested', fail: 'failed'}},
    // `save` was posted to the guest; waiting for the frozen ext4 bytes.
    requested: {on: {capture: 'writing', fail: 'aborting'}},
    // Frozen image is being written and its OPFS pointer committed atomically.
    writing: {on: {commit: 'committed', fail: 'aborting'}},
    committed: {on: {ack: 'thawing', fail: 'aborting'}},
    // Positive acknowledgement sent; the guest is resuming swap and ext4.
    thawing: {on: {thawed: 'done', fail: 'failed'}},
    // Negative acknowledgement sent; the guest resumes without a commit.
    aborting: {on: {thawed: 'failed', fail: 'failed'}},
    done: {final: true},
    failed: {final: true},
  },
});

// Guest frame (vm.mjs) lifecycle from page load to teardown.
export const guestMachine = defineMachine({
  name: 'guest',
  initial: 'created',
  states: {
    created: {on: {boot: 'loading'}},
    // Artifacts are fetched, QEMU is instantiated and native storage populated.
    loading: {on: {loaded: 'starting', fail: 'failed', stop: 'stopped'}},
    // QEMU runs; Linux is cold-booting or resuming the native preboot checkpoint.
    starting: {on: {ready: 'ready', fail: 'failed', stop: 'stopped'}},
    ready: {on: {fail: 'failed', stop: 'stopped'}},
    failed: {final: true},
    stopped: {final: true},
  },
});

// Guest side of the snapshot protocol with the sting-browser-save helper.
export const guestSnapshotMachine = defineMachine({
  name: 'guest-snapshot',
  initial: 'idle',
  states: {
    idle: {on: {request: 'requested'}},
    // The helper command was typed at the idle prompt; waiting for sting-disk-frozen.
    requested: {on: {frozen: 'frozen', prompt: 'idle', abort: 'aborting', deadline: 'aborting'}},
    // ext4 is frozen and its bytes are being copied to the host.
    frozen: {on: {ack: 'thawing', abort: 'thawing', deadline: 'thawing'}},
    // Abort before freeze: Ctrl-C was sent; a late freeze is answered negatively.
    aborting: {on: {frozen: 'thawing', prompt: 'idle', deadline: 'idle'}},
    // Acknowledgement typed; waiting for sting-disk-thawed or thaw-failed.
    thawing: {on: {thawed: 'idle', 'thaw-failed': 'idle', deadline: 'idle'}},
  },
});

// Host AuthEngine panel (auth.mjs): one owned operation at a time.
export const authMachine = defineMachine({
  name: 'auth',
  initial: 'idle',
  states: {
    idle: {on: {registry: 'loading', check: 'checking', run: 'connecting'}},
    loading: {on: {done: 'idle'}},
    checking: {on: {done: 'idle', cancel: 'cancelling'}},
    // WebSocket opening; argv is sent once the socket is open.
    connecting: {on: {open: 'running', cancel: 'cancelling', done: 'idle'}},
    running: {on: {cancel: 'cancelling', done: 'idle'}},
    cancelling: {on: {done: 'idle'}},
  },
});

// serve.mjs: a per-VM capability grant issued by GET /session?vmId=...
export const grantMachine = defineMachine({
  name: 'grant',
  initial: 'pending',
  states: {
    // Issued but no relay has claimed it; expires after five minutes.
    pending: {on: {claim: 'owned', expire: 'revoked', revoke: 'revoked'}},
    owned: {on: {revoke: 'revoked'}},
    revoked: {final: true},
  },
});

// serve.mjs: the single host network relay (c2w-net) and its WebSocket.
export const relayMachine = defineMachine({
  name: 'relay',
  initial: 'starting',
  states: {
    starting: {on: {listen: 'listening', release: 'released'}},
    listening: {on: {connect: 'connected', release: 'released'}},
    connected: {on: {release: 'released'}},
    released: {final: true},
  },
});

export const machines = [hostMachine, saveMachine, guestMachine, guestSnapshotMachine, authMachine, grantMachine, relayMachine];
