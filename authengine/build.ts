import { createHash } from "node:crypto";
import { createReadStream } from "node:fs";
import { chmod, copyFile, mkdir, readFile, stat, symlink, utimes } from "node:fs/promises";
import { dirname, join, resolve } from "node:path";
import { preserveRedactedThinking, reconcileTerminalCodexItems, useAdjacentNativeAddon } from "./upstream-patches";
import { INFERENCE_RETRY_PATCHES, applyInferenceRetryPolicy } from "./retry-policy";
import { ATTEMPT_PATCHES, applyAttemptPatches } from "./attempt-patches";
import platforms from "./platforms.json";

async function sha256File(path: string): Promise<string> {
  const hash = createHash("sha256");
  for await (const chunk of createReadStream(path)) hash.update(chunk);
  return hash.digest("hex");
}

if (Bun.version !== "1.4.0") throw new Error("Reproducible sting-auth builds require pinned Bun 1.4.0");
const root = import.meta.dir;
const commit = "dc37184de9de44a219ddbcb3bf693b1f428d2d45";
const archive = join(root, `vendor/oh-my-pi-${commit}.tar.gz`);
const digest = createHash("sha256").update(await readFile(archive)).digest("hex");
if (digest !== "c99abbf0bc1344ea7fc3dd0c1d168971c26a9060afdfcdca451bb847588a8a08") throw new Error("Pinned upstream archive checksum mismatch");
const platform = platforms[`${process.platform}-${process.arch}` as keyof typeof platforms];
if (!platform) throw new Error(`No pinned auth package for ${process.platform}-${process.arch}; supported: ${Object.keys(platforms).join(", ")}`);
const upstream = join(root, ".upstream");
await mkdir(upstream, { recursive: true });
const unpack = Bun.spawn(["tar", "-xzf", archive, "-C", upstream], { stdout: "inherit", stderr: "inherit" });
if (await unpack.exited) throw new Error("Cannot extract pinned engine");
const packages = { "pi-ai": "ai", "pi-catalog": "catalog", "pi-utils": "utils", "pi-wire": "wire", omptype: "omptype", "pi-natives": "natives" };
const modules = join(root, "node_modules/@oh-my-pi");
await mkdir(modules, { recursive: true });
for (const [name, directory] of Object.entries(packages)) {
  try { await symlink(join(upstream, "packages", directory), join(modules, name), "dir"); }
  catch (error) { if (!(error instanceof Error && "code" in error && error.code === "EEXIST")) throw error; }
}
const nativeRoot = join(root, "node_modules", platform.package);
const filename = platform.filename;
const nativeFile = join(nativeRoot, filename);
const nativeSize = (await stat(nativeFile)).size;
const nativeSha256 = await sha256File(nativeFile);
if (nativeSha256 !== platform.sha256) throw new Error("Pinned native addon checksum mismatch");
const outputIndex = process.argv.indexOf("--output");
const outfile = resolve(outputIndex < 0 ? join(root, "../bin/sting-auth") : process.argv[outputIndex + 1]);
await mkdir(dirname(outfile), { recursive: true });
const sourceFiles = [...new Set(["packages/natives/native/loader-state.js", "packages/ai/src/utils/leaked-thinking-stream.ts", "packages/ai/src/providers/openai-codex-responses.ts", ...INFERENCE_RETRY_PATCHES.map(patch => patch.file), ...ATTEMPT_PATCHES.map(patch => patch.file)])];
const sourceFilter = new RegExp(`(?:${sourceFiles.map(file => file.replaceAll(".", "\\.")).join("|")})$`);
const result = await Bun.build({
  entrypoints: [join(root, "entry.ts")],
  target: "bun",
  compile: { outfile, target: platform.target as "bun-linux-x64-baseline" | "bun-linux-arm64" | "bun-darwin-arm64", autoloadDotenv: false, autoloadBunfig: false },
  bytecode: true,
  format: "esm",
  minify: false,
  plugins: [{ name: "upstream-source-patches", setup(build) {
    build.onResolve({ filter: /^sting-auth:attempts$/ }, () => ({ path: join(root, "attempts.ts") }));
    build.onLoad({ filter: sourceFilter }, async ({ path }) => {
      const original = await readFile(path, "utf8");
      let contents = original;
      if (path.endsWith("/packages/natives/native/loader-state.js")) return { loader: "js", contents: useAdjacentNativeAddon(contents, platform.filename, platform.isa) };
      if (path.endsWith("/packages/ai/src/utils/leaked-thinking-stream.ts")) contents = preserveRedactedThinking(contents);
      if (path.endsWith("/packages/ai/src/providers/openai-codex-responses.ts")) contents = reconcileTerminalCodexItems(contents);
      contents = applyInferenceRetryPolicy(path, original, contents);
      contents = applyAttemptPatches(path, original, contents);
      return { loader: "ts", contents };
    });
  } }],
});
if (!result.success) throw new AggregateError(result.logs, "sting-auth compilation failed");
const shippedNativeFile = join(dirname(outfile), filename);
await copyFile(nativeFile, shippedNativeFile);
await chmod(shippedNativeFile, 0o644);
// Darwin's clone-backed copyFile can retain the source mtime. This file is
// a freshly produced output even when the addon's unchanged bytes are old.
const publishedAt = new Date();
await utimes(shippedNativeFile, publishedAt, publishedAt);
const shippedNativeSha256 = await sha256File(shippedNativeFile);
if (shippedNativeSha256 !== nativeSha256) throw new Error("Shipped native addon differs from pinned source");
const patchSha256 = createHash("sha256").update(await readFile(join(root, "upstream-patches.ts"))).digest("hex");
const retryPolicySha256 = createHash("sha256").update(await readFile(join(root, "retry-policy.ts"))).digest("hex");
const attemptPatchesSha256 = createHash("sha256").update(await readFile(join(root, "attempt-patches.ts"))).digest("hex");
const patches = [
  { file: "packages/ai/src/utils/leaked-thinking-stream.ts", original_sha256: "851916b5aaa3ae92a6379178372ca4196694cd47993f89e06171980813cbf279", patch_sha256: patchSha256, purpose: "Preserve opaque and complete terminal thinking using existing source anchors" },
  { file: "packages/ai/src/providers/openai-codex-responses.ts", original_sha256: "63f575c2010893b01f4993ea43abe28f469ce2e2f4e1f9a763746091427bcac7", patch_sha256: patchSha256, purpose: "Reconcile complete final output items through the actual item initializer and preserve native output-index order" },
  { file: "packages/natives/native/loader-state.js", original_sha256: "9288d96bebda7acc59251e6ebeaddd107b2dcfc2fedd9b7fd1a2e60f70a1d3d9", patch_sha256: patchSha256, purpose: "Load the unchanged full platform addon adjacent to the real helper executable, without embedding, extraction, cache staging or fallback candidates" },
  ...INFERENCE_RETRY_PATCHES.map(patch => ({ file: patch.file, original_sha256: patch.originalSha256, patch_sha256: retryPolicySha256, purpose: patch.purpose })),
  ...ATTEMPT_PATCHES.map(patch => ({ file: patch.file, original_sha256: patch.originalSha256, patch_sha256: attemptPatchesSha256, purpose: patch.purpose })),
];
await Bun.write(`${outfile}.provenance.json`, JSON.stringify({
  schema: 2, upstream: "https://github.com/can1357/oh-my-pi", commit, archive_sha256: digest, patches,
  bun: Bun.version, target: platform.target, bytecode: true, format: "esm", minify: false,
  autoload_dotenv: false, autoload_bunfig: false,
  native: {
    package: platform.package, version: "18.8.3", platform: process.platform, arch: process.arch, isa: platform.isa,
    packaging: "adjacent", lookup: "dirname(realpath(process.execPath))", filename, bytes: nativeSize,
    source_sha256: nativeSha256, shipped_sha256: shippedNativeSha256,
  },
  executable_sha256: await sha256File(outfile),
}, null, 2) + "\n");
console.error(`Built ${outfile}, ${shippedNativeFile} and ${outfile}.provenance.json`);
