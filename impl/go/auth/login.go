package auth

import (
	"bufio"
	"context"
	"crypto/rand"
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"net/url"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"time"

	"github.com/lambda-run/Sting/llm/h1"
)

// loginSpec is one provider's PKCE authorization-code flow.
type loginSpec struct {
	provider     string
	authorize    string
	clientID     string
	redirect     string
	port         int
	path         string
	scopes       string
	verifierLen  int    // random bytes before base64url
	extra        string // extra authorize query, already encoded
	stateFn      func() string
	exchangeJSON bool
}

func randBytes(n int) []byte {
	b := make([]byte, n)
	rand.Read(b)
	return b
}

var loginSpecs = map[string]loginSpec{
	// oh-my-pi packages/catalog/src/compat/rules/auth/anthropic.kdl:6-34;
	// verifier = base64url(96 random bytes) (packages/ai/src/registry/oauth/
	// pkce.ts:5-17); state = 16 random bytes hex (registry/oauth/
	// callback-server.ts:215-222); code=true appended after the standard
	// params (registry/engine/oauth-code.ts:146-160); JSON exchange.
	Anthropic: {
		provider: Anthropic, authorize: anthropicAuthorizeURL, clientID: AnthropicClientID,
		redirect: anthropicRedirectURI, port: anthropicCallbackPort, path: "/callback",
		scopes: anthropicScopes, verifierLen: 96, extra: "code=true",
		stateFn: func() string { return hex.EncodeToString(randBytes(16)) }, exchangeJSON: true,
	},
	// openai/codex codex-rs/login/src/server.rs:586-618 (authorize params),
	// login/src/oauth/pkce.rs:14-28 (64-byte verifier), login/src/oauth/
	// authorization.rs:44-48 (32-byte base64url state), server.rs:816 (form
	// exchange). Redirect URI: oh-my-pi .../rules/auth/openai-codex.kdl:13.
	OpenAI: {
		provider: OpenAI, authorize: openaiAuthorizeURL, clientID: OpenAIClientID,
		redirect: openaiRedirectURI, port: openaiCallbackPort, path: "/auth/callback",
		scopes: openaiScopes, verifierLen: 64,
		extra:   "id_token_add_organizations=true&codex_cli_simplified_flow=true&originator=" + CodexOriginator,
		stateFn: func() string { return base64.RawURLEncoding.EncodeToString(randBytes(32)) },
	},
}

// authorizeURL builds the browser URL. Standard parameter order follows
// codex-rs/login/src/oauth/authorization.rs:21-42 and oh-my-pi
// registry/engine/oauth-code.ts:146-160.
func (s loginSpec) authorizeURL(challenge, state string) string {
	v := []string{
		"client_id=" + url.QueryEscape(s.clientID),
		"response_type=code",
		"redirect_uri=" + url.QueryEscape(s.redirect),
		"scope=" + url.QueryEscape(s.scopes),
		"code_challenge=" + challenge,
		"code_challenge_method=S256",
		"state=" + url.QueryEscape(state),
	}
	if s.extra != "" {
		v = append(v, s.extra)
	}
	return s.authorize + "?" + strings.Join(v, "&")
}

// Login runs the provider's PKCE login ("claude"/"anthropic" or
// "codex"/"openai"): it prints the authorization URL to out, waits for the
// browser redirect on the reference callback port or for the user to paste
// the redirect URL / "code#state" on in, exchanges the code and stores the
// tokens in ~/.config/sting/auth.json (0600).
func (r *Resolver) Login(ctx context.Context, provider string, in io.Reader, out io.Writer) (*Credential, error) {
	switch provider {
	case "claude":
		provider = Anthropic
	case "codex", "chatgpt":
		provider = OpenAI
	}
	spec, ok := loginSpecs[provider]
	if !ok {
		return nil, fmt.Errorf("auth: login supports claude or codex, not %q", provider)
	}
	verifier := base64.RawURLEncoding.EncodeToString(randBytes(spec.verifierLen))
	sum := sha256.Sum256([]byte(verifier))
	challenge := base64.RawURLEncoding.EncodeToString(sum[:])
	state := spec.stateFn()

	ctx, cancel := context.WithTimeout(ctx, 10*time.Minute)
	defer cancel()
	codes := make(chan [2]string, 2) // {code, state}
	ln, lerr := net.Listen("tcp", "127.0.0.1:"+strconv.Itoa(spec.port))
	if lerr == nil {
		defer ln.Close()
		go serveCallback(ctx, ln, spec.path, codes)
	}
	fmt.Fprintf(out, "Open this URL in a browser and sign in:\n\n  %s\n\n", spec.authorizeURL(challenge, state))
	if lerr != nil {
		fmt.Fprintf(out, "(callback port %d unavailable: %v)\n", spec.port, lerr)
	}
	fmt.Fprintln(out, "Waiting for the browser redirect; or paste the final redirect URL or code here and press Enter:")
	if in != nil {
		go readPasted(in, codes)
	}
	var got [2]string
	select {
	case <-ctx.Done():
		return nil, fmt.Errorf("auth: login: %w", ctx.Err())
	case got = <-codes:
	}
	code, gotState := got[0], got[1]
	if code == "" {
		return nil, errors.New("auth: login: no authorization code")
	}
	if gotState != "" && gotState != state {
		return nil, errors.New("auth: login: state mismatch (possible CSRF); try again")
	}
	var tr *tokenResponse
	var err error
	if spec.exchangeJSON {
		// oh-my-pi registry/engine/oauth-code.ts:187-207 + anthropic.kdl:19-20.
		tr, err = r.postToken(ctx, r.urls[provider], h1.Header{
			{"Content-Type", "application/json"}, {"Accept", "application/json"},
		}, jsonBody("grant_type", "authorization_code", "client_id", spec.clientID, "code", code,
			"redirect_uri", spec.redirect, "code_verifier", verifier, "state", state))
	} else {
		// codex-rs/login/src/oauth/client.rs:58-73.
		tr, err = r.postToken(ctx, r.urls[provider], h1.Header{
			{"Content-Type", "application/x-www-form-urlencoded"}, {"Accept", "application/json"},
		}, formBody("grant_type", "authorization_code", "client_id", spec.clientID, "code", code,
			"redirect_uri", spec.redirect, "code_verifier", verifier))
	}
	if err != nil {
		return nil, fmt.Errorf("auth: login exchange: %w", err)
	}
	a := account{Kind: KindOAuth, Access: tr.AccessToken, Refresh: tr.RefreshToken}
	if tr.ExpiresIn > 0 {
		a.Expires = r.now().Add(time.Duration(tr.ExpiresIn) * time.Second).UnixMilli()
	}
	if tr.Account != nil {
		a.AccountID = tr.Account.UUID
		a.Email = tr.Account.Email
	}
	if provider == OpenAI {
		idc := jwtClaims(tr.IDToken)
		a.AccountID = chatgptAccountID(idc)
		if a.AccountID == "" {
			a.AccountID = chatgptAccountID(jwtClaims(tr.AccessToken))
		}
		var email string
		json.Unmarshal(idc["email"], &email)
		a.Email = email
		exp := jwtExpiry(jwtClaims(tr.AccessToken))
		if !exp.IsZero() {
			a.Expires = exp.UnixMilli()
		}
	}
	idx, err := r.storeAccount(provider, a)
	if err != nil {
		return nil, err
	}
	r.mu.Lock()
	delete(r.cache, provider)
	delete(r.first, provider)
	r.mu.Unlock()
	c := a.credential(provider)
	c.Source = SourceSting + "#" + strconv.Itoa(idx)
	return c, nil
}

