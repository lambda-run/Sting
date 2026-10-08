# Reference: Sting as a shell, and TOML configuration

Sources studied for two features: running `sting` as the user's shell
(login shell, `$SHELL -c`, tmux default-shell) and the TOML config file in
the XDG config directory. `manifest.tsv` lists every item with its pinned
commit or sha256; `fetch.sh` recreates `repos/` and `docs/` (they are not
committed).

    ./reference/shell-config/fetch.sh

| Topic | Items |
|---|---|
| How bash is started as an interactive or login shell by terminals | kitty (S03), VS Code (S04); Ghostty and GNU bash are in `reference/todo` (R-rows there) |
| How the system runs the login shell | OpenSSH `session.c` (S07), tmux `spawn.c` (S08) |
| TOML | specification 1.1.0 (S01), official `toml-test` conformance suite (S02) |
| Config files of other tools | opencode (S05), alacritty (S06); Codex, Claude Code, Hermes and NAC are in `reference/todo` |
| Config locations | XDG Base Directory Specification (S09) |


## toml-test runner

`spec/config.md` requires both builds to pass the official suite. The runner needs Go 1.27, fetched automatically with network access:

    cd reference/shell-config/repos/toml-lang__toml-test
    GOTOOLCHAIN=auto go build -o ../../bin/toml-test ./cmd/toml-test
    cd - && reference/shell-config/bin/toml-test test -toml=1.1 -decoder="$PWD/bin/sting toml"