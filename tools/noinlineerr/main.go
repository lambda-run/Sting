// Command noinlineerr enforces Sting's Go style rule: no init statement in
// an if (`if err := f(); err != nil {` and friends). It walks Go files with
// go/ast and reports every *ast.IfStmt that has an Init.
//
//	go run ./tools/noinlineerr [dir...]   (default: .)
//
// Directories named reference, testdata or vendor, and dot-directories, are
// skipped. Exit status 1 when anything is reported.
package main

import (
	"fmt"
	"go/ast"
	"go/parser"
	"go/token"
	"io/fs"
	"os"
	"path/filepath"
	"strings"
)

func main() {
	roots := os.Args[1:]
	if len(roots) == 0 {
		roots = []string{"."}
	}
	fset := token.NewFileSet()
	bad := 0
	for _, root := range roots {
		err := filepath.WalkDir(root, func(path string, d fs.DirEntry, err error) error {
			if err != nil {
				return err
			}
			if d.IsDir() {
				return skipDir(path, d.Name(), root)
			}
			if !strings.HasSuffix(path, ".go") {
				return nil
			}
			n, perr := check(fset, path)
			if perr != nil {
				return perr
			}
			bad += n
			return nil
		})
		if err != nil {
			fmt.Fprintln(os.Stderr, "noinlineerr:", err)
			os.Exit(2)
		}
	}
	if bad > 0 {
		fmt.Fprintf(os.Stderr, "noinlineerr: %d if statement(s) with an init clause\n", bad)
		os.Exit(1)
	}
}

func skipDir(path, name, root string) error {
	if path == root {
		return nil
	}
	if strings.HasPrefix(name, ".") || name == "reference" || name == "testdata" || name == "vendor" {
		return filepath.SkipDir
	}
	return nil
}

func check(fset *token.FileSet, path string) (int, error) {
	f, err := parser.ParseFile(fset, path, nil, parser.SkipObjectResolution)
	if err != nil {
		return 0, err
	}
	n := 0
	ast.Inspect(f, func(node ast.Node) bool {
		ifs, ok := node.(*ast.IfStmt)
		if !ok || ifs.Init == nil {
			return true
		}
		fmt.Printf("%s: if with init statement; split it into its own statement\n", fset.Position(ifs.Pos()))
		n++
		return true
	})
	return n, nil
}
