// Emscripten 4.0.10 execution support. Link in both execution modes.
// Coroutine/FFI continuations, TLS and Wasm stacks are worker-local.
// Incoming-migration completion is sent to the owning browser main thread.
addToLibrary({
  sting_incoming_ready__proxy: 'sync',
  sting_incoming_ready: function() {
    const ready = Module['stingIncomingReady'];
    if (typeof ready !== 'function') abort('Missing incoming-migration lifecycle owner');
    ready();
  },
  $StingWorkerYield: {
    channel: null,
    wake: null,
    schedule: function(wake) {
      if (!StingWorkerYield.channel) {
        const channel = new MessageChannel();
        channel.port1.onmessage = function() {
          const resume = StingWorkerYield.wake;
          StingWorkerYield.wake = null;
          if (!resume) abort('Worker yield received an unowned task');
          resume(0);
        };
        StingWorkerYield.channel = channel;
      }
      if (StingWorkerYield.wake) abort('Worker yield already has a suspended owner');
      StingWorkerYield.wake = wake;
      // A real worker event-loop task, without nested zero-timer clamping.
      StingWorkerYield.channel.port2.postMessage(0);
    },
  },
  sting_worker_yield__deps: ['$StingSuspend', '$StingWorkerYield'],
  sting_worker_yield__async: true,
  sting_worker_yield: function() {
    return StingSuspend.wait(StingWorkerYield.schedule);
  },
  $StingSuspend__deps: ['$Asyncify'],
  $StingSuspend: {
    wait: function(register) {
#if ASYNCIFY == 2
      // A readiness query may finish during registration. Do not allocate a
      // Promise or suspend the Wasm stack in that case.
      let synchronous = true;
      let completed = false;
      let result;
      let resolve;
      register(function(value) {
        if (completed) return;
        completed = true;
        if (synchronous) result = value;
        else resolve(value);
      });
      synchronous = false;
      if (completed) return result;
      return Asyncify.handleAsync(function() {
        return new Promise(function(complete) { resolve = complete; });
      });
#else
      return Asyncify.handleSleep(register);
#endif
    },
  },
#if ASYNCIFY == 2
  $StingJspi__deps: ['$wasmTable', '$stackSave', '$stackRestore',
    'emscripten_stack_set_limits', '$generateFuncType', '$uleb128Encode'],
  $StingJspi: {
    records: null,
    active: 0,
    current: 0,
    entry: null,
    wrappers: null,
    init: function(leader, base, limit, entry, current) {
      if (typeof WebAssembly.Suspending !== 'function' || typeof WebAssembly.promising !== 'function') {
        abort('Sting JSPI requires WebAssembly.Suspending and WebAssembly.promising');
      }
      if (this.records) abort('Sting JSPI pthread initialized twice');
      this.records = new Map();
      this.wrappers = new WeakMap();
      // Use the raw table function, not an Emscripten JS export wrapper:
      // WebAssembly.promising requires a Wasm function and suspension cannot
      // cross an ordinary JavaScript activation.
      this.entry = WebAssembly.promising(wasmTable.get(entry));
      this.current = current >>> 0;
      this.active = leader >>> 0;
      this.records.set(this.active, {
        pointer: this.active, base: base >>> 0, limit: limit >>> 0,
        stack: stackSave(), state: 'running', resume: null,
      });
    },
    call: function(pointer, args) {
      // A weak cache follows actual function identity, not a recycled table
      // index. It does not retain evicted JIT instances or grow a strong cache.
      if (!this.wrappers) this.wrappers = new WeakMap();
      const raw = wasmTable.get(pointer);
      let callable = this.wrappers.get(raw);
      if (!callable) {
        callable = WebAssembly.promising(raw);
        this.wrappers.set(raw, callable);
      }
      return callable.apply(null, args);
    },
    closure: function(callback, signature) {
      // A Suspending object is an import value, not a JavaScript function.
      // Build the standard one-import/re-export adapter rather than passing
      // it to the optional WebAssembly.Function reflection constructor.
      const type = [1];
      generateFuncType(signature, type);
      const bytes = [0, 97, 115, 109, 1, 0, 0, 0, 1];
      uleb128Encode(type.length, bytes);
      bytes.push.apply(bytes, type);
      bytes.push(2, 7, 1, 1, 101, 1, 102, 0, 0, 7, 5, 1, 1, 102, 0, 0);
      return new WebAssembly.Instance(new WebAssembly.Module(new Uint8Array(bytes)), {
        e: {f: new WebAssembly.Suspending(callback)},
      }).exports.f;
    },
    activate: function(record) {
      if (record.state !== 'parked' && record.state !== 'new') abort('Sting JSPI coroutine is already running');
      this.active = record.pointer;
      HEAPU32[this.current >>> 2] = record.pointer;
      _emscripten_stack_set_limits(record.base, record.limit);
#if STACK_OVERFLOW_CHECK >= 2
      ___set_stack_limits(record.base, record.limit);
#endif
      stackRestore(record.stack);
      record.state = 'running';
    },
    transfer: function(record, action) {
      const fresh = record.state === 'new';
      this.activate(record);
      if (!fresh) {
        const resume = record.resume;
        record.resume = null;
        resume(action);
        return;
      }
#if STACK_OVERFLOW_CHECK
      writeStackCookie();
#endif
      const state = this;
      this.entry(record.pointer).then(function(caller) {
        if (ABORT) return;
        if (state.active !== record.pointer || record.state !== 'running') abort('Sting JSPI coroutine completed out of order');
#if STACK_OVERFLOW_CHECK
        checkStackCookie();
#endif
        // The entry Promise settles only after all Wasm frames have returned.
        // Only now may the caller pool/free/reuse this coroutine's C stack.
        state.records.delete(record.pointer);
        const target = state.records.get(caller >>> 0);
        if (!target || target.state !== 'parked') abort('Sting JSPI coroutine lost its caller');
        state.transfer(target, 2); // COROUTINE_TERMINATE
      }, function(error) {
        if (!ABORT) abort(error);
      });
    },
    swap: function(from, to, action, base, limit) {
      from >>>= 0;
      to >>>= 0;
      const source = this.records && this.records.get(from);
      if (!source || this.active !== from || source.state !== 'running') abort('Sting JSPI invalid coroutine source');
#if STACK_OVERFLOW_CHECK
      checkStackCookie();
#endif
      let target = this.records.get(to);
      if (!target) {
        if (action !== 3) abort('Sting JSPI resumed an unknown coroutine');
        target = {pointer: to, base: base >>> 0, limit: limit >>> 0,
          stack: base >>> 0, state: 'new', resume: null};
        this.records.set(to, target);
      }
      if (target.state !== 'parked' && target.state !== 'new') abort('Sting JSPI recursive coroutine entry');
      source.stack = stackSave();
      source.state = 'parked';
      const state = this;
      const pending = new Promise(function(resolve) { source.resume = resolve; });
      // A suspending import must return before changing __stack_pointer or
      // running its destination. This also bounds host stack depth for nested
      // coroutine transfers; no Wasm->JS->Wasm activation is left underneath.
      queueMicrotask(function() {
        if (!ABORT) state.transfer(target, action);
      });
      return pending;
    },
    cleanup: function(leader) {
      if (!this.records || this.active !== (leader >>> 0) || this.records.size !== 1) {
        abort('Sting JSPI pthread exited with live coroutines');
      }
      this.records.clear();
      this.records = null;
      this.entry = null;
      this.current = 0;
      this.active = 0;
      this.wrappers = null;
    },
  },
  sting_jspi_init__deps: ['$StingJspi'],
  sting_jspi_init: function(leader, base, limit, entry, current) {
    StingJspi.init(leader, base, limit, entry, current);
  },
  sting_jspi_swap__deps: ['$StingJspi'],
  sting_jspi_swap__async: true,
  sting_jspi_swap: function(from, to, action, base, limit) {
    return StingJspi.swap(from, to, action, base, limit);
  },
  sting_jspi_thread_cleanup__deps: ['$StingJspi'],
  sting_jspi_thread_cleanup: function(leader) { StingJspi.cleanup(leader); },
#endif
});
