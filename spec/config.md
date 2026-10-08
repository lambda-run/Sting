# Configuration (normative)

Sting reads TOML 1.1.0 configuration files. Both implementations parse with their own decoder (no third-party code, decision 7), which must pass the official `toml-test` suite for TOML 1.1.0 (218 valid, 494 invalid documents) and produce byte-identical output to the other build on every suite file (`sting toml`, below). The default values are [`default-config.toml`](default-config.toml), embedded verbatim by both builds; it doubles as the documented template that `sting config init` writes.

## Layers

Each layer is a TOML table; later layers win. Lowest precedence first:

1. **Defaults**: `spec/default-config.toml`.
2. **System**: `<dir>/sting/config.toml` for each `<dir>` in `$XDG_CONFIG_DIRS` (`:`-separated; unset or empty means `/etc/xdg`). Entries that are not absolute paths are ignored, as the XDG Base Directory Specification requires. The first directory is the most important, so the files are applied from the last directory to the first.
3. **User**: `$XDG_CONFIG_HOME/sting/config.toml`, where an unset, empty or relative `$XDG_CONFIG_HOME` means `$HOME/.config`. `--config FILE`, else `$STING_CONFIG` when non-empty, names a different file for this layer.
4. **Environment**: the variables in the key table below (`STING_MODEL`, `STING_*_BASE_URL`), each only when set and non-empty.
5. **`--set KEY=VALUE`**, repeatable, applied in command-line order.
6. **Command-line flags** of the running command (`--model`, `--no-sandbox`, `--no-net`, `--no-judge`, `--size`, `--listen`, `--per-account`).

Merging: a table merges key by key into the table below it, recursively; any other value (string, integer, boolean, array) replaces the lower value whole. An array therefore replaces, never appends: `hooks.f6 = []` empties slot 6.

There is no project-local configuration. Sting is a shell that moves between directories; a repository must not be able to change the hooks, model endpoints or sandboxing of the shell that enters it.

Secrets are never configuration: API keys and tokens stay in the environment, `~/.config/sting/auth.json` and the Claude/Codex logins (`spec/protocol.md` section 6).

## Keys

Types are exact (an integer is not accepted for a string, nor a float for an integer).

