// Explicitly selected only by terminal-proof.ts; no production provider registration.
export function register({ storage }) {
  const base = process.env.STING_PROOF_PROVIDER;
  if (!base || !base.startsWith("http://127.0.0.1:")) throw new Error("Isolated quota endpoint required");
  storage.usage.setProvider("anthropic", {
    id: "anthropic", validatesCredentials: true,
    async fetchUsage(params, context) {
      const response = await context.fetch(`${base}/usage`, { signal: params.signal, headers: { Authorization: `Bearer ${params.credential.apiKey ?? params.credential.accessToken}` } });
      if (!response.ok) throw new Error("Isolated quota usage fetch failed");
      return response.json();
    },
  });
}
