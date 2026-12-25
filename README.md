# Lyra

Lyra is the ATLAS text editor, built in C99 with GTK3, Cairo and Pango.

![Lyra showing tabs, the project sidebar and project search results](docs/atlas-edit.png)

![Lyra quick open overlay filtering project files](docs/atlas-edit-quick-open.png)

Lyra's text buffer, undo system, syntax highlighter, file I/O and Cairo/Pango
renderer are its own C modules, with only GTK3, Cairo and Pango as dependencies.

## What makes it different

- **Own renderer and buffer** — Lyra paints its text with Cairo/Pango and keeps
  its own buffer and undo history.
- **Home page** — launching with no file shows Lyra's home card: New File, Open
  File…, Open Folder…, the current project folder and a list of recent files.
  The **Home** menu item returns to it without closing open tabs, and closing
  the last tab brings it back.
- **Recent files** — up to 8 recently opened or saved files are kept in
  `$XDG_STATE_HOME/atlas-edit/recent.txt` (else
  `~/.local/state/atlas-edit/recent.txt`, or under `$ATLAS_STATE_DIR`); the
  home page shows up to 6 that still exist as regular files.
- **Tabs** — up to 32 open files with per-tab unsaved markers, close buttons,
  `Ctrl+Tab` switching, `Alt+1..9` selection and a reusable blank tab.
- **Project sidebar** — lazy one-level folder listing with real file-type
  icons, ignored build folders (`node_modules`, `build`, `dist`, `.git`, …),
  reveal-active-file and Open Folder. Never follows symlinks.
- **Quick open** — `Ctrl+P` filters the project by filename/path with scored
  results and full keyboard control; scanning advances a few directories per
  idle tick and never blocks the window.
- **Project search** — `Ctrl+Shift+F` runs a debounced, cancellable literal
  search across the project (optional match case) with line/column hits and
  trimmed previews; clicking or pressing Enter jumps to the exact position.
- **Constellation-aware** — publishes what you are editing to the ATLAS
  statusline and hands a project folder to ATLAS Terminal in one click.
- **Safe by default** — validated UTF-8 input, guarded reads, bounded scans
  and searches, guarded file reads, and atomic saves that preserve file mode
  and follow symlinks.
- **Typing-friendly undo** — a typed word is one undo step, not one per letter.
- **Find & Replace** — literal in-file find with live match count, and a
  replace-all that undoes in one step.
- **Constellation mesh readout** — a passive status-bar view of live sibling
  nodes (ATLAS Terminal, ATEX, AT-Find, Quasar, Orion) with no polling.
- **External change handling** — an event-driven file watch per tab (no
  polling): unchanged buffers reload automatically, while unsaved edits get a
  Reload/Dismiss banner instead of a silent overwrite.
- **Session restore** — reopening with no arguments remembers open tabs and
  their cursor positions, the active tab, the project folder and sidebar
  state; old single-file sessions still load. Missing files are skipped safely.
- **Six dark built-in themes** — Black · Blue (default), Black, Black · Gold,
  Black · Rose, Midnight and Nord.

## Build and install

Dependencies: a C compiler, `make`, `pkg-config`, and the development headers
for GTK 3, Cairo, Pango and X11 (for example `libgtk-3-dev` and `libx11-dev` on
Debian/Ubuntu).

```sh
make
make test
```

Install (binary, desktop entry, icon and menu/icon cache refresh):

```sh
sudo make install                       # system-wide (/usr/local)
make install PREFIX=$HOME/.local        # per-user, no sudo
make install DESTDIR=/tmp/pkg PREFIX=/usr  # staged packaging install
sudo make uninstall                     # remove the installed files
```

`PREFIX` (default `/usr/local`) selects the install root, `BINDIR`/`APPDIR`/
`ICONDIR` can override individual locations, and `DESTDIR` supports staging.
`update-desktop-database` and `gtk-update-icon-cache` run only for real
(non-staged) installs when those tools are available. Uninstall accepts the
same overrides.

`make clean` removes local build output.

Lyra keeps the internal names `atlas-edit` (binary, desktop file, config,
cache/state directories and constellation node id) for compatibility; Lyra is
the user-facing name.

## Use it

