import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { createReadStream } from "node:fs";
import { readFile, realpath, stat } from "node:fs/promises";
import { dirname, join } from "node:path";
import platforms from "./platforms.json";

async function sha256(path: string): Promise<string> {
  const hash = createHash("sha256");
  for await (const chunk of createReadStream(path)) hash.update(chunk);
  return hash.digest("hex");
}

/** Validate the installed bytes, not just the source package's manifest. */
export async function verifyPackage(helper: string): Promise<void> {
  const pin = platforms[`${process.platform}-${process.arch}` as keyof typeof platforms];
  assert(pin, `No package pin for ${process.platform}-${process.arch}`);
  const executable = await realpath(helper);
  const provenance = JSON.parse(await readFile(`${executable}.provenance.json`, "utf8"));
  assert.equal(provenance.schema, 2);
  assert.equal(provenance.target, pin.target);
  assert.equal(provenance.bun, "1.4.0");
  assert.equal(provenance.native.package, pin.package);
  assert.equal(provenance.native.version, "18.8.3");
  assert.equal(provenance.native.platform, process.platform);
  assert.equal(provenance.native.arch, process.arch);
  assert.equal(provenance.native.isa, pin.isa);
  assert.equal(provenance.native.filename, pin.filename);
  assert.equal(provenance.native.packaging, "adjacent");
  assert.equal(provenance.native.source_sha256, pin.sha256);
  assert.equal(provenance.native.shipped_sha256, pin.sha256);
  const addon = join(dirname(executable), pin.filename);
  assert.equal((await stat(addon)).size, provenance.native.bytes);
  assert.equal(await sha256(addon), pin.sha256);
  assert.equal(await sha256(executable), provenance.executable_sha256);
}

if (import.meta.main) {
  assert(process.argv[2], "usage: bun authengine/package-proof.ts PATH_TO_HELPER");
  await verifyPackage(process.argv[2]);
  console.log(JSON.stringify({ ok: true, platform: `${process.platform}-${process.arch}`, package: "complete-adjacent-auth" }));
}
