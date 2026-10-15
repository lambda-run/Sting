// Loaded only by proof.ts in an isolated HOME; never registered by production defaults.
export function register({ storage, registerOAuthProvider }) {
  const base = process.env.STING_PROOF_PROVIDER;
  if (!base || !base.startsWith("http://127.0.0.1:")) throw new Error("Local proof endpoint is required");
  registerOAuthProvider({
    id: "sting-local-proof", name: "Isolated lifecycle proof",
    async login(callbacks) {
      const response = await fetch(`${base}/login`, { signal: callbacks.signal });
      if (!response.ok) throw new Error("Local login failed");
      return response.json();
    },
    async refreshToken(credential, signal) {
      const response = await fetch(`${base}/token`, { method: "POST", signal, headers: { "Content-Type": "application/json" }, body: JSON.stringify({ refresh_token: credential.refresh }) });
      if (!response.ok) throw new Error(`Local token endpoint returned ${response.status}`);
      return response.json();
    },
    getApiKey(credential) { return credential.access; },
  });
  storage.usage.setProvider("sting-local-proof", {
    id: "sting-local-proof", validatesCredentials: true,
    async fetchUsage(params, context) {
      const response = await context.fetch(`${base}/usage`, { signal: params.signal, headers: { Authorization: `Bearer ${params.credential.accessToken}` } });
      if (!response.ok) throw new Error(`Local usage endpoint returned ${response.status}`);
      return response.json();
    },
  });
}
