package auth

import (
	"bytes"
	"context"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

func isolate(t *testing.T) string {
	t.Helper()
	home := t.TempDir()
	t.Setenv("HOME", home)
	for _, key := range []string{"XDG_CONFIG_HOME", "CLAUDE_CONFIG_DIR", "CODEX_HOME", "ANTHROPIC_API_KEY", "STING_ANTHROPIC_API_KEY", "OPENAI_API_KEY", "STING_OPENAI_API_KEY", "STING_AUTH_CONFIG", "STING_AUTH_BROKER_URL", "STING_AUTH_BROKER_TOKEN", "STING_AUTH_GATEWAY_URL", "STING_AUTH_GATEWAY_TOKEN"} {
		t.Setenv(key, "")
	}
	t.Setenv("STING_AUTH_STORE", filepath.Join(home, "auth.db"))
	return home
}

func bundledHelper(t *testing.T) {
	t.Helper()
	path, err := filepath.Abs("../bin/sting-auth")
	if err != nil {
		t.Fatal(err)
	}
	_, err = os.Stat(path)
	if err != nil {
		t.Fatalf("build bundled engine first: make auth-helper: %v", err)
	}
	t.Setenv("STING_AUTH_HELPER", path)
}

func isolatedResolver() *Resolver {
	values := make(map[string]string)
	for _, key := range []string{"HOME", "STING_AUTH_STORE", "STING_AUTH_HELPER"} {
		values[key] = os.Getenv(key)
	}
	return NewResolverEnv(func(key string) string { return values[key] })
}

func writeFile(t *testing.T, path, data string) {
	t.Helper()
	err := os.MkdirAll(filepath.Dir(path), 0o700)
	if err != nil {
		t.Fatal(err)
	}
	err = os.WriteFile(path, []byte(data), 0o600)
	if err != nil {
		t.Fatal(err)
	}
}

func fakeJWT(claims string) string {
	encode := base64.RawURLEncoding.EncodeToString
	return encode([]byte(`{"alg":"none"}`)) + "." + encode([]byte(claims)) + "." + encode([]byte("sig"))
}

func TestEnvironmentPriorityWithoutEngine(t *testing.T) {
	isolate(t)
	t.Setenv("STING_AUTH_HELPER", "/missing-sting-auth")
	t.Setenv("ANTHROPIC_API_KEY", "ordinary")
	t.Setenv("STING_ANTHROPIC_API_KEY", "preferred")
	credential, err := NewResolver().Get(context.Background(), Anthropic)
	if err != nil || credential.Token != "preferred" || credential.Source != "env:STING_ANTHROPIC_API_KEY" {
		t.Fatalf("environment precedence: credential=%+v err=%v", credential, err)
	}
	credentials, err := NewResolver().All(context.Background(), Anthropic)
	if err != nil || len(credentials) != 1 || credentials[0].Token != "preferred" {
		t.Fatalf("environment override should not start a helper: credentials=%+v err=%v", credentials, err)
	}
}

func TestBundledLegacyImports(t *testing.T) {
	home := isolate(t)
	bundledHelper(t)
	expiry := time.Now().Add(24 * time.Hour).UnixMilli()
	claude := fmt.Sprintf(`{"claudeAiOauth":{"accessToken":"imported-access","refreshToken":"fixture-refresh-not-exported","expiresAt":%d,"accountId":"fixture-account","scopes":["user:inference","user:profile"]},"keep":true}`, expiry)
	path := filepath.Join(home, ".claude", ".credentials.json")
	writeFile(t, path, claude)
	resolver := isolatedResolver()
	defer resolver.Close()
	credential, err := resolver.Get(context.Background(), Anthropic)
	if err != nil || credential.Kind != KindOAuth || credential.Token != "imported-access" || credential.Provider != Anthropic {
		t.Fatalf("legacy import: credential=%+v err=%v", credential, err)
	}
	original, err := os.ReadFile(path)
	if err != nil || string(original) != claude {
		t.Fatalf("import changed foreign source: %v", err)
	}
	var output, diagnostic bytes.Buffer
	code := resolver.Run(context.Background(), []string{"accounts", "--json"}, nil, &output, &diagnostic)
	if code != 0 || !json.Valid(output.Bytes()) || strings.Contains(output.String(), "fixture-refresh-not-exported") || strings.Contains(output.String(), "imported-access") {
		t.Fatalf("unsafe account listing: status=%d diagnostic=%s", code, diagnostic.String())
	}
	backend := resolver.backend
	if backend == nil {
		t.Fatal("managed credential did not use the private resolver service")
	}
	updated := strings.Replace(claude, "imported-access", "updated-access", 1)
	writeFile(t, path, updated)
	credential, err = resolver.Get(context.Background(), Anthropic)
	if err != nil || credential.Token != "updated-access" || resolver.backend != backend {
		t.Fatalf("persistent resolver did not freshly import source state: credential=%+v err=%v", credential, err)
	}
	output.Reset()
	diagnostic.Reset()
	code = resolver.Run(context.Background(), []string{"logout", Anthropic, "--all"}, nil, &output, &diagnostic)
	if code != 0 {
		t.Fatalf("external logout: %s", diagnostic.String())
	}
	_, err = resolver.Get(context.Background(), Anthropic)
	if !errors.Is(err, ErrNoCredential) || resolver.backend != backend {
		t.Fatalf("persistent resolver served stale state after logout: %v", err)
	}
}

func TestBundledCodexIdentity(t *testing.T) {
	home := isolate(t)
	bundledHelper(t)
	access := fakeJWT(fmt.Sprintf(`{"exp":%d,"https://api.openai.com/auth":{"chatgpt_account_id":"fixture-account"}}`, time.Now().Add(24*time.Hour).Unix()))
	writeFile(t, filepath.Join(home, ".codex", "auth.json"), `{"tokens":{"access_token":"`+access+`","refresh_token":"fixture-refresh","account_id":"fixture-account"}}`)
	resolver := isolatedResolver()
	defer resolver.Close()
	credential, err := resolver.Get(context.Background(), OpenAI)
	if err != nil || credential.Provider != "openai-codex" || credential.AccountID != "fixture-account" {
		t.Fatalf("wire provider identity lost: credential=%+v err=%v", credential, err)
	}
}

func TestBundledProviderLifecycle(t *testing.T) {
	isolate(t)
	bundledHelper(t)
	resolver := isolatedResolver()
	defer resolver.Close()
	for _, command := range [][]string{{"providers", "--json"}, {"accounts", "--json"}, {"check", "--json"}, {"usage", "--json"}} {
		var output, diagnostic bytes.Buffer
		status := resolver.Run(context.Background(), command, nil, &output, &diagnostic)
		if status != 0 || !json.Valid(output.Bytes()) || strings.Contains(output.String(), "refresh_token") || strings.Contains(output.String(), "refreshToken") {
			t.Fatalf("%s failed or exported refresh data: status=%d diagnostic=%s", command[0], status, diagnostic.String())
		}
	}
	_, err := resolver.Get(context.Background(), "absent-provider-with-long-name")
	if err == nil {
		t.Fatal("missing provider silently resolved")
	}
}

func TestSafetyWindowAndProviderNames(t *testing.T) {
	now := time.Now()
	credential := Credential{Kind: KindOAuth, Expires: now.Add(59 * time.Second)}
	if !credential.Expired(now) {
		t.Fatal("refresh safety window omitted")
	}
	credential.Expires = now.Add(61 * time.Second)
	if credential.Expired(now) {
		t.Fatal("token outside safety window expired")
	}
	if !ValidProvider("amazon-bedrock-custom-provider-with-a-long-name") || ValidProvider("bad/provider") || ValidProvider("") {
		t.Fatal("provider syntax truncated or unsafe")
	}
	resolver := NewResolverEnv(func(string) string { return "" })
	_, err := resolver.Get(context.Background(), "")
	if err == nil || errors.Is(err, ErrNoCredential) {
		t.Fatalf("empty provider not rejected before execution: %v", err)
	}
}
