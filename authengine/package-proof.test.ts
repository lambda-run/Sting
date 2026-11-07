import { expect, test } from "bun:test";
import { link, mkdtemp, readFile, rm, unlink, writeFile } from "node:fs/promises";
import { tmpdir } from "node:os";
import { dirname, join } from "node:path";
import platforms from "./platforms.json";
import { verifyPackage } from "./package-proof";

test("staged package verifies; altered provenance and missing addon are rejected", async () => {
  const pin = platforms[`${process.platform}-${process.arch}` as keyof typeof platforms];
  expect(pin).toBeDefined();
  const original = join(import.meta.dir, "../bin/sting-auth");
  const directory = await mkdtemp(join(tmpdir(), "sting auth package "));
  const staged = join(directory, "sting-auth");
  try {
    // Hardlink immutable inputs; never modify their contents or permissions.
    await link(original, staged);
    await link(join(dirname(original), pin.filename), join(directory, pin.filename));
    const provenance = JSON.parse(await readFile(`${original}.provenance.json`, "utf8"));
    await writeFile(`${staged}.provenance.json`, JSON.stringify(provenance));
    await verifyPackage(staged);
    provenance.native.shipped_sha256 = "0".repeat(64);
    await writeFile(`${staged}.provenance.json`, JSON.stringify(provenance));
    await expect(verifyPackage(staged)).rejects.toThrow();
    provenance.native.shipped_sha256 = pin.sha256;
    await writeFile(`${staged}.provenance.json`, JSON.stringify(provenance));
    await unlink(join(directory, pin.filename));
    await expect(verifyPackage(staged)).rejects.toThrow();
  } finally {
    await rm(directory, { recursive: true, force: true });
  }
});
