# ATLAS Edit

A small, fast text editor for the ATLAS desktop, written from scratch in C99.

![ATLAS Edit showing a C file, find and replace, and live constellation nodes in the status bar](docs/atlas-edit.png)

ATLAS Edit does not wrap GtkSourceView or any other editor widget. The text
buffer, undo system, syntax highlighter, file I/O and Cairo/Pango renderer are
its own, in a few thousand lines of readable C with only GTK3, Cairo and Pango
as dependencies.

## What makes it different

- **Own renderer and buffer** — instant startup, no heavy editor framework.
- **Constellation-aware** — publishes what you are editing to the ATLAS
  statusline and hands a project folder to ATLAS Terminal in one click.
- **Safe by default** — validated UTF-8 input, guarded reads, and atomic saves
  that preserve file mode and follow symlinks.
- **Typing-friendly undo** — a typed word is one undo step, not one per letter.
- **Find & Replace** — literal in-file find with live match count, and a
  replace-all that undoes in one step.
- **Constellation mesh readout** — a passive status-bar view of live sibling
  nodes (ATLAS Terminal, ATEX, AT-Find, ATLAS Disk, ATLAS Monitor) with no
  polling.
- **External change handling** — an event-driven file watch (no polling):
  unchanged buffers reload automatically, while unsaved edits get a
  Reload/Dismiss banner instead of a silent overwrite.
- **Session restore** — reopening with no arguments remembers the last file
  and cursor position, skipped safely when missing or malformed.
- **Five built-in themes** — Blue Rose (default), Rose, Midnight, Nord and Paper.

## Build and install

Dependencies: a C compiler, `make`, `pkg-config`, and the development headers
for GTK 3, Cairo and Pango (for example `libgtk-3-dev` on Debian/Ubuntu).

```sh
make
make test
sudo make install
```

The binary installs to `/usr/local/bin/atlas-edit`. Remove it with
`sudo rm /usr/local/bin/atlas-edit`. `make clean` removes local build output.

## Use it

```sh
atlas-edit                 # restore the last file/cursor, or an empty buffer
atlas-edit --no-restore    # start with an empty buffer
atlas-edit file.c          # open a file (or create it on first save)
atlas-edit --theme nord file.md
atlas-edit --line 42 src/main.c
atlas-edit --mesh            # print live sibling ATLAS nodes
```

Missing files open as a new buffer with that path, so the first save writes
there. You can also drag a file onto the window.

If an open file changes on disk, ATLAS Edit reloads it automatically when the
buffer has no unsaved edits. If you have unsaved edits, a banner asks before
reloading (discarding your changes) or lets you dismiss the notice and keep
your buffer. Atomic saves made by ATLAS Edit itself do not trigger the banner.
A deleted file shows a notice and keeps your buffer; saving recreates it.
Reloading replaces the buffer and resets its undo history.

With no file argument, ATLAS Edit restores the last session when the saved
file still exists as a regular file: the absolute path and cursor line/column
are stored in `$XDG_STATE_HOME/atlas-edit/session.json` (else
`~/.local/state/atlas-edit/session.json`, or under `$ATLAS_STATE_DIR`).
Missing, oversized or malformed session files are ignored. Only the path and
cursor are stored — never file contents or unsaved edits. `--no-restore` or
`restore_session=false` in the config skips restore and session writes, and
creating a new blank document clears the saved session.

### Keys

