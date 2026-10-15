// Explicitly selected only by ipc-proof.ts inside an isolated temporary HOME.
import { register as registerLocalProvider } from "./local-provider.mjs";

export function register(context) {
  registerLocalProvider({ ...context, registerOAuthProvider(provider) {
    context.registerOAuthProvider({ ...provider, async refreshToken(credential, signal) {
      if (process.env.STING_IPC_PROOF_REFRESH_ERROR === "1") throw new Error(`Isolated IPC diagnostic contains ${credential.refresh}`);
      return provider.refreshToken(credential, signal);
    } });
  } });
}
