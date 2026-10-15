// Loaded after emscripten-pty.js. Readiness queries never wait on one FD;
// the complete poll set is subscribed before a worker is parked.
const StingPollLibrary = LibraryManager.library;
for (const key of Object.keys(StingPollLibrary)) {
  if (key === '__syscall_poll' || key.startsWith('__syscall_poll__')) delete StingPollLibrary[key];
}
Object.assign(StingPollLibrary, {
  $StingPoll: {
    initialized: false,
    closed: false,
    pending: null,
    pipes: null,
    scheduled: false,
    restores: null,
    subscriptions: null,
    init: function() {
      if (this.initialized) return;
      this.initialized = true;
      this.pending = new Set();
      this.pipes = new WeakMap();
      this.restores = [];
      this.subscriptions = [];
      const state = this;
      this.flushBound = function() { state.flush(); };
      const patch = function(object, key, replacement) {
        const original = object[key];
        object[key] = replacement;
        state.restores.push(function() { if (object[key] === replacement) object[key] = original; });
        return original;
      };
      // Cover pipes created by C initializers before this runtime callback.
      for (const stream of FS.streams) {
        if (stream && stream.node && stream.node.pipe) this.pipeReference(stream, 1);
      }
      const createPipe = PIPEFS.createPipe;
      patch(PIPEFS, 'createPipe', function() {
        const result = createPipe.call(PIPEFS);
        state.pipeReference(FS.getStream(result.readable_fd), 1);
        state.pipeReference(FS.getStream(result.writable_fd), 1);
        return result;
      });
      const duplicate = PIPEFS.stream_ops.dup;
      patch(PIPEFS.stream_ops, 'dup', function(stream) {
        const result = duplicate.call(PIPEFS.stream_ops, stream);
        state.pipeReference(stream, 1);
        state.schedule();
        return result;
      });
      const closePipe = PIPEFS.stream_ops.close;
      patch(PIPEFS.stream_ops, 'close', function(stream) {
        state.pipeReference(stream, -1);
        const result = closePipe.call(PIPEFS.stream_ops, stream);
        state.schedule();
        return result;
      });
      const readPipe = PIPEFS.stream_ops.read;
      patch(PIPEFS.stream_ops, 'read', function(stream, buffer, offset, length, position) {
        const info = state.pipes.get(stream.node.pipe);
        if (length > 0 && info && info.writers === 0 && !state.pipeHasData(stream.node.pipe)) return 0;
        const result = readPipe.call(PIPEFS.stream_ops, stream, buffer, offset, length, position);
        state.schedule();
        return result;
      });
      const writePipe = PIPEFS.stream_ops.write;
      patch(PIPEFS.stream_ops, 'write', function(stream, buffer, offset, length, position) {
        const info = state.pipes.get(stream.node.pipe);
        if (length > 0 && info && info.readers === 0) throw new FS.ErrnoError({{{ cDefs.EPIPE }}});
        const result = writePipe.call(PIPEFS.stream_ops, stream, buffer, offset, length, position);
        state.schedule();
        return result;
      });
      const close = FS.close;
      patch(FS, 'close', function(stream) {
        try { return close.call(FS, stream); }
        finally { state.schedule(); }
      });
      // Observe the common emitter, preserving every application's registered
      // callback and covering open/message/close/error/listen/connection.
      const emit = SOCKFS.emit;
      patch(SOCKFS, 'emit', function(event, parameter) {
        try { return emit.call(SOCKFS, event, parameter); }
        finally { state.schedule(); }
      });
      this.subscriptions.push(PTY.onReadable(function() { state.schedule(); }));
      this.subscriptions.push(PTY.onSignal(function() { state.cancelAll(); }));
      const onExit = Module['onExit'];
      patch(Module, 'onExit', function(code) {
        state.close();
        if (onExit) return onExit.call(Module, code);
      });
      const onAbort = Module['onAbort'];
      patch(Module, 'onAbort', function(reason) {
        state.close();
        if (onAbort) return onAbort.call(Module, reason);
      });
      Module['stingPollCancel'] = function() { state.cancelAll(); };
      Module['stingPollClose'] = function() { state.close(); };
      if (typeof globalThis.addEventListener === 'function') {
        globalThis.addEventListener('pagehide', function() { state.close(); }, {once: true});
      }
    },
    pipeReference: function(stream, delta) {
      if (!stream || !stream.node || !stream.node.pipe) return;
      let info = this.pipes.get(stream.node.pipe);
      if (!info) {
        info = {readers: 0, writers: 0};
        this.pipes.set(stream.node.pipe, info);
      }
      const access = stream.flags & 3;
      if (access === 0 || access === 2) info.readers += delta;
      if (access === 1 || access === 2) info.writers += delta;
    },
    pipeHasData: function(pipe) {
      if (!pipe.buckets) return false;
      for (const bucket of pipe.buckets) if (bucket.offset > bucket.roffset) return true;
      return false;
    },
    scan: function(fds, count) {
      let ready = 0;
      for (let index = 0; index < count; index++) {
        const entry = fds + index * 8;
        const fd = HEAP32[entry >>> 2];
        const events = HEAPU16[(entry + 4) >>> 1];
        let mask = 0;
        if (fd >= 0) {
          const stream = FS.getStream(fd);
          if (!stream) mask = {{{ cDefs.POLLNVAL }}};
          else {
            // The PTY hook must receive zero: it is a readiness query, not a
            // request to sleep before the other descriptors are examined.
            mask = stream.stream_ops.poll ? stream.stream_ops.poll(stream, 0) : ({{{ cDefs.POLLIN }}} | {{{ cDefs.POLLOUT }}});
            if (stream.node && stream.node.sock && stream.node.sock.error) mask |= {{{ cDefs.POLLERR }}};
            if (stream.node && stream.node.pipe) {
              const info = this.pipes.get(stream.node.pipe);
              if (info) {
                const access = stream.flags & 3;
                if ((access === 0 || access === 2) && info.writers === 0) mask |= {{{ cDefs.POLLHUP }}};
                if ((access === 1 || access === 2) && info.readers === 0) mask |= {{{ cDefs.POLLERR }}};
              }
            }
          }
          if (mask & {{{ cDefs.POLLIN }}}) mask |= {{{ cDefs.POLLRDNORM }}};
          if (mask & {{{ cDefs.POLLOUT }}}) mask |= {{{ cDefs.POLLWRNORM }}};
          mask &= events | {{{ cDefs.POLLERR }}} | {{{ cDefs.POLLHUP }}} | {{{ cDefs.POLLNVAL }}};
        }
        HEAPU16[(entry + 6) >>> 1] = mask;
        if (mask) ready++;
      }
      return ready;
    },
    start: function(fds, count, timeout, complete) {
      this.init();
      fds >>>= 0;
      count >>>= 0;
      timeout |= 0;
      if (this.closed) { complete(-{{{ cDefs.EINTR }}}); return; }
      if (count && ((fds & 3) || !fds || count > (HEAPU8.length >>> 3) || fds + count * 8 > HEAPU8.length)) {
        complete(-{{{ cDefs.EFAULT }}});
        return;
      }
      let ready;
      try { ready = this.scan(fds, count); }
      catch (error) {
        if (error instanceof FS.ErrnoError) { complete(-error.errno); return; }
        throw error;
      }
      if (ready || timeout === 0) { complete(ready); return; }
      const request = {
        fds: fds,
        count: count,
        complete: complete,
        deadline: timeout < 0 ? Infinity : performance.now() + timeout,
        timer: undefined,
      };
      this.pending.add(request);
      if (timeout > 0) {
        const state = this;
        request.onTimeout = function() { state.expire(request); };
        request.timer = setTimeout(request.onTimeout, timeout);
      }
      // Close the registration/readiness race without a polling interval.
      this.check(request);
    },
    expire: function(request) {
      this.check(request);
      if (this.pending.has(request)) {
        request.timer = setTimeout(request.onTimeout, Math.max(1, Math.ceil(request.deadline - performance.now())));
      }
    },
    finish: function(request, result) {
      if (!this.pending.delete(request)) return;
      clearTimeout(request.timer);
      request.complete(result);
    },
    check: function(request) {
      if (!this.pending.has(request)) return;
      let ready;
      try { ready = this.scan(request.fds, request.count); }
      catch (error) {
        if (error instanceof FS.ErrnoError) { this.finish(request, -error.errno); return; }
        throw error;
      }
      if (ready) this.finish(request, ready);
      else if (performance.now() >= request.deadline) this.finish(request, 0);
    },
    schedule: function() {
      if (this.closed || !this.pending.size || this.scheduled) return;
      this.scheduled = true;
      queueMicrotask(this.flushBound);
    },
    flush: function() {
      this.scheduled = false;
      if (this.closed) return;
      for (const request of this.pending.values()) this.check(request);
    },
    cancelAll: function() {
      if (!this.initialized) return;
      for (const request of this.pending.values()) this.finish(request, -{{{ cDefs.EINTR }}});
    },
    close: function() {
      if (!this.initialized || this.closed) return;
      this.closed = true;
      this.cancelAll();
      for (const subscription of this.subscriptions) subscription.dispose();
      for (let index = this.restores.length - 1; index >= 0; index--) this.restores[index]();
      this.restores.length = 0;
      this.subscriptions.length = 0;
    },
  },
  $StingPoll__deps: ['$FS', '$PIPEFS', '$SOCKFS', '$PTY'],
  $StingPoll__postset: function() { addAtInit('if (!ENVIRONMENT_IS_PTHREAD) StingPoll.init();'); },
  $StingPollSlot: 0,
  $StingPollStart__deps: ['$StingPoll'],
  // Registration is synchronous and bounded, never a browser-thread wait.
  // The caller then parks on its reusable cell; no async-proxy call payload
  // has to outlive the caller's native stack.
  $StingPollStart__proxy: 'sync',
  $StingPollStart: function(fds, count, timeout, slot) {
    StingPoll.start(fds, count, timeout, function(result) {
      Atomics.store(HEAP32, slot >>> 2, result);
      Atomics.notify(HEAP32, slot >>> 2, 1);
    });
    return 0;
  },
  __syscall_poll__deps: ['$StingPoll', '$StingPollStart', '$StingPollSlot', 'malloc', '$Asyncify'],
  __syscall_poll: function(fds, count, timeout) {
    if (ENVIRONMENT_IS_PTHREAD) {
      // One reusable completion cell per native pthread, not one malloc/poll.
      if (!StingPollSlot) StingPollSlot = _malloc(4);
      if (!StingPollSlot) return -{{{ cDefs.ENOMEM }}};
      const index = StingPollSlot >>> 2;
      Atomics.store(HEAP32, index, -2147483648);
      StingPollStart(fds, count, timeout, StingPollSlot);
      let result;
      while ((result = Atomics.load(HEAP32, index)) === -2147483648) Atomics.wait(HEAP32, index, -2147483648);
      return result;
    }
    return Asyncify.handleSleep(function(wake) { StingPoll.start(fds, count, timeout, wake); });
  },
#if !PROXY_TO_PTHREAD
  __syscall_poll__async: true,
#endif
});
