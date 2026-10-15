import { createHash } from "node:crypto";
import { mkdir, readFile, stat, symlink } from "node:fs/promises";
import { dirname, join, resolve } from "node:path";
import { preserveRedactedThinking, reconcileTerminalCodexItems } from "./upstream-patches";
import { INFERENCE_RETRY_PATCHES, applyInferenceRetryPolicy } from "./retry-policy";
import { ATTEMPT_PATCHES, applyAttemptPatches } from "./attempt-patches";

if (Bun.version !== "1.4.0") throw new Error("Reproducible sting-auth builds require pinned Bun 1.4.0");
const root = import.meta.dir;
const commit = "dc37184de9de44a219ddbcb3bf693b1f428d2d45";
const archive = join(root, `vendor/oh-my-pi-${commit}.tar.gz`);
const digest = createHash("sha256").update(await readFile(archive)).digest("hex");
if (digest !== "c99abbf0bc1344ea7fc3dd0c1d168971c26a9060afdfcdca451bb847588a8a08") throw new Error("Pinned upstream archive checksum mismatch");
if (process.platform !== "linux" || process.arch !== "x64") throw new Error("This pinned native artifact targets Linux x64; build on Linux x64");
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
const nativeRoot = join(modules, "pi-natives-linux-x64");
const filename = "pi_natives.linux-x64-baseline.node";
const nativeFile = join(nativeRoot, filename);
const nativeSize = (await stat(nativeFile)).size;
const outputIndex = process.argv.indexOf("--output");
const outfile = resolve(outputIndex < 0 ? join(root, "../bin/sting-auth") : process.argv[outputIndex + 1]);
await mkdir(dirname(outfile), { recursive: true });
const sourceFiles = [...new Set(["packages/ai/src/utils/leaked-thinking-stream.ts", "packages/ai/src/providers/openai-codex-responses.ts", ...INFERENCE_RETRY_PATCHES.map(patch => patch.file), ...ATTEMPT_PATCHES.map(patch => patch.file)])];
const sourceFilter = new RegExp(`(?:${sourceFiles.map(file => file.replaceAll(".", "\\.")).join("|")})$`);
const result = await Bun.build({
  entrypoints: [join(root, "main.ts")],
  target: "bun",
  compile: { outfile, target: "bun-linux-x64-baseline", autoloadDotenv: false, autoloadBunfig: false },
  minify: false,
  plugins: [{ name: "upstream-native-embed", setup(build) {
    build.onResolve({ filter: /^sting-auth:attempts$/ }, () => ({ path: join(root, "attempts.ts") }));
    build.onLoad({ filter: /embedded-addon\.js$/ }, () => ({ loader: "js", contents: `import filePath from ${JSON.stringify(nativeFile)} with { type: "file" }; export const embeddedAddon = {platformTag:"linux-x64",version:"18.8.3",files:[{variant:"baseline",filename:${JSON.stringify(filename)},size:${nativeSize},filePath}]};` }));
    build.onLoad({ filter: sourceFilter }, async ({ path }) => {
      const original = await readFile(path, "utf8");
      let contents = original;
      if (path.endsWith("/packages/ai/src/utils/leaked-thinking-stream.ts")) contents = preserveRedactedThinking(contents);
      if (path.endsWith("/packages/ai/src/providers/openai-codex-responses.ts")) contents = reconcileTerminalCodexItems(contents);
      contents = applyInferenceRetryPolicy(path, original, contents);
      contents = applyAttemptPatches(path, original, contents);
      return { loader: "ts", contents };
    });
  } }],
});
if (!result.success) throw new AggregateError(result.logs, "sting-auth compilation failed");
const patchSha256 = createHash("sha256").update(await readFile(join(root, "upstream-patches.ts"))).digest("hex");
const retryPolicySha256 = createHash("sha256").update(await readFile(join(root, "retry-policy.ts"))).digest("hex");
const attemptPatchesSha256 = createHash("sha256").update(await readFile(join(root, "attempt-patches.ts"))).digest("hex");
const patches = [
  { file: "packages/ai/src/utils/leaked-thinking-stream.ts", original_sha256: "851916b5aaa3ae92a6379178372ca4196694cd47993f89e06171980813cbf279", patch_sha256: patchSha256, purpose: "Preserve opaque and complete terminal thinking using existing source anchors" },
  { file: "packages/ai/src/providers/openai-codex-responses.ts", original_sha256: "63f575c2010893b01f4993ea43abe28f469ce2e2f4e1f9a763746091427bcac7", patch_sha256: patchSha256, purpose: "Reconcile complete final output items through the actual item initializer and preserve native output-index order" },
  ...INFERENCE_RETRY_PATCHES.map(patch => ({ file: patch.file, original_sha256: patch.originalSha256, patch_sha256: retryPolicySha256, purpose: patch.purpose })),
  ...ATTEMPT_PATCHES.map(patch => ({ file: patch.file, original_sha256: patch.originalSha256, patch_sha256: attemptPatchesSha256, purpose: patch.purpose })),
];
await Bun.write(`${outfile}.provenance.json`, JSON.stringify({ upstream: "https://github.com/can1357/oh-my-pi", commit, archive_sha256: digest, patches, bun: Bun.version, target: "bun-linux-x64-baseline", native: { version: "18.8.3", filename, sha256: createHash("sha256").update(await readFile(nativeFile)).digest("hex") }, executable_sha256: createHash("sha256").update(await readFile(outfile)).digest("hex") }, null, 2) + "\n");
console.error(`Built ${outfile}`);
