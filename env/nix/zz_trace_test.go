package nix

import (
	"io"
	"net/http"
	"testing"
	"time"
)

func TestZZTrace(t *testing.T) {
	u := "https://hydra.nixos.org/job/nixpkgs/unstable/hello.x86_64-linux/latest-finished"
	get := func(c *http.Client) time.Duration {
		t0 := time.Now()
		req, _ := http.NewRequest("GET", u, nil)
		req.Header.Set("Accept", "application/json")
		resp, err := c.Do(req)
		if err != nil {
			t.Fatal(err)
		}
		io.Copy(io.Discard, resp.Body)
		resp.Body.Close()
		return time.Since(t0)
	}
	nr := func(*http.Request, []*http.Request) error { return http.ErrUseLastResponse }
	for i := range 3 {
		t.Log("fresh conn", get(&http.Client{CheckRedirect: nr, Transport: &http.Transport{ForceAttemptHTTP2: true}}))
		_ = i
	}
	c := &http.Client{CheckRedirect: nr, Transport: &http.Transport{ForceAttemptHTTP2: true}}
	get(c)
	for range 3 {
		time.Sleep(600 * time.Millisecond)
		t.Log("reused after 600ms idle", get(c))
	}
	for range 3 {
		t.Log("reused back-to-back", get(c))
	}
}