| Action | Keys |
| --- | --- |
| New / Open / Save / Save As | `Ctrl+N` / `Ctrl+O` / `Ctrl+S` / `Ctrl+Shift+S` |
| Find in file | `Ctrl+F`, `Enter` next, `Shift+Enter` previous, `Esc` closes |
| Find & Replace | `Ctrl+H` focuses Replace, then `Enter` or **Replace All** (one undo step) |
| Go to line | `Ctrl+G` |
| Undo / Redo | `Ctrl+Z` / `Ctrl+Y` or `Ctrl+Shift+Z` |
| Copy / Cut / Paste | `Ctrl+C` / `Ctrl+X` / `Ctrl+V` (middle-click pastes too) |
| Select all | `Ctrl+A` |
| Toggle comment | `Ctrl+/` |
| Duplicate / delete line | `Ctrl+Shift+C` / `Ctrl+Shift+D` |
| Indent / outdent | `Tab` / `Shift+Tab` |
| Word / document movement | `Ctrl+Left` / `Ctrl+Right`, `Ctrl+Up` / `Ctrl+Down` |
| Cancel selection | `Esc` |
| Close | `Ctrl+Q` |

Mouse: click to place the caret, drag to select, double-click a word,
triple-click a line. The mouse wheel scrolls; hold `Shift` or use horizontal
scroll to pan sideways. Unsaved changes are confirmed before closing, opening
another file or quitting.

The header menu has theme selection, Save As, Find, Replace, Go to Line, Toggle
Comment, Duplicate Line, **Open Terminal Here** (starts `atlas-terminal` in the
file's folder when it is installed) and About. The find bar shows a live match
count; **Replace All** replaces every literal match as one undoable edit and
never merges with your next typing run.

## Configuration (optional)

Create `~/.config/atlas-edit/atlas-edit.conf` (or under
`$XDG_CONFIG_HOME/atlas-edit/atlas-edit.conf`). Missing files and unknown keys
are ignored.

```ini
theme=blue-rose
font=Monospace
font_size=12
tab_width=4
auto_indent=true
line_numbers=true
restore_session=true
```

`theme` accepts `blue-rose`, `rose`, `midnight`, `nord` or `paper`. Setting
`ATLAS_EDIT_THEME` or passing `--theme NAME` overrides the config file.
`restore_session=false` disables remembering the last file and cursor.

## Integration

ATLAS Edit is a node in the ATLAS constellation (contract v1).

**Publishes:** `<cache>/atlas-edit/status.json` (cache = `$ATLAS_CACHE_DIR`,
else `$XDG_CACHE_HOME`, else `~/.cache`), written atomically about 180 ms after
edits, cursor moves or theme changes and removed on exit.

```json
{
  "node": "atlas-edit",
  "contract": 1,
  "version": "0.4.0",
  "present": true,
  "pid": 12345,
  "updated": 1798149562,
  "path": "/home/user/project/sample.c",
  "modified": false,
  "line": 12,
  "col": 5,
  "lines": 20,
  "lang": "C",
  "theme": "blue-rose"
}
```

`path` is empty for an untitled buffer, `line` and `col` are 1-based, and
`col` counts characters for display.

**Reads (optional):** contract-v1 `status.json` files of sibling nodes from the
same cache root — `atlas-terminal`, `atex`, `atfind`, `atlas-disk` and
`atlas-monitor`. A missing file, bad JSON, mismatched node id or dead `pid` is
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
`{"node":"atlas-edit","contract":1,"version":"0.4.0","present":false}` when
ATLAS Edit is not running. Treat the file as absent if the process is gone or
the JSON is invalid.

## Limitations in 0.4.0

Still a single-document editor: no tabs or split views yet. Session restore
remembers one file path and cursor position, not unsaved edits, undo history
or window layout. Files must be valid UTF-8 (NUL bytes and binary files are
rejected). Find and Replace is literal only (no regular expressions or
per-match replace prompts). Long lines scroll horizontally rather than
wrapping. Reloading an externally modified file discards unsaved edits and
resets undo history.

## Development

`make test` builds and runs the core self-tests (buffer, undo/redo, UTF-8,
atomic and bounded file I/O, highlighter, literal search/replace-all, JSON
helpers, session restore validation, constellation mesh parsing and status
output) without a display or GTK.
Source layout and design notes are in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## Licence

MIT — see [LICENSE](LICENSE).