// storeAccount adds a or replaces the entry with the same account id.
func (r *Resolver) storeAccount(provider string, a account) (int, error) {
	path := r.StingPath()
	err := os.MkdirAll(filepath.Dir(path), 0o700)
	if err != nil {
		return 0, err
	}
	_, err = os.Stat(path)
	if errors.Is(err, os.ErrNotExist) {
		err = writeAtomic(path, []byte("{}\n"), 0o600)
	}
	if err != nil {
		return 0, err
	}
	idx := 0
	err = patchJSON(path, func(root map[string]json.RawMessage) error {
		var list []json.RawMessage
		raw, ok := root[provider]
		if ok {
			err := json.Unmarshal(raw, &list)
			if err != nil {
				return fmt.Errorf("auth: %s: %w", path, err)
			}
		}
		enc, err := marshalNoEscape(a)
		if err != nil {
			return err
		}
		idx = len(list)
		for i, e := range list {
			var old account
			json.Unmarshal(e, &old)
			if a.AccountID != "" && old.AccountID == a.AccountID {
				idx = i
			}
		}
		if idx == len(list) {
			list = append(list, enc)
		} else {
			list[idx] = enc
		}
		set(root, provider, list)
		return nil
	})
	if err != nil {
		return 0, err
	}
	return idx, os.Chmod(path, 0o600)
}

// serveCallback answers the OAuth redirect on ln: GET <path>?code=&state=.
func serveCallback(ctx context.Context, ln net.Listener, path string, codes chan<- [2]string) {
	go func() {
		<-ctx.Done()
		ln.Close()
	}()
	for {
		conn, err := ln.Accept()
		if err != nil {
			return
		}
		conn.SetDeadline(time.Now().Add(10 * time.Second))
		br := bufio.NewReaderSize(conn, 8<<10)
		line, err := h1.ReadLine(br, 8<<10)
		if err != nil {
			conn.Close()
			continue
		}
		f := strings.Fields(string(line))
		status, msg := "404 Not Found", "not found"
		if len(f) == 3 && f[0] == "GET" {
			u, perr := url.Parse(f[1])
			if perr == nil && u.Path == path {
				q := u.Query()
				status, msg = "200 OK", "Sting login complete. You can close this tab."
				if q.Get("error") != "" {
					status, msg = "400 Bad Request", "Login failed: "+q.Get("error")
				}
				select {
				case codes <- [2]string{q.Get("code"), q.Get("state")}:
				default:
				}
			}
		}
		fmt.Fprintf(conn, "HTTP/1.1 %s\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Length: %d\r\nConnection: close\r\n\r\n%s", status, len(msg), msg)
		conn.Close()
	}
}

// readPasted accepts a pasted redirect URL, "code#state" or a bare code.
func readPasted(in io.Reader, codes chan<- [2]string) {
	sc := bufio.NewScanner(in)
	for sc.Scan() {
		s := strings.TrimSpace(sc.Text())
		if s == "" {
			continue
		}
		u, err := url.Parse(s)
		if err == nil && u.Query().Get("code") != "" {
			s = u.Query().Get("code")
			st := u.Query().Get("state")
			select {
			case codes <- [2]string{s, st}:
			default:
			}
			return
		}
		// oh-my-pi registry/engine/oauth-code.ts:179-186: "code#state".
		code, st, _ := strings.Cut(s, "#")
		select {
		case codes <- [2]string{code, st}:
		default:
		}
		return
	}
}
