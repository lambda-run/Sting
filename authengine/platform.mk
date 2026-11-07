# Native package selection; build.ts rejects unpinned platforms explicitly.
# Keep this small mapping aligned with platforms.json (platform.test.ts).
AUTH_HOST_OS := $(shell uname -s)
AUTH_HOST_ARCH := $(shell uname -m)
ifeq ($(AUTH_HOST_OS)-$(AUTH_HOST_ARCH),Darwin-arm64)
AUTH_NATIVE_FILENAME := pi_natives.darwin-arm64.node
else ifeq ($(AUTH_HOST_OS)-$(AUTH_HOST_ARCH),Linux-aarch64)
AUTH_NATIVE_FILENAME := pi_natives.linux-arm64.node
else ifeq ($(AUTH_HOST_OS)-$(AUTH_HOST_ARCH),Linux-x86_64)
AUTH_NATIVE_FILENAME := pi_natives.linux-x64-baseline.node
else
AUTH_NATIVE_FILENAME := unsupported-native-platform.node
endif