| Key | Type | Default | Valid values | Env | Flag |
| --- | --- | --- | --- | --- | --- |
| `model` | string | `anthropic/claude-haiku-4-5` | `anthropic/<id>` or `openai/<id>`, `<id>` non-empty | `STING_MODEL` | `--model` |
| `agent.max_tokens` | integer | 16384 | 1 to 1000000 | | |
| `agent.bash_timeout` | integer | 120 | 1 to 1800 (seconds) | | |
| `judge.enabled` | boolean | true | | | `--no-judge` (`sting ask`) |
| `judge.model` | string | `""` | `""` (the agent's model) or a model as above | | |
| `judge.spec_checks` | boolean | true | | | |
| `judge.max_failures` | integer | 5 | 1 to 100 | | |
| `sandbox.enabled` | boolean | true | | | `--no-sandbox` |
| `sandbox.network` | boolean | true | | | `--no-net` |
| `sandbox.size` | string | `"50%"` | `N%` with N from 1 to 100, or `N` bytes with an optional `k`, `M`, `G` or `T` suffix (1024-based), N ≥ 1 | | `--size` (`sting sandbox`) |
| `providers.anthropic.base_url` | string | `https://api.anthropic.com` | starts with `http://` or `https://` | `STING_ANTHROPIC_BASE_URL` | |
| `providers.openai.base_url` | string | `https://api.openai.com` | as above | `STING_OPENAI_BASE_URL` | |
| `providers.codex.base_url` | string | `https://chatgpt.com/backend-api/codex` | as above | `STING_CODEX_BASE_URL` | |
| `proxy.listen` | string | `127.0.0.1:8787` | `host:port`, port 1 to 65535, IPv6 hosts in brackets | | `--listen` |
| `proxy.per_account` | integer | 4 | 1 to 64 | | `--per-account` |
| `history.size` | integer | 1000 | 0 to 100000 (0 keeps no history) | | |
| `hooks.f1` … `hooks.f10` | string or array of strings | see defaults | each element a valid action (`spec/protocol.md` section 5) | | |
| `hooks.on.shell.fail`, `hooks.on.shell.done`, `hooks.on.llm.done`, `hooks.on.agent.done`, `hooks.on.agent.failed` | string or array of strings | unset | as above | | |

Where each value is used:

- `model`: the default agent's model in `sting`/`sting serve` (also `/model`), `sting ask` and `sting llm`.
- `agent.*`: every agent's model calls (`max_tokens`) and its bash tool's default timeout when a call gives none.
- `judge.enabled = false`: `done` is checked mechanically only, for every agent of the session or task. `judge.model`: the model of the verifier and rubric calls. `judge.spec_checks = false`: no verifier call and no checks; the rubric call still runs. `judge.max_failures`: the failed-verdict limit of section 10.
- `sandbox.*`: every agent the session or `sting ask` starts, and `sting sandbox` (`size`, `network`).
- `providers.*.base_url`: the model adapters and `sting proxy`'s upstreams.
- `proxy.*`: `sting proxy` defaults.
- `history.size`: the line editor's persistent history.
- `hooks`: the ten hotkey slots and the event hooks (`spec/protocol.md` section 5). A string is a one-action stack; an array lists the stack bottom to top.

## Diagnostics

Configuration problems never stop Sting (it may be the login shell): the bad part is skipped and the rest applies. Each problem is one line:

    <where>: <severity>: <message>

`<where>` is `<path>:<line>:<col>` for something in a file (line and column 1-based, column in code points, pointing at the key as written, or at the error position for syntax errors), `<path>` for a file that cannot be read, `$NAME` for an environment variable. Severity and effect:

| Problem | Severity | Effect | Message |
| --- | --- | --- | --- |
| file unreadable (other than missing) | error | layer empty | the system error, e.g. `permission denied` |
| explicitly named file (`--config`, `$STING_CONFIG`) missing | error | layer empty | `no such file` |
| TOML syntax error | error | layer empty | the decoder's message (`sting toml` below) |
| unknown key | warning | key ignored | `unknown key "<path>"`, plus ` (did you mean "<known path>"?)` when a known path is within Levenshtein distance 2 of `<path>` (code points; ties go to the first in table order) |
| wrong type | error | key ignored | `<path>: expected <type>, got <type>` with types `string`, `integer`, `float`, `boolean`, `datetime`, `array`, `table` |
| invalid value | error | key ignored | `<path>: <reason>` (below) |

The unknown key reported is the shortest unknown prefix: an unknown table `[providers.mistral]` gives one warning for `providers.mistral`. Reasons for invalid values: `"<v>" is not anthropic/<id> or openai/<id>`; `must be between <min> and <max>, got <n>`; `"<v>" is not a size (N%, or bytes with an optional k, M, G or T suffix)`; `"<v>" is not an http:// or https:// URL`; `"<v>" is not host:port`; for hooks, the hook parser's message (`unknown builtin "x"`, `empty shell command`, `empty prompt`, `action must start with builtin:, shell: or llm:`), with `[<i>]` after the path for an array element (`hooks.f6[1]: …`).

Diagnostics come in layer order, then position. The interactive terminal shows them (errors red, warnings yellow) above the first prompt; every other command writes them to stderr when it starts. `--set` is the exception: any problem with a `--set` argument (no `=`, an invalid key, an unknown key, a wrong type or value) prints `sting: --set <arg>: <message>` and exits with status 2.

`--set KEY=VALUE`: `KEY` is a TOML key, dotted, with bare or quoted segments (`hooks.on.shell.fail`, `providers.openai.base_url`); `VALUE` is parsed as the TOML value of `KEY = VALUE`; if that is not valid TOML, `VALUE` is used as a string verbatim, so `--set model=openai/gpt-5.5` works without quotes.

## Commands

`--config FILE` and `--set KEY=VALUE` (also `--config=FILE`, `--set=KEY=VALUE`) are global options: they come before the subcommand (`sting --set judge.enabled=false ask "task"`) or before the terminal's own options.

- `sting config path` — one line per file layer in precedence order, tab-separated: layer (`default`, `system`, `user`), path (`(built in)` for the defaults), state (`loaded`, `missing`, `invalid`).
- `sting config show` — the effective configuration as TOML: tables and keys in the order of `default-config.toml` (hook slots `f1`…`f10`, event hooks `shell.fail`, `shell.done`, `llm.done`, `agent.done`, `agent.failed`, each only when set), every table header even when empty, a blank line before each header, and after each value two spaces and `# <source>`: `default`, `<path>:<line>`, `$NAME` or `--set`. Strings are basic strings escaping `"` `\` and control characters (`\b \t \n \f \r`, others `\u00XX` with uppercase hex); arrays as `["a", "b"]`.
- `sting config show --json` — the effective configuration as canonical tagged JSON (the `sting toml` format), no sources.
- `sting config check [FILE]` — validate all layers (or only `FILE`, as the user layer); print the diagnostics on stdout; exit 1 if there were any, else print nothing and exit 0.
- `sting config init` — write `default-config.toml` verbatim to the user layer's path (creating its directory with mode 0700 if missing; the file gets 0644) and print the path; if the file exists print `sting: <path> exists` and exit 1.
- `sting toml` — read TOML on stdin; on success print canonical tagged JSON on stdout and exit 0; on invalid input print `<line>:<col>: <message>` on stderr and exit 1. This is the `toml-test` decoder interface. Canonical tagged JSON: object keys sorted by UTF-8 bytes; scalars `{"type":T,"value":S}`; integers in decimal; floats as Go's `strconv.FormatFloat(v,'g',-1,64)` with `inf`, `-inf`, `nan`; datetimes with `T`, uppercase `Z`, seconds always and the fraction digits as written (at most 9); strings escape `\" \\ \b \f \n \r \t` and other U+0000–U+001F and U+007F as `\u00xx` (lowercase hex), everything else raw UTF-8.

## Conformance

- `reference/shell-config/bin/toml-test test -toml=1.1 -decoder="<bin>/sting toml"` passes every test for both builds (`reference/shell-config/README.md` builds the runner).
- For every file in the suite's `files-toml-1.1.0`, the C build's stdout and stderr equal the Go build's byte for byte.
- `spec/vectors/config/<case>/` holds layered loader cases: optional `system.toml`, `user.toml`, `env` (`NAME=VALUE` lines) and `args` (one argument per line, inserted before `config show --json`), with the expected `stdout`, `stderr` (`@SYSTEM@` and `@USER@` stand for the two file paths) and `status` (default 0). `spec/vectors/config/run.sh <sting binary>` runs every case in a clean environment (temporary `HOME`, `XDG_CONFIG_HOME`, `XDG_CONFIG_DIRS`) and both builds' test suites run it. The Go build generates the expected files; the C build must reproduce them.
