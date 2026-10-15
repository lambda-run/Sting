import { args, command, finishCli, options } from "./cli";
import { remoteAuthCli } from "./bridge";
import { safeResolutionError } from "./redaction";

// The host bridge owns the credential engine. Keep the complete local engine
// packaged, but initialize it only when this process actually owns credentials.
if (process.env.STING_AUTH_BRIDGE_URL && command !== "help" && !options.help) {
  let exitCode = 0;
  try { exitCode = await remoteAuthCli(args); }
  catch (error) {
    console.error(`sting-auth: ${safeResolutionError(undefined, error)}`);
    exitCode = 1;
  }
  await finishCli(exitCode);
} else {
  await import("./main");
}
