package main

import (
	"errors"
	"fmt"
	"os"
	"strings"

	"github.com/lambda-run/Sting/config"
	"github.com/lambda-run/Sting/host"
	"github.com/lambda-run/Sting/sandbox"
	"github.com/lambda-run/Sting/session"
	"github.com/lambda-run/Sting/types"
	"github.com/lambda-run/Sting/ui"
)

// envSandboxOptions sizes `sting env run|shell` sandboxes from the
// configuration (sandbox.size, sandbox.network).
func envSandboxOptions(conf *config.Config) sandbox.Options {
	bytes, percent, _ := config.ParseSize(conf.Sandbox.Size) // validated by config.Load
	return sandbox.Options{SizeBytes: bytes, SizePercent: percent, NoNet: !conf.Sandbox.Network}
}

// envRun is `sting env run [ENV] -- CMD [ARG...]` (spec/env.md section 9):
// CMD in a sandbox of ENV over the current directory.
func envRun(conf *config.Config, env string, argv []string) int {
	conf.Sandbox.Root = "env"
	wd, err := os.Getwd()
	if err != nil {
		return envErr(err)
	}
	return oneShot(conf, env, wd, envSandboxOptions(conf), argv, false)
}

// envShell is `sting env shell [ENV]`: a login bash on the caller's
// terminal in a sandbox of ENV over the current directory.
func envShell(conf *config.Config, env string) int {
	return envRun(conf, env, []string{"/bin/bash", "-l"})
}

// envCommit is `sting env commit AGENT [NAME]`: /commit submitted to the
// session as `sting attach` does.
func envCommit(conf *config.Config, agent, name string) int {
	line := "/commit " + agent
	if name != "" {
		line += " " + name
	}
	notice, err := submitMeta(conf, line)
	if err != nil {
		return envErr(err)
	}
	fmt.Println(notice)
	return 0
}

// submitMeta joins the session as `sting attach` finds it, submits a
// meta-command line and returns the notice it produced, or its error.
func submitMeta(conf *config.Config, line string) (string, error) {
	path, err := ui.FindSession("")
	if err != nil {
		return "", errors.New(strings.TrimPrefix(err.Error(), "attach: "))
	}
	principal := "human:" + host.UserName()
	cl, welcome, err := session.Dial(path, types.Hello{Principal: principal, Client: "sting/env", Version: Version})
	if err != nil {
		return "", err
	}
	defer cl.Close()
	if welcome.Principal != "" {
		principal = welcome.Principal
	}
	req := types.New(types.Address{Actor: principal}, types.Address{Actor: session.DefaultTarget}, "", types.Input{Text: line})
	req.Op = req.ID
	err = cl.Send(req)
	if err != nil {
		return "", err
	}
	for {
		env, err := cl.Recv()
		if err != nil {
			return "", errors.New("the session ended before answering " + line)
		}
		if env.Op != req.ID && env.Cause != req.ID {
			continue
		}
		switch b := env.Body.(type) {
		case types.Notice:
			return strings.TrimRight(b.Text, "\n"), nil
		case types.Error:
			return "", errors.New(b.Message)
		}
	}
}
