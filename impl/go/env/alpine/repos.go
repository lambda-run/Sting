package alpine

import (
	"strings"

	"github.com/lambda-run/Sting/env/alpine/recipe"
)

// Keep the installer API backed by the same portable parser as config.
const (
	TypeV2   = recipe.TypeV2
	TypeNDX  = recipe.TypeNDX
	MaxRepos = recipe.MaxRepos
	MaxTags  = recipe.MaxTags
)

type Repo = recipe.Repo
type RepoError = recipe.RepoError

func ReleaseDir(release string) string  { return recipe.ReleaseDir(release) }
func IsRepositoryName(elem string) bool { return recipe.IsRepositoryName(elem) }
func ExpandRepositories(elems []string, mirror, release, arch string) ([]Repo, []RepoError, error) {
	return recipe.ExpandRepositories(elems, mirror, release, arch)
}
func RepositoriesFile(elems []string, mirror, release string) string {
	return recipe.RepositoriesFile(elems, mirror, release)
}
func Arch(machine string) (string, error) { return recipe.Arch(machine) }

func localPath(u string) string { return strings.TrimPrefix(u, "file://") }
