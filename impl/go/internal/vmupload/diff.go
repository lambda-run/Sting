// diff.go - guest→host diff fetch: convert a guest-produced change list into
// host-Apply changes, fetching file bytes and symlink text for every entry
// the apply needs. The fetch is bounded by the same caps as capture; guest
// paths are re-validated canonically before any byte is read. This is the
// "read back" side — host Apply then verifies the baseline and publishes.
package vmupload

import (
	"fmt"

	"github.com/lambda-run/Sting/types"
)

// Fetch supplies one guest entry's content: regular-file bytes for
// Add/Modify, link text for a symlink change, or the directory marker for a
// directory entry. Mode is the destination's permission bits.
type Fetch func(path string) (content []byte, mode uint32, target string, isDir bool, err error)

// FetchChanges converts a guest diff into host-Apply changes. Ignored
// entries and deletes/opaques carry no content; Add/Modify fetch their
// bytes/link text through fetch (bounded by the capture caps). A guest
// entry that fails canonical validation or fetch refuses the whole diff.
func FetchChanges(entries []types.Change, fetch Fetch) ([]Change, error) {
	out := make([]Change, 0, len(entries))
	for _, e := range entries {
		if err := canonical(e.Path); err != nil {
			return nil, fmt.Errorf("%w: %q", ErrApply, e.Path)
		}
		if e.Ignored {
			continue
		}
		switch e.Op {
		case types.ChangeDelete:
			out = append(out, Change{Path: e.Path, Op: OpDelete})
		case types.ChangeOpaque:
			out = append(out, Change{Path: e.Path, Op: OpOpaque})
		case types.ChangeAdd, types.ChangeModify:
			op := OpAdd
			if e.Op == types.ChangeModify {
				op = OpModify
			}
			content, mode, target, isDir, err := fetch(e.Path)
			if err != nil {
				return nil, err
			}
			if e.Size > maxFileSize || len(content) > maxFileSize {
				return nil, ErrApply
			}
			out = append(out, Change{Path: e.Path, Op: op, Mode: mode,
				Content: content, Target: target, IsDir: isDir})
		default:
			return nil, fmt.Errorf("%w: op %q", ErrApply, e.Op)
		}
	}
	return out, nil
}