```sh
atlas-edit                       # restore the last session, or show the home page
atlas-edit --no-restore          # start on the home page
atlas-edit file.c                # open a file (or create it on first save)
atlas-edit a.c b.h               # open several files in tabs
atlas-edit --project ~/src/app   # open a project folder in the sidebar
atlas-edit --theme nord --line 42 src/main.c
atlas-edit --mesh                # print live sibling ATLAS nodes
```

Additional files open as new tabs (the active tab is reused when it is still a
pristine empty untitled tab); files already open are focused instead of
duplicated. Opening files without `--project` sets the project to the first
file's folder. `--project DIR` shows the sidebar; `Ctrl+B` toggles it. Missing
files open as a new buffer with that path, so the first save writes there. You
can also drag files onto the window.

If an open file changes on disk, Lyra reloads it automatically when the
buffer has no unsaved edits. If you have unsaved edits, a banner asks before
reloading (discarding your changes) or lets you dismiss the notice and keep
your buffer. Atomic saves made by Lyra itself do not trigger the banner.
A deleted file shows a notice and keeps your buffer; saving recreates it.
Reloading replaces the buffer and resets its undo history.

With no file argument, Lyra shows the home page when there are no tabs to
restore, and otherwise restores the saved session (up to 32 tabs
with cursor line/column, the active tab, the project folder and whether the
sidebar was visible) from `$XDG_STATE_HOME/atlas-edit/session.json` (else
`~/.local/state/atlas-edit/session.json`, or under `$ATLAS_STATE_DIR`).
Only named files are stored — never untitled buffers, file contents or unsaved
edits; untitled tabs are skipped. Saved files that no longer exist or fail to
open are skipped, and the nearest remaining tab becomes active. Version 1
single-file sessions are still read. Missing, oversized or malformed session
files are ignored. `--no-restore` or `restore_session=false` in the config
skips restore and session writes. When there are no named tabs and no project,
the session file is removed. A session with a project but no tabs still
restores the project and sidebar.

### Keys

| Action | Keys |
| --- | --- |
| New tab / Open / Save / Save As | `Ctrl+T` or `Ctrl+N` / `Ctrl+O` / `Ctrl+S` / `Ctrl+Shift+S` |
| Close tab | `Ctrl+W` (closing the last tab returns to the home page) |
| Next / previous tab | `Ctrl+Tab` / `Ctrl+Shift+Tab` (also `Ctrl+Page_Down` / `Ctrl+Page_Up`) |
| Select tab 1–9 | `Alt+1` … `Alt+9` |
| Quick open | `Ctrl+P`, type to filter, `Up`/`Down` choose, `Enter` opens, `Esc` closes |
| Search in project | `Ctrl+Shift+F`, `Enter` opens the top hit, `Esc` closes |
| Toggle sidebar | `Ctrl+B` |
| Find in file | `Ctrl+F`, `Enter` next, `Shift+Enter` previous, `Esc` closes |
| Find & Replace | `Ctrl+H` focuses Find, `Down` moves to Replace, then `Enter` or **Replace All** (one undo step) |
| Go to line | `Ctrl+G` |
| Undo / Redo | `Ctrl+Z` / `Ctrl+Y` or `Ctrl+Shift+Z` |
| Copy / Cut / Paste | `Ctrl+C` / `Ctrl+X` / `Ctrl+V` (middle-click pastes too) |
| Select all | `Ctrl+A` |
| Toggle comment | `Ctrl+/` |
| Duplicate / delete line | `Ctrl+Shift+C` / `Ctrl+Shift+D` |
| Indent / outdent | `Tab` / `Shift+Tab` |
| Word / document movement | `Ctrl+Left` / `Ctrl+Right`, `Ctrl+Up` / `Ctrl+Down` |
| Cancel selection | `Esc` |
| Quit | `Ctrl+Q` |

Mouse: click to place the caret, drag to select, double-click a word,
triple-click a line. The mouse wheel scrolls; hold `Shift` or use horizontal
scroll to pan sideways. Tabs switch on click and close with their ✕ button; the
single close button also discards the last tab's document (asking first if it
has unsaved changes). Unsaved changes are confirmed per tab before closing it
or quitting.

