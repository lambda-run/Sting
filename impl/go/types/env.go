package types

// Guest env management documents. On the guest sandbox backend the broker
// owns named env snapshots under <workspaceRoot>/envs; the ListEnvs and
// ManageEnv wire ops persist their result JSON where a provisioning exec
// reads it back, exactly like the diff sidecar.

// EnvInfo is one entry of the broker's ListEnvs result: real directory
// metadata — apparent byte size, non-directory entry count and the env
// dir's mtime — plus any integrity problems found while reading it.
type EnvInfo struct {
	Name     string   `json:"name"`
	Bytes    int64    `json:"bytes"`
	Files    int64    `json:"files"`
	Mtime    int64    `json:"mtime"` // unix seconds
	Problems []string `json:"problems,omitempty"`
}

// EnvList is the ListEnvs sidecar document.
type EnvList struct {
	Envs []EnvInfo `json:"envs"`
}

// EnvManifestEntry is one path row of an env's stat manifest.
type EnvManifestEntry struct {
	Path string `json:"path"`
	Kind string `json:"kind"` // "dir", "file" or "link"
	Size int64  `json:"size"`
	Mode uint32 `json:"mode"`
}

// EnvManageResult is the ManageEnv sidecar document; the action that was
// admitted selects which fields are populated.
type EnvManageResult struct {
	Action    string             `json:"action"` // "stat", "diff", "gc" or "rollback"
	Name      string             `json:"name"`
	Files     int64              `json:"files,omitempty"`
	Bytes     int64              `json:"bytes,omitempty"`
	Mtime     int64              `json:"mtime,omitempty"`
	Entries   []EnvManifestEntry `json:"entries,omitempty"`   // stat
	Changes   []Change           `json:"changes,omitempty"`   // diff
	Removed   []string           `json:"removed,omitempty"`   // gc
	Truncated bool               `json:"truncated,omitempty"` // stat manifest bound hit
	Error     string             `json:"error,omitempty"`     // the op's failure reason
}
