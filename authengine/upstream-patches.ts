import { createHash } from "node:crypto";

/** Restore an upstream projector omission without replacing provider/auth hooks. */
export function preserveRedactedThinking(source: string): string {
  const sha256 = createHash("sha256").update(source).digest("hex");
  if (sha256 !== "851916b5aaa3ae92a6379178372ca4196694cd47993f89e06171980813cbf279") throw new Error("Pinned leaked-thinking projector changed; review the redacted-thinking preservation patch");
  const anchor = "\t\tanchored.sort((left, right) => left.sourceIndex - right.sourceIndex || left.order - right.order);";
  if (!source.includes(anchor)) throw new Error("Pinned opaque-content reconciliation anchor is missing");
  const preserve = [
    "\t\t// Redacted reasoning has no delta/end event, so the projector never saw it.",
    "\t\t// Retain the provider's exact opaque payload in its original source order.",
    "\t\tfor (let srcIndex = 0; srcIndex < message.content.length; srcIndex++) {",
    "\t\t\tconst content = message.content[srcIndex];",
    "\t\t\tif (content?.type !== \"redactedThinking\") continue;",
    "\t\t\tanchored.push({ block: structuredClone(content), sourceIndex: srcIndex, order: srcIndex });",
    "\t\t}",
    anchor,
  ].join("\n");
  const endSignature = "\tthinkingEnd(srcIndex: number, signature: string | undefined): void {";
  const unprojected = "\t\t\tif (signature) this.#projectSignedThinking(srcIndex, \"\", signature);";
  const endCall = "\t\t\t\t\t\t\tblock?.type === \"thinking\" ? block.thinkingSignature : undefined,\n\t\t\t\t\t\t);";
  const finishCall = "\t\t\tthis.thinkingEnd(srcIndex, block?.type === \"thinking\" ? block.thinkingSignature : undefined);";
  if (!source.includes(endSignature) || !source.includes(unprojected) || !source.includes(endCall) || !source.includes(finishCall)) throw new Error("Pinned complete-thinking reconciliation anchors are missing");
  const reconcile = [
    "\t\t\tif (signature) this.#projectSignedThinking(srcIndex, thinking ?? \"\", signature);",
    "\t\t\telse if (thinking) { this.thinking(srcIndex, thinking, undefined); this.thinkingEnd(srcIndex, signature); }",
  ].join("\n");
  const tailAnchor = "\t\tif (signature !== undefined) {\n\t\t\t(this.#partial.content[index] as ThinkingContent).thinkingSignature = signature;";
  const tail = [
    "\t\tif (thinking !== undefined) {",
    "\t\t\tconst current = this.#partial.content[index] as ThinkingContent;",
    "\t\t\tconst tail = thinking.slice(current.thinking.length);",
    "\t\t\tif (tail) this.thinking(srcIndex, tail, signature);",
    "\t\t}",
    tailAnchor,
  ].join("\n");
  if (!source.includes(tailAnchor)) throw new Error("Pinned thinking-tail reconciliation anchor is missing");
  return source.replace(anchor, preserve)
    .replace(endSignature, "\tthinkingEnd(srcIndex: number, signature: string | undefined, thinking?: string): void {")
    .replace(unprojected, reconcile)
    .replace(endCall, "\t\t\t\t\t\t\tblock?.type === \"thinking\" ? block.thinkingSignature : undefined,\n\t\t\t\t\t\t\tblock?.type === \"thinking\" ? block.thinking : event.content,\n\t\t\t\t\t\t);")
    .replace(finishCall, "\t\t\tthis.thinkingEnd(srcIndex, block?.type === \"thinking\" ? block.thinkingSignature : undefined, block?.type === \"thinking\" ? block.thinking : undefined);")
    .replace(tailAnchor, tail);
}

