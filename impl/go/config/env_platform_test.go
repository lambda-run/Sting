package config

import (
	"os/exec"
	"strings"
	"testing"
)

func TestMachineMatchesKernel(t *testing.T) {
	// Check real kernel metadata, not GOARCH (which can describe a translated
	// executable) or an inferred guest architecture. Use no shell or PATH lookup.
	b, err := exec.Command("/usr/bin/uname", "-m").Output()
	if err != nil {
		t.Fatal(err)
	}
	got, want := machine(), strings.TrimSpace(string(b))
	if got == "" || got != want {
		t.Fatalf("machine() = %q, uname -m = %q", got, want)
	}
}
