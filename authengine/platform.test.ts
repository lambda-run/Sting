import { expect, test } from "bun:test";
import { readFileSync } from "node:fs";
import { join } from "node:path";
import platforms from "./platforms.json";
import { useAdjacentNativeAddon } from "./upstream-patches";

test("Make selects the pinned native filename for each supported platform", () => {
  for (const [key, pin] of Object.entries(platforms)) {
    const [os, arch] = key.split("-");
    const hostArch = arch === "x64" ? "x86_64" : os === "linux" ? "aarch64" : arch;
    const result = Bun.spawnSync(["make", "-s", "-f", "-", "show", `AUTH_HOST_OS=${os === "darwin" ? "Darwin" : "Linux"}`, `AUTH_HOST_ARCH=${hostArch}`], {
      cwd: import.meta.dir,
      stdin: Buffer.from("include platform.mk\nshow:\n\t@echo $(AUTH_NATIVE_FILENAME)\n"),
    });
    expect(result.exitCode).toBe(0);
    expect(result.stdout.toString().trim()).toBe(pin.filename);
  }
});

test("each patched loader has exactly its pinned adjacent addon", () => {
  const archive = join(import.meta.dir, "vendor/oh-my-pi-dc37184de9de44a219ddbcb3bf693b1f428d2d45.tar.gz");
  const unpack = Bun.spawnSync(["tar", "-xOf", archive, "packages/natives/native/loader-state.js"]);
  expect(unpack.exitCode).toBe(0);
  for (const pin of Object.values(platforms)) {
    const patched = useAdjacentNativeAddon(unpack.stdout.toString(), pin.filename, pin.isa);
    expect(patched).toContain(`const addonFilenames = [${JSON.stringify(pin.filename)}];`);
    expect(patched).toContain("const runtimeCandidates = ctx.candidates;");
    expect(patched).toContain("fs.realpathSync(process.execPath)");
    expect(patched).not.toContain("const embeddedCandidate = maybeExtractEmbeddedAddon(ctx, errors);");
  }
});

test("platform pins match exact optional dependency versions", () => {
  const pkg = JSON.parse(readFileSync(join(import.meta.dir, "package.json"), "utf8"));
  for (const pin of Object.values(platforms)) {
    expect(pkg.optionalDependencies[pin.package]).toBe("18.8.3");
    expect(pin.sha256).toMatch(/^[a-f0-9]{64}$/);
  }
});
