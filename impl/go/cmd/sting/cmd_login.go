package main

import (
	"fmt"
	"os"

	"github.com/lambda-run/Sting/auth"
)

func init() {
	register("login", "log in using any bundled provider; no provider lists interactive choices", runLogin)
	register("logout", "remove a provider login: sting logout PROVIDER [--all|--account ID]", authCommand("logout"))
	register("providers", "list bundled authentication providers: sting providers --json", authCommand("providers"))
	register("accounts", "list accounts without refresh tokens: sting accounts --json", authCommand("accounts"))
	register("usage", "show upstream account usage: sting usage --json", authCommand("usage"))
	register("check", "check provider authentication: sting check [PROVIDER] --json", authCommand("check"))
}

func authCommand(name string) func([]string) int {
	return func(args []string) int {
		err := auth.NewResolver().Exec(append([]string{name}, args...))
		fmt.Fprintf(os.Stderr, "sting %s: %v\n", name, err)
		return 1
	}
}

func runLogin(args []string) int {
	return authCommand("login")(args)
}
