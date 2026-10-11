package store

import (
	"errors"
	"sort"
	"strconv"
)

// Tree is a root filesystem held as entries (spec/env.md section 2.5):
// manifests are applied to it and Manifest returns its tree manifest.
type Tree struct {
	nodes map[string]*node
}

type node struct {
	e    Entry
	kids map[string]struct{} // child paths of a directory
}

// NewTree returns an empty root.
func NewTree() *Tree {
	return &Tree{nodes: map[string]*node{"": {e: Entry{Type: TypeDir, Mode: 0755}, kids: map[string]struct{}{}}}}
}

// TreeFromManifest returns the tree a tree manifest describes.
func TreeFromManifest(m *Manifest) (*Tree, error) {
	if m.Kind != KindTree {
		return nil, errors.New("not a tree manifest")
	}
	t := NewTree()
	for i := range m.Entries {
		t.Set(m.Entries[i])
	}
	return t, nil
}

// Len is the number of entries (the root not counted).
func (t *Tree) Len() int { return len(t.nodes) - 1 }

// Get returns the entry at path.
func (t *Tree) Get(path string) (Entry, bool) {
	n := t.nodes[path]
	if n == nil || path == "" {
		return Entry{}, false
	}
	return n.e, true
}

// Remove deletes path and everything below it; a missing path is no-op.
func (t *Tree) Remove(path string) {
	n := t.nodes[path]
	if n == nil || path == "" {
		return
	}
	t.removeKids(n)
	delete(t.nodes, path)
	delete(t.nodes[parent(path)].kids, path)
}

func (t *Tree) removeKids(n *node) {
	for k := range n.kids {
		c := t.nodes[k]
		if c.kids != nil {
			t.removeKids(c)
		}
		delete(t.nodes, k)
	}
	if n.kids != nil {
		n.kids = map[string]struct{}{}
	}
}

// ensureDir makes path a directory, creating missing ancestors (and path
// itself) as d 0755 and replacing a non-directory on the way.
func (t *Tree) ensureDir(path string) *node {
	n := t.nodes[path]
	if n != nil && n.e.Type == TypeDir {
		return n
	}
	if n != nil {
		t.Remove(path)
	}
	p := t.ensureDir(parent(path))
	n = &node{e: Entry{Type: TypeDir, Mode: 0755, Path: path}, kids: map[string]struct{}{}}
	t.nodes[path] = n
	p.kids[path] = struct{}{}
	return n
}

// Set sets the d, f or l entry e.Path (replacing whatever was there,
// including a subtree when the type changes; a directory that stays a
// directory keeps its contents and takes the new mode). Missing
// ancestors are created as d 0755.
func (t *Tree) Set(e Entry) {
	n := t.nodes[e.Path]
	if n != nil && n.e.Type == TypeDir && e.Type == TypeDir {
		n.e = e
		return
	}
	if n != nil {
		t.Remove(e.Path)
	}
	p := t.ensureDir(parent(e.Path))
	n = &node{e: e}
	if e.Type == TypeDir {
		n.kids = map[string]struct{}{}
	}
	t.nodes[e.Path] = n
	p.kids[e.Path] = struct{}{}
}

// Apply applies a package or layer manifest in entry order: w removes
// PATH and its subtree, o removes PATH's subtree and makes PATH a
// directory with MODE, d/f/l set PATH.
func (t *Tree) Apply(m *Manifest) error {
	for i := range m.Entries {
		e := m.Entries[i]
		switch e.Type {
		case TypeWhiteout:
			t.Remove(e.Path)
		case TypeOpaque:
			n := t.nodes[e.Path]
			if n != nil && n.e.Type == TypeDir {
				t.removeKids(n)
			}
			e.Type = TypeDir
			t.Set(e)
		case TypeDir, TypeFile, TypeSymlink:
			t.Set(e)
		default:
			return errors.New("invalid entry type at " + strconv.Quote(e.Path))
		}
	}
	return nil
}

// Paths returns every entry path sorted by bytes.
func (t *Tree) Paths() []string {
	ps := make([]string, 0, len(t.nodes)-1)
	for p := range t.nodes {
		if p != "" {
			ps = append(ps, p)
		}
	}
	sort.Strings(ps)
	return ps
}

// Manifest returns the complete tree manifest.
func (t *Tree) Manifest() *Manifest {
	ps := t.Paths()
	m := &Manifest{Kind: KindTree, Entries: make([]Entry, len(ps))}
	for i, p := range ps {
		m.Entries[i] = t.nodes[p].e
	}
	return m
}

// Change is one line of a tree difference: 'A' (only in B), 'D' (only
// in A) or 'M' (type, mode, size, content or target differ).
type Change struct {
	Op   byte
	Path string
}

// DiffTrees compares two sorted tree manifests by path.
func DiffTrees(a, b *Manifest) []Change {
	var out []Change
	i, j := 0, 0
	for i < len(a.Entries) || j < len(b.Entries) {
		switch {
		case j == len(b.Entries) || (i < len(a.Entries) && a.Entries[i].Path < b.Entries[j].Path):
			out = append(out, Change{'D', a.Entries[i].Path})
			i++
		case i == len(a.Entries) || b.Entries[j].Path < a.Entries[i].Path:
			out = append(out, Change{'A', b.Entries[j].Path})
			j++
		default:
			if !sameEntry(&a.Entries[i], &b.Entries[j]) {
				out = append(out, Change{'M', a.Entries[i].Path})
			}
			i++
			j++
		}
	}
	return out
}

func sameEntry(x, y *Entry) bool {
	return x.Type == y.Type && x.Mode == y.Mode && x.Size == y.Size && x.Sum == y.Sum && x.Target == y.Target
}