/** Final item payloads are authoritative even when incremental events were absent. */
export function reconcileTerminalCodexItems(source: string): string {
  const sha256 = createHash("sha256").update(source).digest("hex");
  if (sha256 !== "63f575c2010893b01f4993ea43abe28f469ce2e2f4e1f9a763746091427bcac7") throw new Error("Pinned Codex parser changed; review terminal-item reconciliation patch");
  const lookup = "\t\tconst entry = (itemId ? runtime.openItems.get(itemId) : null) ?? runtime.openItemForEvent(rawEvent);";
  const initialize = [
    "\t\tlet entry = (itemId ? runtime.openItems.get(itemId) : null) ?? runtime.openItemForEvent(rawEvent);",
    "\t\tif (!entry) {",
    "\t\t\tconst outputIndex = typeof rawEvent.output_index === \"number\" ? rawEvent.output_index : undefined;",
    "\t\t\tconst completed = runtime.nativeOutputEntries.find(candidate => candidate.nativeOutputItem &&",
    "\t\t\t\t(itemId ? candidate.itemId === itemId : outputIndex !== undefined && candidate.outputIndex === outputIndex));",
    "\t\t\tif (completed) return;",
    "\t\t\t// Reuse the real item initializer, then finalize from the complete provider payload.",
    "\t\t\tthis.#handleStreamEvent({ ...rawEvent, type: \"response.output_item.added\", item }, undefined);",
    "\t\t\tentry = (itemId ? runtime.openItems.get(itemId) : null) ?? runtime.openItemForEvent(rawEvent);",
    "\t\t}",
  ].join("\n");
  const completedAnchor = "\t#handleResponseCompleted(rawEvent: Record<string, unknown>): void {\n\t\tconst { runtime, model, output } = this;";
  const completed = [
    completedAnchor,
    "\t\tconst terminalResponse = rawEvent.response;",
    "\t\tif (terminalResponse && typeof terminalResponse === \"object\" && \"output\" in terminalResponse && Array.isArray(terminalResponse.output)) {",
    "\t\t\tfor (const [output_index, item] of terminalResponse.output.entries()) {",
    "\t\t\t\tif (item && typeof item === \"object\" && !Array.isArray(item)) this.#handleOutputItemDone({ item, output_index });",
    "\t\t\t}",
    "\t\t}",
  ].join("\n");
  const order = "\t\tconst ordered: Array<Record<string, unknown>> = [];\n\t\tfor (const entry of this.nativeOutputEntries) {";
  const ordered = "\t\tconst ordered: Array<Record<string, unknown>> = [];\n\t\tthis.nativeOutputEntries.sort((left, right) => (left.outputIndex ?? Number.MAX_SAFE_INTEGER) - (right.outputIndex ?? Number.MAX_SAFE_INTEGER));\n\t\tfor (const entry of this.nativeOutputEntries) {";
  if (!source.includes(lookup) || !source.includes(completedAnchor) || !source.includes(order)) throw new Error("Pinned Codex reconciliation anchors are missing");
  return source.replace(lookup, initialize).replace(completedAnchor, completed).replace(order, ordered);
}

/** Keep the upstream binding/validation path, but load only the packaged adjacent addon. */
export function useAdjacentNativeAddon(source: string, filename = "pi_natives.linux-x64-baseline.node", isa = "baseline"): string {
  const sha256 = createHash("sha256").update(source).digest("hex");
  if (sha256 !== "9288d96bebda7acc59251e6ebeaddd107b2dcfc2fedd9b7fd1a2e60f70a1d3d9") throw new Error("Pinned native loader changed; review adjacent-addon packaging");
  const contextStart = source.indexOf("/**\n * Initialize the loader context:");
  const contextEnd = source.indexOf("\nexport function loadNative()", contextStart);
  const helpStart = source.indexOf("function buildHelpMessage(ctx) {");
  const helpEnd = source.indexOf("\n/**\n * Initialize the loader context:", helpStart);
  const staging = [
    "\tconst embeddedCandidate = maybeExtractEmbeddedAddon(ctx, errors);",
    "\tconst stagedCandidate = embeddedCandidate ? null : maybeStageNodeModulesAddon(ctx, errors);",
    "\tconst prepended = [embeddedCandidate, stagedCandidate].filter(c => typeof c === \"string\");",
    "\tconst runtimeCandidates = prepended.length > 0 ? [...prepended, ...ctx.candidates] : ctx.candidates;",
  ].join("\n");
  const cleanup = "\t        cleanupStaleNativeVersions({ nativesDir: ctx.nativesDir, currentVersion: ctx.packageVersion });";
  if (contextStart < 0 || contextEnd < 0 || helpStart < 0 || helpEnd < 0 || !source.includes(staging) || !source.includes(cleanup)) throw new Error("Pinned adjacent native loader anchors are missing");
  const context = [
    "/** Resolve only the pinned unchanged platform addon beside the real executable. */",
    "export function initLoaderContext() {",
    "\tconst execDir = path.dirname(fs.realpathSync(process.execPath));",
    "\tconst platformTag = `${process.platform}-${process.arch}`;",
    "\tconst packageVersion = packageJson.version;",
    `\tconst addonFilenames = [${JSON.stringify(filename)}];`,
    "\treturn {",
    "\t\tplatformTag, packageVersion,",
    "\t\tnativeDir: execDir, leafPackageDir: null, versionedDir: execDir, nativesDir: execDir,",
    "\t\tisCompiledBinary: true, stageFromNodeModules: false, isWorkspaceLoad: false,",
    `\t\tselectedVariant: ${isa === "baseline" ? '"baseline"' : "null"}, addonFilenames,`,
    `\t\taddonLabel: platformTag + ${JSON.stringify(` (${isa}, adjacent package)`)},`,
    "\t\tcandidates: addonFilenames.map(filename => path.join(execDir, filename)),",
    "\t};",
    "}",
    "",
  ].join("\n");
  const help = [
    "function buildHelpMessage(ctx) {",
    "\treturn `Install the complete sting-auth package, including the unchanged @oh-my-pi/pi-natives@${ctx.packageVersion} platform addon at ${ctx.candidates[0]}.`;",
    "}",
    "",
  ].join("\n");
  return (source.slice(0, helpStart) + help + context + source.slice(contextEnd))
    .replace(staging, "\tconst runtimeCandidates = ctx.candidates;")
    .replace(cleanup, "");
}
