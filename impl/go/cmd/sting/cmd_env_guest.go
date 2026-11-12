package main

import (
	"errors"
	"fmt"
	"io"
	"slices"
	"strings"
	"time"

	"github.com/lambda-run/Sting/internal/vmwire"
	"github.com/lambda-run/Sting/sandbox"
	"github.com/lambda-run/Sting/types"
)

// envGuestCommand serves the env store subcommands on Darwin, where the
// host env store exists but nothing populates it: envs are the guest
// broker's named snapshots under its envs/ directory, so ls/show/diff/
// verify/gc/rollback go over the vm wire instead.
func envGuestCommand(sub string, args []string, w io.Writer) error {
	if err := sandbox.Supported(); err != nil {
		return errors.New("env guest commands need the macOS sandbox backend")
	}
	switch sub {
	case "ls":
		list, err := sandbox.GuestEnvs()
		if err != nil {
			return err
		}
		slices.SortFunc(list, func(a, b types.EnvInfo) int { return strings.Compare(a.Name, b.Name) })
		for _, e := range list {
			fmt.Fprintf(w, "%s\t%d bytes\t%d files\t%s\n", e.Name,
				e.Bytes, e.Files,
				time.Unix(e.Mtime, 0).Format("2006-01-02 15:04"))
		}
		return nil
	case "show":
		res, err := sandbox.GuestEnvManage(vmwire.EnvStat, args[0], "")
		if err != nil {
			return err
		}
		fmt.Fprintf(w, "Name: %s\nSize: %d bytes\nFiles: %d\nModified: %s\n",
			res.Name, res.Bytes, res.Files,
			time.Unix(res.Mtime, 0).Format("2006-01-02 15:04"))
		if res.Truncated {
			fmt.Fprintf(w, "(manifest truncated at %d entries)\n", len(res.Entries))
		}
		for _, e := range res.Entries {
			if e.Kind == "dir" {
				fmt.Fprintf(w, "%s/\n", e.Path)
			} else {
				fmt.Fprintf(w, "%s\t%d\n", e.Path, e.Size)
			}
		}
		return nil
	case "diff":
		res, err := sandbox.GuestEnvManage(vmwire.EnvDiff, args[0], args[1])
		if err != nil {
			return err
		}
		slices.SortFunc(res.Changes, func(a, b types.Change) int { return strings.Compare(a.Path, b.Path) })
		for _, c := range res.Changes {
			size := ""
			if c.Size > 0 {
				size = fmt.Sprintf("\t%d", c.Size)
			}
			fmt.Fprintf(w, "%s\t%s%s\n", c.Op, c.Path, size)
		}
		return nil
	case "verify":
		list, err := sandbox.GuestEnvs()
		if err != nil {
			return err
		}
		slices.SortFunc(list, func(a, b types.EnvInfo) int { return strings.Compare(a.Name, b.Name) })
		problems := 0
		for _, e := range list {
			if len(e.Problems) == 0 {
				fmt.Fprintf(w, "ok: %s\n", e.Name)
				continue
			}
			problems++
			fmt.Fprintf(w, "corrupt: %s (%s)\n", e.Name, strings.Join(e.Problems, ", "))
		}
		fmt.Fprintf(w, "%d envs checked, %d with problems\n", len(list), problems)
		if problems > 0 {
			return errors.New("env store integrity problems found")
		}
		return nil
	case "gc":
		res, err := sandbox.GuestEnvManage(vmwire.EnvGC, "", "")
		if err != nil {
			return err
		}
		for _, name := range res.Removed {
			fmt.Fprintf(w, "removed %s\n", name)
		}
		fmt.Fprintf(w, "%d entries removed\n", len(res.Removed))
		return nil
	case "rollback":
		res, err := sandbox.GuestEnvManage(vmwire.EnvRollback, args[0], "")
		if err != nil {
			return fmt.Errorf("env %s: %w", args[0], err)
		}
		fmt.Fprintf(w, "rolled back %s to the previous generation (%d bytes, %d files)\n",
			res.Name, res.Bytes, res.Files)
		return nil
	}
	return fmt.Errorf("unknown env command %q", sub)
}
