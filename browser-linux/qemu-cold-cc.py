#!/usr/bin/python3
import os
import re
import sys

args = sys.argv[1:]
# Generated QMP/configuration values, marshalling and schema visitors only.
# Keep handwritten visitor/event cores, TCG, helpers, FFI and device I/O hot.
cold = '-c' in args and any(re.fullmatch(
    r'qapi/qapi-(?:(?:types|visit|commands)(?:-[a-z0-9-]+)?|introspect|init-commands)\.c',
    arg) for arg in args)
if cold:
    # Machine Wasm objects prevent the final -O3 LLVM LTO from undoing -Os.
    # The unchanged final link still runs whole-module Binaryen optimization.
    args += ['-Os', '-fno-lto']
os.execvp('emcc', ['emcc', *args])
