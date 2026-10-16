import path from 'node:path';

// Source transforms for the pinned emulator toolchain. Runtime policy and
// candidate selection remain in runtime.lock.json; nothing is selected by
// host CPU features or by silently falling back to a different backend.
export async function prepareRuntimeBackends({root, source, replace, lock, advise = false}) {
  if (!['asyncify', 'jspi'].includes(lock.asyncExecution)) throw Error('Unknown pinned suspension backend');
  if (lock.filesystemBackend !== 'wasmfs') throw Error('This runtime requires the complete native WasmFS backend');
  if (typeof lock.nativeLongjmp !== 'boolean' || lock.nativeLongjmp !== (lock.asyncExecution === 'jspi')) throw Error('Pinned Emscripten 4.0.10 requires native Wasm longjmp with JSPI, never with Asyncify');
  if (advise && lock.asyncExecution !== 'asyncify') throw Error('Asyncify advice is only a diagnostic Asyncify build');
  if (lock.qemuColdCodePolicy !== 'generated-qapi-os-no-lto' || !lock.emulatorLto) throw Error('Pinned generated-QAPI -Os policy requires the whole-build -O3 LTO baseline');
  const dockerfile = path.join(source, 'Dockerfile');
  const inputs = [
    ['qemu-jspi.patch', 'qemuJspiPatchSha256'],
    ['libffi-runtime.patch', 'libffiRuntimePatchSha256'],
    ['glib-wasm-abi.patch', 'glibWasmAbiPatchSha256'],
    ['wasmfs-sdk.patch', 'wasmFsSdkPatchSha256'],
    ['runtime-execution.js', 'runtimeExecutionLibrarySha256'],
    ['runtime-wasmfs.js', 'runtimeWasmFsLibrarySha256'],
    ['runtime-wasmfs.cpp', 'runtimeWasmFsNativeSha256'],
    ['qemu-cold-cc.py', 'qemuColdCompilerSha256'],
  ];
  for (const [name, pin] of inputs) {
    const bytes = await Bun.file(path.join(root, name)).arrayBuffer();
    if (new Bun.CryptoHasher('sha256').update(bytes).digest('hex') !== lock[pin]) throw Error('Pinned runtime backend source mismatch: ' + name);
    await Bun.write(path.join(source, 'config/qemu', name), bytes);
  }
  await Bun.write(path.join(source, 'config/qemu/sting-execution-probe.c'), await Bun.file(path.join(root, 'runtime-probes/execution.c')).arrayBuffer());
  const emscriptenStage = 'FROM ' + lock.buildImages.emscripten + ' AS glib-emscripten-base\n';
  await replace(dockerfile, emscriptenStage, emscriptenStage
    + 'COPY --link --from=assets /config/qemu/wasmfs-sdk.patch /sting-wasmfs-sdk.patch\n'
    + 'RUN cd /emsdk/upstream/emscripten && git apply --check /sting-wasmfs-sdk.patch && git apply /sting-wasmfs-sdk.patch\n'
    + 'ENV EM_CACHE=/sting-emscripten-cache-wasmfs\n'
    + 'RUN mkdir -p /sting-emscripten-cache-wasmfs\n');
  const runtimePatch = 'RUN cd /qemu && git apply --check /tmp/sting-runtime.patch && git apply /tmp/sting-runtime.patch\n';
  await replace(dockerfile, runtimePatch, runtimePatch
    + 'COPY --link --from=assets /config/qemu/qemu-jspi.patch /tmp/sting-qemu-jspi.patch\n'
    + 'RUN cd /qemu && git apply --check /tmp/sting-qemu-jspi.patch && git apply /tmp/sting-qemu-jspi.patch\n');
  const longjmp = lock.nativeLongjmp ? ' -fwasm-exceptions -sSUPPORT_LONGJMP=wasm' : '';
  await replace(dockerfile, '-sASYNCIFY_IMPORTS=ffi_call_js', '', 3);
  const mode = (lock.asyncExecution === 'jspi' ? '-sJSPI=1' : '-sASYNCIFY=1 -sASYNCIFY_IGNORE_INDIRECT=0 -sASYNCIFY_IMPORTS=ffi_call_js,sting_worker_yield' + (advise ? ' -sASYNCIFY_ADVISE=1' : '')) + longjmp;
  await replace(dockerfile, '-sASYNCIFY=1', mode, 6);
  const libraryOptimization = lock.emulatorLto ? '-O3 -flto' : '-O2';
  await replace(dockerfile, 'ENV LDFLAGS="-L$TARGET/lib ' + libraryOptimization + '"',
    'ENV LDFLAGS="-L$TARGET/lib ' + libraryOptimization + ' ' + mode + ' -sWASM_BIGINT -sMALLOC=' + lock.emulatorAllocator + ' -lsting-runtime-execution.js"');
  await replace(dockerfile, 'RUN mkdir -p $TARGET\n',
    'RUN mkdir -p $TARGET\nCOPY --link --from=assets /config/qemu/runtime-execution.js /glib-emscripten/target/lib/libsting-runtime-execution.js\n');
  const glibSource = 'RUN curl --fail --location --silent --show-error https://download.gnome.org/sources/glib/${GLIB_MINOR_VERSION}/glib-$GLIB_VERSION.tar.xz | tar xJC /glib --strip-components=1\n';
  await replace(dockerfile, glibSource, glibSource
    + 'COPY --link --from=assets /config/qemu/glib-wasm-abi.patch /sting-glib-wasm-abi.patch\n'
    + 'RUN cd /glib && git apply --check /sting-glib-wasm-abi.patch && git apply /sting-glib-wasm-abi.patch\n');
  await replace(dockerfile, '-Dtests=false -Dglib_assert=false -Dglib_checks=false\n',
    '-Dtests=false -Dglib_assert=false -Dglib_checks=false || { cat _build/meson-logs/meson-log.txt; exit 1; }\n');
  const ffiCheckout = 'RUN git checkout $FFI_VERSION\n';
  await replace(dockerfile, ffiCheckout, ffiCheckout
    + 'COPY --link --from=assets /config/qemu/libffi-runtime.patch /sting-libffi-runtime.patch\n'
    + 'RUN git apply --check /sting-libffi-runtime.patch && git apply /sting-libffi-runtime.patch\n'
    + (lock.asyncExecution === 'jspi'
      ? 'ENV CFLAGS="$CFLAGS -DSTING_JSPI=1"\nENV CXXFLAGS="$CXXFLAGS -DSTING_JSPI=1"\n' : ''));
  if (lock.asyncExecution === 'jspi') {
    await replace(dockerfile, '--with-coroutine=fiber', '--with-coroutine=jspi', 3);
  }
  await replace(dockerfile, '-sFORCE_FILESYSTEM -sALLOW_TABLE_GROWTH', '-sFORCE_FILESYSTEM -sWASMFS=1 -sALLOW_TABLE_GROWTH', 4);
  await replace(dockerfile, 'addFunction,removeFunction,TTY,FS', 'addFunction,removeFunction', 4);
  await replace(dockerfile, 'RUN npm i xterm-pty@v0.10.1\n', '');
  await replace(dockerfile, 'RUN cp /qemu/build/node_modules/xterm-pty/emscripten-pty.js /glib-emscripten/target/lib/libemscripten-pty.js\n', '');
  await replace(dockerfile, 'ENV XTERM_PTY_CFLAGS="-lemscripten-pty.js -Wno-unused-command-line-argument"\n', '');
  await replace(dockerfile, '$XTERM_PTY_CFLAGS', '-Wno-unused-command-line-argument', 3);
  await replace(dockerfile, ' -lemscripten-pty.js ', ' ');
  const nativeObject = '/glib-emscripten/target/lib/sting-runtime-wasmfs.o';
  const compileFlags = '-O3' + (lock.emulatorLto ? ' -flto' : '')
    + ' -pthread -matomics -mbulk-memory -msimd128 -sWASM_BIGINT -sMALLOC=' + lock.emulatorAllocator
    + ' ' + mode + ' -sWASMFS=1 -sFORCE_FILESYSTEM=1';
  const baseStage = 'FROM glib-emscripten-base AS qemu-emscripten-dev\n';
  await replace(dockerfile, baseStage, baseStage
    + 'COPY --link --from=assets /config/qemu/runtime-execution.js /glib-emscripten/target/lib/libsting-runtime-execution.js\n'
    + 'COPY --link --from=assets /config/qemu/runtime-wasmfs.js /glib-emscripten/target/lib/libsting-runtime-wasmfs.js\n'
    + 'COPY --link --from=assets /config/qemu/runtime-wasmfs.cpp /sting-runtime-wasmfs.cpp\n'
    + 'COPY --link --from=assets /config/qemu/sting-execution-probe.c /sting-execution-probe.c\n'
    + 'COPY --link --chmod=0555 --from=assets /config/qemu/qemu-cold-cc.py /sting-qemu-cold-cc.py\n'
    + 'RUN em++ -std=c++17 ' + compileFlags + ' -I/emsdk/upstream/emscripten/system/lib/wasmfs -c /sting-runtime-wasmfs.cpp -o ' + nativeObject + '\n');
  const libraries = '-lsting-runtime-poll.js -lsting-runtime-execution.js -lsting-runtime-wasmfs.js';
  await replace(dockerfile, '-lsting-runtime-poll.js ', libraries + ' ', 4);
  await replace(dockerfile, '--extra-ldflags="', '--extra-ldflags="' + nativeObject + ' ' + mode + ' -sWASMFS=1 -sEXIT_RUNTIME=1 ', 3);
  await replace(dockerfile, ' -sPTHREAD_POOL_SIZE=4 -sMODULARIZE=1', ' ' + nativeObject + ' -sPTHREAD_POOL_SIZE=4 -sMODULARIZE=1');
  await replace(dockerfile, 'emconfigure ../configure --static --target-list=x86_64-softmmu --cpu=wasm32 --cross-prefix=',
    'emconfigure ../configure --cc=/sting-qemu-cold-cc.py --static --target-list=x86_64-softmmu --cpu=wasm32 --cross-prefix=');
  const script = await Bun.file(dockerfile).text();
  const pollCommand = script.match(/^RUN mkdir -p \/poll-proof && (.+)$/m)?.[1];
  if (!pollCommand) throw Error('Pinned real poll consumer command missing');
  const executionCommand = 'emcc -m32 -g2 ' + compileFlags
    + ' -sPROXY_TO_PTHREAD=1 -sPTHREAD_POOL_SIZE=4 -sALLOW_TABLE_GROWTH=1 -sMODULARIZE=1 -sEXPORT_ES6=1 -sEXIT_RUNTIME=1'
    + ' -sINITIAL_MEMORY=' + lock.wasmMemoryMiB + 'MB -sMAXIMUM_MEMORY=' + lock.wasmMemoryMiB + 'MB'
    + ' -sEXPORTED_RUNTIME_METHODS=addFunction,removeFunction -L$TARGET/lib '
    + libraries + ' ' + nativeObject + ' /sting-execution-probe.c $TARGET/lib/libffi.a -I$TARGET/include'
    + ' -o /execution-proof/execution-probe.js';
  const runtimeStage = script.indexOf('FROM sting-poll-probe-build AS qemu-emscripten-dev-amd64\n');
  const configureStart = script.indexOf('RUN EXTRA_CFLAGS=', runtimeStage);
  const configureEnd = script.indexOf('\nCOPY --from=qemu-x86_64-pack', configureStart);
  if (runtimeStage < 0 || configureStart < 0 || configureEnd < configureStart) throw Error('Pinned QEMU configure block missing');
  const coroutineBuild = script.slice(configureStart, configureEnd)
    .replace('emmake make -j 4 qemu-system-x86_64', 'emmake make -j 4 tests/unit/test-coroutine')
    .replace('--extra-ldflags="', '--extra-ldflags="-sPTHREAD_POOL_SIZE=4 ');
  await replace(dockerfile, 'FROM sting-poll-probe-build AS qemu-emscripten-dev-amd64\n',
    'RUN mkdir -p /execution-proof && ' + executionCommand + '\n'
    + 'FROM sting-poll-probe-build AS qemu-emscripten-dev-amd64\n');
  await replace(dockerfile, 'FROM scratch AS js-qemu-amd64-base\n',
    'FROM sting-poll-probe-build AS sting-coroutine-probe-build\n'
    + coroutineBuild + '\n'
    + 'RUN cp tests/unit/test-coroutine /execution-proof/coroutine-probe.js && cp tests/unit/test-coroutine.wasm /execution-proof/test-coroutine.wasm && if test -f tests/unit/test-coroutine.worker.js; then cp tests/unit/test-coroutine.worker.js /execution-proof/; fi\n\n'
    + 'FROM scratch AS js-qemu-amd64-base\n'
    + 'COPY --from=sting-coroutine-probe-build /execution-proof/ /\n');
  await replace(dockerfile, 'FROM js-$TARGETARCH AS js',
    'FROM scratch AS sting-execution-probes\n'
    + 'COPY --from=sting-coroutine-probe-build /execution-proof/ /\n'
    + 'COPY --from=sting-poll-probe-build /poll-proof/ /\n\n'
    + 'FROM js-$TARGETARCH AS js');
  return {pollCommand, executionCommand};
}
