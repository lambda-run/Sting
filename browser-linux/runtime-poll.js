// Event-driven native WasmFS readiness. Each runtime thread reuses one cell and
// one request record; scanning performs no JS array/closure/descriptor allocation.
addToLibrary({
  $StingPoll__deps: ['$StingSuspend', '$StingTTY', '$StingSockets', '$StingFS',
    'sting_poll_scan', 'sting_file_poll', 'sting_poll_cell'],
  $StingPoll__postset: function() { addAtInit('if (!ENVIRONMENT_IS_PTHREAD) StingPoll.init();'); },
  $StingPoll: {
    initialized: false,
    closed: false,
    pending: null,
    requests: null,
    scheduled: false,
    init: function() {
      if (this.initialized) return;
      this.initialized = true;
      this.pending = new Set();
      this.requests = new Map();
      const state = this;
      this.flushBound = function() { state.flush(); };
      StingSockets.init();
      StingTTY.init();
      const onExit = Module['onExit'];
      Module['onExit'] = function(code) { state.close(); return onExit?.(code); };
      const onAbort = Module['onAbort'];
      Module['onAbort'] = function(reason) { state.close(); return onAbort?.(reason); };
      Module['stingPollCancel'] = function() { state.cancelAll(); };
      Module['stingPollClose'] = function() { state.close(); };
    },
    record: function(slot) {
      let request = this.requests.get(slot);
      if (!request) {
        request = {slot: slot, active: false, fds: 0, count: 0, file: 0,
          events: 0, deadline: Infinity, timer: undefined, complete: null};
        const state = this;
        request.onTimeout = function() { state.expire(request); };
        this.requests.set(slot, request);
      }
      return request;
    },
    scan: function(request) {
      return request.file ? _sting_file_poll(request.file, request.events)
        : _sting_poll_scan(request.fds, request.count);
    },
    start: function(fds, count, file, events, timeout, slot, complete) {
      this.init();
      const request = this.record(slot);
      if (request.active) throw new Error('Overlapping waits on one runtime thread');
      request.fds = fds >>> 0;
      request.count = count >>> 0;
      request.file = file >>> 0;
      request.events = events;
      request.complete = complete;
      request.deadline = timeout < 0 ? Infinity : performance.now() + timeout;
      request.active = true;
      this.pending.add(request);
      if (this.closed) { this.finish(request, -{{{ cDefs.EINTR }}}); return; }
      if (!file && count && ((fds & 3) || !fds || count > (HEAPU8.length >>> 3) ||
          (fds >>> 0) + count * 8 > HEAPU8.length)) {
        this.finish(request, -{{{ cDefs.EFAULT }}});
        return;
      }
      this.check(request);
      if (!request.active) return;
      if (timeout === 0) { this.finish(request, 0); return; }
      if (timeout > 0) request.timer = setTimeout(request.onTimeout, timeout);
      // Registration precedes the final query, closing the event/readiness race.
      this.check(request);
    },
    expire: function(request) {
      this.check(request);
      if (request.active) request.timer = setTimeout(request.onTimeout,
        Math.max(1, Math.ceil(request.deadline - performance.now())));
    },
    finish: function(request, result) {
      if (!request.active) return;
      request.active = false;
      this.pending.delete(request);
      clearTimeout(request.timer);
      request.timer = undefined;
      if (request.complete) {
        const complete = request.complete;
        request.complete = null;
        complete(result);
      } else {
        Atomics.store(HEAP32, request.slot >>> 2, result);
        Atomics.notify(HEAP32, request.slot >>> 2, 1);
      }
    },
    check: function(request) {
      if (!request.active) return;
      const ready = this.scan(request);
      if (ready) this.finish(request, ready);
      else if (performance.now() >= request.deadline) this.finish(request, 0);
    },
    schedule: function() {
      if (!this.initialized || this.closed || !this.pending.size || this.scheduled) return;
      this.scheduled = true;
      queueMicrotask(this.flushBound);
    },
    flush: function() {
      this.scheduled = false;
      if (this.closed) return;
      for (const request of this.pending) this.check(request);
    },
    cancelAll: function() {
      if (!this.initialized) return;
      for (const request of this.pending) this.finish(request, -{{{ cDefs.EINTR }}});
    },
    close: function() {
      if (!this.initialized || this.closed) return;
      this.closed = true;
      StingFS.close();
      this.cancelAll();
      StingTTY.close();
      for (const sock of StingSockets.sockets.values()) sock.sock_ops.close(sock);
      StingSockets.sockets.clear();
      this.requests.clear();
    },
  },
  $StingPollStart__deps: ['$StingPoll'],
  $StingPollStart__proxy: 'sync',
  $StingPollStart: function(fds, count, file, events, timeout, slot) {
    StingPoll.start(fds, count, file, events, timeout, slot, null);
  },
  $StingPollWait__deps: ['$StingPoll', '$StingPollStart', '$StingSuspend', 'sting_poll_cell'],
  $StingPollWait: function(fds, count, file, events, timeout) {
    const slot = _sting_poll_cell();
    if (ENVIRONMENT_IS_PTHREAD) {
      const index = slot >>> 2;
      Atomics.store(HEAP32, index, -2147483648);
      StingPollStart(fds, count, file, events, timeout, slot);
      let result;
      while ((result = Atomics.load(HEAP32, index)) === -2147483648) {
        Atomics.wait(HEAP32, index, -2147483648);
      }
      return result;
    }
    return StingSuspend.wait(function(complete) {
      StingPoll.start(fds, count, file, events, timeout, slot, complete);
    });
  },
  sting_poll_wait__deps: ['$StingPollWait'],
  sting_poll_wait: function(fds, count, timeout) {
    return StingPollWait(fds, count, 0, 0, timeout);
  },
  sting_file_wait__deps: ['$StingPollWait'],
  sting_file_wait: function(file, events) {
    return StingPollWait(0, 0, file, events, -1);
  },
#if !PROXY_TO_PTHREAD
  sting_poll_wait__async: true,
  sting_file_wait__async: true,
#endif
  sting_fs_notify__deps: ['$StingPoll'],
  sting_fs_notify__proxy: 'async',
  sting_fs_notify: function() { StingPoll.schedule(); },
});
