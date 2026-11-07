package alpine

import (
	"math/rand/v2"
	"testing"

	"github.com/lambda-run/Sting/env/alpine/recipe"
)

func TestPortableWorldParserMatchesDatabase(t *testing.T) {
	check := func(s string) {
		t.Helper()
		db := NewDatabase("")
		_, valid := db.ParseDep(s, true)
		// The original world validator also explicitly rejected empty input.
		valid = valid && s != ""
		got := recipe.ParseWorldDep(s) == nil
		if got != valid {
			t.Fatalf("%q: recipe=%v database=%v", s, got, valid)
		}
	}
	for _, s := range []string{"", " ", "!", "@", "a@", "a@tag@other", "a><hash", "a \n", "a\tb", "\x00", "a=1\x00"} {
		check(s)
	}
	rng := rand.New(rand.NewPCG(43, 712))
	const alphabet = "abc019!@<>=~.-_ \n\t\x00"
	for range 20000 {
		b := make([]byte, rng.IntN(32))
		for i := range b {
			b[i] = alphabet[rng.IntN(len(alphabet))]
		}
		check(string(b))
	}
}
