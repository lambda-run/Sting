package term

import (
	"bufio"
	"os"
	"path/filepath"
	"strings"
)

// History is the line editor's history: one entry per line in the file,
// with "\" written as "\\" and newline as "\n" so multi-line entries fit.
// Empty entries, entries starting with a space and consecutive duplicates
// are not recorded. It keeps the last max entries (history.size).
type History struct {
	path    string // "" = memory only
	max     int
	entries []string
}

// HistoryPath is $XDG_STATE_HOME/sting/history, default
// ~/.local/state/sting/history.
func HistoryPath() string {
	dir := os.Getenv("XDG_STATE_HOME")
	if dir == "" {
		home, _ := os.UserHomeDir()
		dir = filepath.Join(home, ".local", "state")
	}
	return filepath.Join(dir, "sting", "history")
}

// LoadHistory reads path (missing is fine), keeping the last max entries,
// and compacts the file when it holds more than 2*max lines. path ""
// keeps history in memory; max 0 keeps no history at all.
func LoadHistory(path string, max int) (*History, error) {
	if max <= 0 {
		return &History{}, nil
	}
	h := &History{path: path, max: max}
	if path == "" {
		return h, nil
	}
	f, err := os.Open(path)
	if os.IsNotExist(err) {
		return h, nil
	}
	if err != nil {
		return nil, err
	}
	sc := bufio.NewScanner(f)
	sc.Buffer(make([]byte, 64<<10), 4<<20)
	n := 0
	for sc.Scan() {
		n++
		h.entries = append(h.entries, unescapeHist(sc.Text()))
		if len(h.entries) > 2*max {
			h.entries = append(h.entries[:0], h.entries[len(h.entries)-max:]...)
		}
	}
	f.Close()
	err = sc.Err()
	if err != nil {
		return nil, err
	}
	if len(h.entries) > max {
		h.entries = h.entries[len(h.entries)-max:]
	}
	if n > 2*max {
		err = h.rewrite()
		if err != nil {
			return nil, err
		}
	}
	return h, nil
}

func (h *History) rewrite() error {
	var b strings.Builder
	for _, e := range h.entries {
		b.WriteString(escapeHist(e))
		b.WriteByte('\n')
	}
	tmp, err := os.CreateTemp(filepath.Dir(h.path), ".history-*")
	if err != nil {
		return err
	}
	_, err = tmp.WriteString(b.String())
	cerr := tmp.Close()
	if err == nil {
		err = cerr
	}
	if err == nil {
		err = os.Rename(tmp.Name(), h.path)
	}
	if err != nil {
		os.Remove(tmp.Name())
	}
	return err
}

// Add records an entry and appends it to the file.
func (h *History) Add(e string) error {
	if h.max == 0 || strings.TrimSpace(e) == "" || e[0] == ' ' {
		return nil
	}
	if len(h.entries) > 0 && h.entries[len(h.entries)-1] == e {
		return nil
	}
	h.entries = append(h.entries, e)
	if len(h.entries) > h.max {
		h.entries = append(h.entries[:0], h.entries[len(h.entries)-h.max:]...)
	}
	if h.path == "" {
		return nil
	}
	err := os.MkdirAll(filepath.Dir(h.path), 0o700)
	if err != nil {
		return err
	}
	f, err := os.OpenFile(h.path, os.O_WRONLY|os.O_APPEND|os.O_CREATE, 0o600)
	if err != nil {
		return err
	}
	_, err = f.WriteString(escapeHist(e) + "\n")
	cerr := f.Close()
	if err != nil {
		return err
	}
	return cerr
}

// Len is the number of entries.
func (h *History) Len() int { return len(h.entries) }

// At returns entry i (0 = oldest).
func (h *History) At(i int) string { return h.entries[i] }

func escapeHist(s string) string {
	return strings.NewReplacer(`\`, `\\`, "\n", `\n`).Replace(s)
}

func unescapeHist(s string) string {
	if strings.IndexByte(s, '\\') < 0 {
		return s
	}
	var b strings.Builder
	for i := 0; i < len(s); i++ {
		if s[i] == '\\' && i+1 < len(s) {
			i++
			if s[i] == 'n' {
				b.WriteByte('\n')
			} else {
				b.WriteByte(s[i])
			}
			continue
		}
		b.WriteByte(s[i])
	}
	return b.String()
}
