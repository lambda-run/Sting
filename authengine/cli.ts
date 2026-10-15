export const args = process.argv.slice(2);
const booleanFlags: Record<string, true> = { json: true, all: true, headless: true, "force-refresh": true, "stdio-lifetime": true, stdio: true, help: true };
const valueFlags: Record<string, true> = { store: true, config: true, broker: true, session: true, account: true, listen: true, origin: true, "token-env": true, "secret-env": true, "rejected-token-env": true, source: true, file: true, "per-account": true };
export const options: Record<string, string> = {};
const positionals: string[] = [];
export const baseArguments: string[] = [];
for (let i = 0; i < args.length; i++) {
  const arg = args[i];
  if (!arg.startsWith("--")) { positionals.push(arg); continue; }
  const flag = arg.slice(2);
  if (booleanFlags[flag]) options[flag] = "1";
  else if (flag === "base" && args[i + 1] !== undefined) baseArguments.push(args[++i]);
  else if (valueFlags[flag] && args[i + 1] !== undefined && !args[i + 1].startsWith("--")) options[flag] = args[++i];
  else { console.error(`Unknown flag or missing value: ${arg}`); process.exit(2); }
}
export const command = positionals[0] ?? "help";
const providerArgument = positionals[1];
export const provider = providerArgument === "codex" ? "openai-codex" : providerArgument === "claude" ? "anthropic" : providerArgument;
export const configPath = options.config || process.env.STING_AUTH_CONFIG;

export async function finishCli(exitCode: number): Promise<void> {
  if (!process.stdout.destroyed && !process.stdout.writableFinished) {
    await new Promise<void>(resolve => {
      const failed = () => { exitCode = 1; done(); };
      const done = () => { process.stdout.off("error", failed); resolve(); };
      process.stdout.once("error", failed);
      try { process.stdout.end(done); } catch { failed(); }
    });
  }
  process.exitCode = exitCode;
}
