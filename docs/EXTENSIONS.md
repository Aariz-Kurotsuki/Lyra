# Lyra extensions (.ly)

Lyra loads small declarative `.ly` manifests from extension directories.
They contain no executable code and never perform network access. Two kinds
exist:

- **`language`** — adds syntax highlighting, comment prefix and file matching.
- **`host`** — maps a git remote host to repository/file web URLs.

The older `.ate` suffix is no longer loaded.

## Where extensions live

Search order (later entries override earlier ones by `id`):

1. `ATLAS_EDIT_EXTENSIONS` — colon-separated directories; when set, replaces
   the default directories.
2. System data dirs from `XDG_DATA_DIRS` (default `/usr/local/share` and
   `/usr/share`) under `atlas-edit/extensions/`.
3. User data dir `$XDG_DATA_HOME/atlas-edit/extensions/` (default
   `~/.local/share/atlas-edit/extensions/`).
4. User config dir `$XDG_CONFIG_HOME/atlas-edit/extensions/` (default
   `~/.config/atlas-edit/extensions/`).

Only files ending in `.ly` are read, sorted by name. Limits: 32 KiB per
file, 256 files scanned per directory, 64 extensions loaded. Malformed files
and unknown keys are ignored/skipped safely; the first `format=1` line is
required. Restart Lyra after adding or editing an extension. Try a directory
without installing anything:

```sh
ATLAS_EDIT_EXTENSIONS=/path/to/extensions atlas-edit file.bx
```

## File syntax

Plain UTF-8 key=value lines:

- Blank lines and lines starting with `#` are comments.
- `format=1` is required.
- `kind=language` or `kind=host` is required.
- `id` is required: `[A-Za-z0-9_-]{1,31}`, normalized to lowercase.
- One matching pair of quotes around a value is stripped.
- Unknown keys are ignored. A later file with the same `id` replaces the
  earlier definition.

## Language extensions

Fields:

| Key | Meaning |
|---|---|
| `extensions` | Space/comma-separated file suffixes; dots are stripped, lowercase. |
| `filenames` | Exact basenames (space-separated). |
| `line_comment` | Prefix used by Toggle Comment and line comments. |
| `block_start` / `block_end` | Paired block-comment delimiters; both required together. |
| `quotes` | Characters that start string literals (default `"'`). |
| `keywords` | Space-separated keyword tokens. |
| `types` | Space-separated type tokens. |
| `indent_guides` | `true`/`false`: draw indentation guide blocks for this language (default `true`; also depends on the global Settings toggle). |
| `indent_width` | Indent guide spacing in columns, 1–12 (default: the editor `tab_width`, 4). Invalid values are ignored. |
| `indent_guide_color` | Optional `#rrggbb` color for the guide blocks. Without it, Lyra uses a subtle blend of the current theme's dim color. Invalid colors are ignored. |
| `name` | Display name shown in the status bar (defaults to `id`). |

Language matching uses exact `filenames` and case-insensitive `extensions`
before Lyra's built-in languages. The generic highlighter colors keywords,
types, strings, comments, numbers and basic punctuation; it is not a full
grammar. Delimiter checks try `block_start` before `line_comment`, so a
manifest can use `//` for line comments and `///` for block comments.

### Bloom-X extension

Context: Bloom-X is a bytecode scripting language whose source files use
`.bx`; it uses `//` line comments, `/// ... ///` multi-line comments,
double-quoted strings (and `</"..." />` interpolated strings), and the
keywords/types below. This is the Lyra equivalent of the VS Code BloomX
language extension's grammar.

Create `~/.config/atlas-edit/extensions/bloomx.ly` (or install it
system-wide in `/usr/local/share/atlas-edit/extensions/bloomx.ly`):

```
# Lyra language extension: BloomX
format=1
id=bloomx
name=BloomX
kind=language
extensions=bx
filenames=BLOOMXFILE
line_comment=//
block_start=///
block_end=///
quotes="
keywords=func cycle if elif else switch case while each in true false none and or not resonate foreign break continue probe as pulse try catch letx from throttle
types=any int float str bool void list func map
indent_guides=true
indent_width=4
indent_guide_color=#3b4a63
```

The last three keys ship the indentation guide blocks with the BloomX
language: whenever a line begins with spaces or tabs, a column of small blocks
is drawn at each indentation stop (tabs count as advancing to the next
`indent_width`/tab stop) in the extension's color. The global **Settings**
toggle can still turn guide blocks off for all languages; `indent_guides=false`
turns them off for just this language.

Usage:

1. Save the file as `bloomx.ly` in one of the extension directories above.
2. Restart Lyra.
3. Open any `.bx` file (or a file named `BLOOMXFILE`). The status bar shows
   `BloomX`; keywords, types, numbers, strings and `//` / `///` comments are
   highlighted, and `Ctrl+/` toggles `//` comments.

What VS Code features are not represented: the `.ly` format has no run
command, snippets, completions, hover docs, diagnostics, indentation/folding
rules, or separate function/operator/variable colors. Those require editor
code and are intentionally outside Lyra's safe declarative format.

## Host extensions

Fields:

| Key | Meaning |
|---|---|
| `hosts` | Comma/space-separated host tokens, matched case-insensitively. |
| `repo_url` | Template for the repository URL. |
| `file_url` | Template for the current file at line. |
| `name` | Label used in the menu (e.g. `Open File on GitHub`). |

Templates may contain `{host}`, `{owner}`, `{repo}`, `{branch}`,
`{path}` and `{line}`. Values are percent-encoded while `/` is kept in
`owner`, `branch` and `path`; unknown placeholders make the URL invalid.
Only `http://` and `https://` results are opened, via `xdg-open` with an
argv vector when the user clicks the menu item.

Example GitHub manifest (`github.ly`):

```
format=1
id=github
name=GitHub
kind=host
hosts=github.com,www.github.com
repo_url=https://{host}/{owner}/{repo}
file_url=https://{host}/{owner}/{repo}/blob/{branch}/{path}#L{line}
```

Example GitLab manifest (`gitlab.ly`):

```
format=1
id=gitlab
name=GitLab
kind=host
hosts=gitlab.com,www.gitlab.com
repo_url=https://{host}/{owner}/{repo}
file_url=https://{host}/{owner}/{repo}/-/blob/{branch}/{path}#L{line}
```

With a saved file inside a git repository whose remote matches a host
extension, the status bar shows `owner/repo · branch` and the menu shows
**Open File on <Host>** / **Open Repository on <Host>**. Worktrees,
submodules, `origin` preference, detached HEAD hashes and nested GitLab
groups are handled by Lyra's bounded, shell-free git metadata reader.