The sidebar lists the project folder as a lazy tree: expand folders on demand
(symlinks and build folders are skipped), double-click a file to open it, use
the folder button to choose a different project and the arrow button to reveal
the active file in the tree. Quick open and project search work on the same
bounded project scan (up to 4,000 files, 500 search hits, files over 256 KiB and
binary-looking files skipped) one small step at a time, so the window stays
responsive.

The header buttons are Sidebar, New, Open, Save and Quick Open; the menu has
theme selection, Home, New Tab, Open File…, Open Folder…, Quick Open, Search in
Project, Toggle Sidebar, Close Tab, Save As, Find, Replace, Go to Line, Toggle
Comment, Duplicate Line, **Open Terminal Here** (starts `atlas-terminal` in the
file's folder when it is installed), **Open File on Host** / **Open
Repository on Host** (use the matching git host extension for the active file's
repository), Settings… (Ctrl+,) and About Lyra. The find bar
shows a live match count; **Replace All** replaces every literal match as one
undoable edit and never merges with your next typing run.

**Settings…** (Ctrl+,) is a floating settings window with two sections:

- **Editor** — Line numbers, Relative line numbers (the cursor line shows its
  absolute number and every other visible line shows its distance from the
  cursor, Neovim-style), and Indent guide blocks (small colored blocks at each
  leading space/tab indentation stop). Toggles apply immediately to every open
  tab.
- **Panels** — Header transparency and Sidebar transparency (0–80% in 5%
  steps) and Blur behind header bars / Blur behind side panels for the
  compositor. Only the title bar, the tab strip and the project/search side
  panels take the glass effect; the editor, home page, status bar, find bar,
  menus and dialogs stay solid. On a compositing window manager the window
  background becomes transparent and those panels turn translucent, and the
  compositor blurs behind them when it supports
  `_KDE_NET_WM_BLUR_BEHIND_REGION`. Without a compositor the panels fall back to
  opaque.

Closing the window saves all settings to the config file. Language extensions
can also enable/disable indent guide blocks for their language and choose the
guide width and color (see [docs/EXTENSIONS.md](docs/EXTENSIONS.md)).

## Extensions

Lyra loads small declarative `.ly` files (key=value lines, `format=1`,
max 32 KiB each, max 64 loaded) from `ATLAS_EDIT_EXTENSIONS` (colon-separated
directories) or, by default, `atlas-edit/extensions` under the XDG data and
config directories. System-wide extensions can be placed in
`/usr/local/share/atlas-edit/extensions`; user files in
`~/.config/atlas-edit/extensions` override them by id. No extension files
are bundled in the source repository. Files contain no executable code and no
network access is performed. Full field reference, host examples and the
Bloom-X extension instructions are in
[docs/EXTENSIONS.md](docs/EXTENSIONS.md).

Language extensions add syntax highlighting for new file types. Example
`~/.config/atlas-edit/extensions/zig.ly`:

```
format=1
id=zig
name=Zig
kind=language
extensions=zig
filenames=build.zig
line_comment=//
block_start=/*
block_end=*/
quotes="'
keywords=const var fn pub return if else while for switch struct enum
types=u8 u16 u32 u64 i32 usize bool void
```

Host extensions map git remotes to web URLs for the two host menu actions and
the status-bar repository label (`owner/repo · branch`). Templates accept
`{host}`, `{owner}`, `{repo}`, `{branch}`, `{path}` and `{line}`;
only `http://` and `https://` results are opened, via `xdg-open` when you
click the menu item. Example host extension:

```
format=1
id=gitea
name=Gitea
kind=host
hosts=git.example.org
repo_url=https://{host}/{owner}/{repo}
file_url=https://{host}/{owner}/{repo}/src/branch/{branch}/{path}#L{line}
```

Malformed files, unknown keys and invalid ids are skipped/ignored safely.
Editing uses plain user files; no extension is required to edit.

## Configuration (optional)

Create `~/.config/atlas-edit/atlas-edit.conf` (or under
`$XDG_CONFIG_HOME/atlas-edit/atlas-edit.conf`). Missing files and unknown keys
are ignored.

```ini
theme=black-blue
font=Monospace
font_size=12
tab_width=4
auto_indent=true
line_numbers=true
relative_line_numbers=true
indent_guides=true
restore_session=true
header_transparency=0
header_blur=false
sidebar_transparency=0
sidebar_blur=false
```

`theme` accepts `black-blue`, `black`, `black-gold`, `black-rose`,
`midnight` or `nord`.
`ATLAS_EDIT_THEME` or passing `--theme NAME` overrides the config file.
`restore_session=false` disables remembering tabs, project and sidebar state.
`header_transparency` and `sidebar_transparency` accept 0–80 (a trailing `%`
is accepted; values are clamped); `header_blur` and `sidebar_blur` request
compositor blur behind those panels. `relative_line_numbers` and
`indent_guides` toggle the Neovim-style relative gutter and indentation guide
blocks. All of these are editable from **Settings…** (Ctrl+,) in the menu,
which applies changes live and writes the config file when the dialog closes;
without a compositing window manager the panels stay opaque.

## Integration

Lyra is a node in the ATLAS constellation (contract v1) under the node id
`atlas-edit`.

**Publishes:** `<cache>/atlas-edit/status.json` (cache = `$ATLAS_CACHE_DIR`,
else `$XDG_CACHE_HOME`, else `~/.cache`), written atomically about 180 ms after
edits, cursor moves or theme changes and removed on exit.

```json
{
  "node": "atlas-edit",
  "contract": 1,
  "version": "0.6.0",
  "present": true,
  "pid": 12345,
  "updated": 1798149562,
  "path": "/home/user/project/sample.c",
  "modified": false,
  "line": 12,
  "col": 5,
  "lines": 20,
  "lang": "C",
  "theme": "black-blue"
}
```

`path` is empty for an untitled buffer, `line` and `col` are 1-based, and
`col` counts characters for display.

**Reads (optional):** contract-v1 `status.json` files of sibling nodes from the
same cache root — ATLAS Terminal (`atlas-terminal`), ATEX (`atex`), AT-Find
(`atfind`), Quasar (`atlas-disk`) and Orion (`atlas-monitor`). A missing file,
bad JSON, mismatched node id or dead `pid` is
treated as absent; AT-Find publishes index state without a pid. Present nodes
appear in the status bar (with full details in the tooltip), refreshed at
startup and when the window gains focus —
no polling. If `atlas-terminal` is absent, Open Terminal Here shows a clear
message and the editor keeps working.

```sh
atlas-edit --mesh          # human-readable node lines
atlas-edit --mesh --json   # {"node":"atlas-edit",...,"mesh":{...}}
```

**One-line hook for other nodes:**

```sh
atlas-edit --status --json
```

This prints the current status file, or
`{"node":"atlas-edit","contract":1,"version":"0.6.0","present":false}` when
Lyra is not running. Treat the file as absent if the process is gone or
the JSON is invalid.

## Limitations in 0.6.0

No split views or tab drag-reordering yet. Session restore remembers named file
paths, cursor positions, the active tab, project folder and sidebar state, but
not untitled buffers, unsaved edits, undo history or window size. Files must
be valid UTF-8 (NUL bytes and binary files are rejected). Project search is
literal only (no regular expressions or whole-word toggle) and Quick Open scans
at most 4,000 non-ignored files; the project tree lists one folder level at a
time with no rename/delete/move actions. Find and Replace is literal only (no
regular expressions or per-match replace prompts). Long lines scroll
horizontally rather than wrapping. Reloading an externally modified file
discards unsaved edits and resets undo history. Extensions use a small generic
highlighter (keywords, types, strings, comments, numbers and punctuation), not
full grammars; host actions need a git repository with a parseable remote and
a matching host extension, and a detached HEAD links to the commit id.

## Development

`make test` builds and runs the core self-tests (buffer, undo/redo, UTF-8,
atomic and bounded file I/O, highlighter, literal search/replace-all, JSON
helpers, project listing/scan/search caps and skipping rules, session v1/v2
validation, constellation mesh parsing and status output, extension manifest
parsing/highlighting/URL templates and git metadata lookup) without a display
or GTK.
Source layout and design notes are in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## Licence

MIT — see [LICENSE](LICENSE).
