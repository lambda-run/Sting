package main

import (
	"errors"
	"fmt"
	"io/fs"
	"os"
	"path/filepath"

	"github.com/lambda-run/Sting/config"
	"github.com/lambda-run/Sting/spec"
)

func init() {
	register("config", "show, check or create the configuration: sting config path|show [--json]|check [FILE]|init", runConfig)
}

// globalConfig holds the global --config and --set options; dispatch sets
// it from config.SplitGlobal before running a subcommand.
var globalConfig config.Options

// loadConfig loads the configuration for a non-interactive command and
// writes its diagnostics to stderr. ok is false after a --set problem has
// been reported; the command then exits with status 2.
func loadConfig() (cfg *config.Config, ok bool) {
	cfg, diags, err := config.Load(globalConfig)
	if err != nil {
		fmt.Fprintln(os.Stderr, "sting:", err)
		return nil, false
	}
	for _, d := range diags {
		fmt.Fprintln(os.Stderr, d)
	}
	return cfg, true
}

const configUsage = "usage: sting config path|show [--json]|check [FILE]|init"

func runConfig(args []string) int {
	if len(args) == 0 {
		fmt.Fprintln(os.Stderr, configUsage)
		return 2
	}
	switch {
	case args[0] == "check" && len(args) <= 2:
		return configCheck(args[1:])
	case args[0] == "path" && len(args) == 1:
		cfg, ok := loadConfig()
		if !ok {
			return 2
		}
		for _, f := range cfg.Files {
			fmt.Printf("%s\t%s\t%s\n", f.Layer, f.Path, f.State)
		}
		return 0
	case args[0] == "show" && len(args) == 1:
		cfg, ok := loadConfig()
		if !ok {
			return 2
		}
		os.Stdout.WriteString(cfg.TOML(true))
		return 0
	case args[0] == "show" && len(args) == 2 && args[1] == "--json":
		cfg, ok := loadConfig()
		if !ok {
			return 2
		}
		os.Stdout.Write(cfg.JSON())
		return 0
	case args[0] == "init" && len(args) == 1:
		_, ok := loadConfig()
		if !ok {
			return 2
		}
		return configInit()
	}
	fmt.Fprintln(os.Stderr, configUsage)
	return 2
}

// configCheck prints every diagnostic of all layers (or of FILE alone, as
// the user layer) on stdout; status 1 when there was any.
func configCheck(args []string) int {
	_, diags, err := config.Load(globalConfig)
	if err != nil {
		fmt.Fprintln(os.Stderr, "sting:", err)
		return 2
	}
	if len(args) == 1 {
		diags = config.CheckFile(args[0])
	}
	for _, d := range diags {
		fmt.Println(d)
	}
	if len(diags) > 0 {
		return 1
	}
	return 0
}

// configInit writes default-config.toml to the user layer's path.
func configInit() int {
	path := config.UserPath(globalConfig)
	if path == "" {
		fmt.Fprintln(os.Stderr, "sting: no user configuration file: $HOME is not set")
		return 1
	}
	err := os.MkdirAll(filepath.Dir(path), 0o700)
	if err != nil {
		fmt.Fprintln(os.Stderr, "sting:", err)
		return 1
	}
	f, err := os.OpenFile(path, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0o644)
	if errors.Is(err, fs.ErrExist) {
		fmt.Fprintf(os.Stderr, "sting: %s exists\n", path)
		return 1
	}
	if err != nil {
		fmt.Fprintln(os.Stderr, "sting:", err)
		return 1
	}
	_, err = f.WriteString(spec.DefaultConfig)
	cerr := f.Close()
	if err == nil {
		err = cerr
	}
	if err != nil {
		fmt.Fprintln(os.Stderr, "sting:", err)
		return 1
	}
	fmt.Println(path)
	return 0
}
